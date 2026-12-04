# HTT CCA backend for CBR (ath11k)

[Overview](../README.md) · [Usage](usage.md) · [Architecture](architecture.md)

DCC can measure the local Channel Busy Ratio with one of two backends:

| | `survey` (default) | `htt` |
| --- | --- | --- |
| Source | `NL80211_CMD_GET_SURVEY`, in-use channel | ath11k debugfs, HTT extended stats type 19 (`PDEV_CCA_STATS`) |
| Hardware signal | `rx_clear_count / cycle_count` (WMI BSS channel info) | `rx_clear_usec / usec_cnt` (HTT CCA counters) |
| Window | Difference between two successive cumulative readings; duration set by the read timing | Native firmware 100 ms windows (`collection_interval = 100`), no delta |
| First valid value | Second reading (baseline) | Second snapshot (history reference, see below) |
| Hardware | Any nl80211 driver with survey counters | Qualcomm ath11k on PCI only |
| Privileges | `CAP_NET_ADMIN` | root, debugfs mounted, `CONFIG_ATH11K_DEBUGFS` |
| Busy time | `time_busy` delta (ms) | `rx_clear` (µs → ms) |
| RX time | `time_rx` delta: in ath11k, the **BSS** RX cycle count | `rx_frame`: all received frames |
| TX time | `time_tx` delta | `tx_frame` |

Both backends feed the same `CBRReader` getters with the same units (CBR as a
0–1 fraction; busy/RX/TX in milliseconds; `-1` when unavailable). The reactive and
adaptive controllers, `CbrSampler` and DCC_NET are unchanged.

## Usage

```bash
# Default: nl80211 survey (unchanged behaviour)
sudo ./dcc wlp1s0 mon0

# HTT backend, debugfs directory detected automatically
sudo ./dcc wlp1s0 mon0 --cbr-source htt

# Diagnostics for either backend
sudo ./dcc wlp1s0 mon0 --cbr-source htt --cbr-verbose

# Manual debugfs directory (requires --cbr-source htt)
sudo ./dcc wlp1s0 mon0 --cbr-source htt \
    --htt-debugfs-path /sys/kernel/debug/ath11k/pci-0000:01:00.0/mac0
```

If debugfs is not mounted: `sudo mount -t debugfs none /sys/kernel/debug`.

Backend setup errors stop the program at startup. These include an interface
that is not ath11k, debugfs being inaccessible, missing files and insufficient
permissions. **There is never a fallback from `htt` to `survey`, or the reverse.**
`--fake-cbr` keeps its existing meaning: while `fake_cbr_value` is readable it
replaces the radio CBR. Otherwise the selected backend is used.

## Debugfs path detection

The first positional argument (the measurement interface) is resolved as:

1. `/sys/class/net/<if>/phy80211/name` gives the PHY (e.g. `phy0`).
2. `/sys/class/net/<if>/device` gives the PCI device (e.g. `0000:01:00.0`). It must be the
   same device as `/sys/class/ieee80211/<phy>/device`, and its driver must be `ath11k_pci`.
3. The soc directory is `/sys/kernel/debug/ath11k/pci-<slot>`.
4. The pdev directory is the target of the driver's link
   `/sys/kernel/debug/ieee80211/<phy>/ath11k`. The link must point inside that soc directory.
   Without the link, a single `macN` directory is accepted; several are ambiguous
   and require `--htt-debugfs-path`.
5. `htt_stats` and `htt_stats_type` must exist and be readable/writable.

A manual path is accepted if it contains both files. When the interface can be
identified and the path is under a different `pci-*` directory, it is rejected.
When the correspondence cannot be verified, it is accepted and a note is shown
with `--cbr-verbose`.

## Acquisition

Each request:

1. writes `19` to `htt_stats_type` (every time, because the type is global to the radio);
2. opens, reads and closes `htt_stats`.

ath11k sends the firmware request **inside `open()`**. It waits for the reply
holding the driver's `conf_mutex` for up to 3 s, and keeps one request slot until
`close()`. All I/O is direct POSIX I/O in C++: no subprocess, `system()` or `popen()`.

The debugfs I/O runs on a dedicated worker thread (`CBR_htt_thr`). The existing
`CbrSampler` thread calls `CBRReader::wrapper_start_reading_cbr()` at UTC-aligned
100 ms boundaries. In HTT mode this call never performs I/O; it:

- consumes the result of the request triggered by the previous call, if that result
  completed less than 150 ms ago;
- triggers the next request, unless one is still running (at most one request
  outstanding; no queueing).

A slow or stuck firmware request therefore never blocks the sampler, the DCC
controller or the CAM sender thread. While no fresh result exists, the CBR is
`-1`, so the existing validity chain disables admission as for any missing
sample. Results are about one sampler period older than with the survey backend.

Before each request, the interface frequency is read with `NL80211_CMD_GET_INTERFACE`
(80 ms socket bound).

## Parsing and semantics

The parser expects the exact text produced by
`htt_print_pdev_cca_stats_hist_tlv()` and `htt_print_pdev_stats_cca_counters_tlv()`
(`drivers/net/wireless/ath/ath11k/debugfs_htt_stats.c`). These format strings were
checked against the installed `ath11k.ko`:

```text
HTT_PDEV_CCA_STATS_HIST_TLV:
chan_num = 180
num_records = 10
valid_cca_counters_bitmap = 0xff
collection_interval = 100

HTT_PDEV_STATS_CCA_COUNTERS_TLV:(in usec)
|  tx_frame|   rx_frame|   rx_clear| my_rx_frame|        cnt| med_rx_idle| med_tx_idle_global|   cca_obss|
|      2100|      18500|      25000|         300|     100000|       75000|              74100|       1200|
```

Type 19 output contains several blocks, distinguished only by `collection_interval`:
`100` (100 ms history), `1000` (1 s history) and `4294967295` (cumulative). Only the
100 ms block is used. If it is missing, or appears more than once, there is no
measurement; the backend does not fall back to the 1 s or cumulative block.

Any malformed, truncated or inconsistent block invalidates the whole snapshot. This covers:

- a missing header field;
- non-hexadecimal bitmap;
- unexpected columns;
- non-numeric or out-of-range counters;
- a row count different from `num_records`.

Lines of other TLVs are ignored. Output without any CCA block is rejected.
That happens when `htt_stats_type` was changed by another process between the
write and the `open()`. The type is then read back to report the change.

### Bitmap

`valid_cca_counters_bitmap` bits, as defined in `debugfs_htt_stats.h`
(`HTT_PDEV_CCA_STATS_*_INFO_PRESENT`):

| Bit | Counter | Use |
| --- | --- | --- |
| `0x01` | `tx_frame` | TX time; unavailable (`-1`) if not set |
| `0x02` | `rx_frame` | RX time; unavailable (`-1`) if not set |
| `0x04` | `rx_clear` | **required** (busy time) |
| `0x08` | `my_rx_frame` | parsed, not used |
| `0x10` | `usec_cnt` (`cnt`) | **required** (observation time) |
| `0x20` | `med_rx_idle` | parsed, not used |
| `0x40` | `med_tx_idle_global` | parsed, not used |
| `0x80` | `cca_obss` | parsed, not used |

Unknown bits above `0x80` are reported in verbose mode and otherwise ignored.

### CBR

```text
CBR = rx_clear / cnt
busy_ms = rx_clear / 1000      active_ms = cnt / 1000
tx_ms = tx_frame / 1000        rx_ms = rx_frame / 1000
```

A window is rejected, and the CBR reported as unavailable, never as 0, when:

- `cnt = 0`;
- `rx_clear > cnt` (the value is never clamped);
- `cnt` lies outside 90–110 ms.

The 90–110 ms bound is a project policy mirroring the `CbrSampler` acceptance
of a nominal 100 ms window. It is not a firmware constant. TX/RX times above
`cnt` are reported unavailable.

No other counter is added to or subtracted from `rx_clear`.

### What `rx_clear` includes

No available HTT definition states whether `rx_clear` includes the station's own
transmissions. The kernel header only says the counters "are obtained from the HW
Cycles counter registers". The Qualcomm firmware API header with field comments
could not be retrieved. The implementation therefore makes no assumption and does
not add `tx_frame`.

What is verified from the ath11k sources is that the survey backend uses the
same hardware signal: `survey->time_busy = rx_clear_count / cc_freq` and
`survey->time = cycle_count / cc_freq` (`ath11k_pdev_bss_chan_info_event`). The two
backends therefore measure the same quantity. They differ in window definition
and resolution. To determine the own-TX behaviour on a given firmware, see
[hardware verification](#hardware-verification).

`chan_num` semantics are not documented either. A snapshot is accepted if
`chan_num` equals the IEEE channel number of the interface frequency (e.g. 180 for
5900 MHz) or the frequency in MHz. Any other value is a mismatch and gives no
measurement; the history is also reset.

## Ordering, duplicates and lost windows

Records have no individual timestamps. `debugfs_htt_stats.h` documents `[0]` as the
oldest and `[N-1]` as the newest record. The implementation does not rely on that
comment alone. It compares each 100 ms history with the previous snapshot:

| Observation | Interpretation | Result |
| --- | --- | --- |
| First snapshot / after channel change | No reference; the newest record could be old | Priming, no CBR |
| Identical history | No new window since the last request | Duplicate. Retried once after 25 ms, then no CBR (never reused) |
| Current head = previous tail, shifted by *s* | Oldest→newest confirmed; *s* new windows | Newest record used; *s − 1* windows lost (counted in verbose) |
| Current tail = previous head | Newest→oldest order | Rejected; ordering marked unconfirmed |
| No overlap | Gap longer than the history, or reset | Newest accepted only if the order was already confirmed (or `num_records = 1`); otherwise re-prime |

The single retry for a duplicate covers the case where the request falls just
before a firmware window boundary. Request period and firmware windows are not phase-locked, so duplicates and
lost windows can occur. Duplicates produce no usable sample. A jump by multiple
windows can still return a numerically valid newest record: the lost count is
logged but does not invalidate controller continuity. Likewise, an unverified
nonoverlapping history can be accepted after ordering was confirmed. This is
an open defect (F02), not a guarantee of consecutive radio measurements. The method cannot
distinguish two genuinely identical consecutive histories (identical 8-counter
records across the whole overlap) from a firmware that stopped updating. Both are
treated as a duplicate, which is the safe interpretation.

## Diagnostics (`--cbr-verbose`)

At startup: backend, debugfs path, and the interface → PHY → PCI → pdev resolution.
For each request:

```text
[CBR HTT] /sys/kernel/debug/ath11k/pci-0000:01:00.0/mac0 | freq 5900 MHz (chan_num 180) | window 100 ms | request period 100.012 ms | latency 3.214 ms | Active 100.000 ms Busy 25.000 ms RX 18.500 ms TX 2.100 ms | CBR 0.250 | advanced +1 window(s), lost 0 (total 0)
```

`latency` covers the type write plus `open`/`read`/`close` of `htt_stats` (the
firmware round trip). Errors are printed on every occurrence in verbose mode;
otherwise once per distinct cause, plus a "recovered" line. Examples: permission
denied, `EAGAIN` (another process holds `htt_stats` open), `ETIMEDOUT`, `ENETDOWN`,
parse/validation failures, channel mismatch, duplicate, priming. The survey
backend's existing verbose output is unchanged and is now reachable through
`--cbr-verbose`.

## Control timing limitations

The worker pipeline is asynchronous, but `DccRadio::read_cbr()` returns only a
float. The sampler attaches its current callback timestamp/UTC slot to a result
from an earlier firmware request. Result completion age is not radio-window age;
the 150 ms deadline does not prove a fresh UTC-aligned firmware measurement.
Lost-window/ordering metadata is not carried into the controller. History reset
also retains `order_confirmed_`. These are open audit findings F01/F02/F09; see
[known limitations](known-limitations.md). Backend selection does not correct them.

Use the backend for experiments with these limits explicitly recorded. An
accurate timing evaluation needs a structured measurement/window contract and
propagated discontinuities, as well as firmware/RF validation.

## Limitations

- **Driver lock:** each request holds the ath11k `conf_mutex` while waiting
  for the firmware (≤ 3 s). nl80211 operations on the same radio (TX power and
  bitrate requests, and survey) serialize behind it in the kernel. This is
  driver behaviour that the survey backend shares (`get_survey` also waits up to
  3 s under `conf_mutex`). Only user-space threads are decoupled.
- **Shared global state:** `htt_stats_type` is global per radio. DCC rewrites it
  before every request, which changes what other `htt_stats` readers get. A
  concurrent reader makes requests fail with `EAGAIN` (no measurement for that slot).
- **Shutdown:** a request already inside `open()` cannot be interrupted. Stopping
  DCC may wait up to the driver timeout.
- **Latency:** the delivered window ends between about 0 and 200 ms before the
  sampler slot that reports it. The survey window is aligned with the read times instead.
- **Firmware behaviour not verifiable here:** whether `rx_clear` counts own TX,
  the exact meaning of `chan_num`, and how the firmware populates the 100 ms
  history (sliding or refilled). The continuity check detects the cases it can
  and rejects data otherwise.
- **PCI only:** the AHB variants of ath11k (IPQ SoCs) are not auto-detected. Use
  `--htt-debugfs-path`.

## Hardware verification

Run as root with DCC stopped (replace the path with the one DCC prints):

```bash
D=/sys/kernel/debug/ath11k/pci-0000:01:00.0/mac0
echo 19 > $D/htt_stats_type
cat $D/htt_stats > /tmp/htt_a.txt; sleep 0.1; cat $D/htt_stats > /tmp/htt_b.txt
diff /tmp/htt_a.txt /tmp/htt_b.txt   # the 100 ms block must shift by about one row
```

1. **Format and order:** in the 100 ms block of `htt_b`, the first rows must equal
   the last rows of `htt_a`, shifted towards the top. Save real outputs under
   `tests/fixtures/` to extend the parser tests.
2. **Backend comparison:** run `--cbr-source survey --cbr-verbose` and
   `--cbr-source htt --cbr-verbose` under the same channel load. The CBR values
   should agree within the different window alignment.
3. **Own TX in `rx_clear`:** on a quiet channel, transmit at a known duty cycle
   (for example `--cam-static --cam-force-100ms`; a higher duty-cycle source may
   be needed to distinguish the effect above measurement noise).
   Compare the change in `rx_clear` with `tx_frame` in the verbose output.
   Use real HTT measurements during this comparison: do not enable `--fake-cbr`,
   which bypasses backend reads while the file is usable. If
   `rx_clear` rises by about `tx_frame`, own transmissions are included.
