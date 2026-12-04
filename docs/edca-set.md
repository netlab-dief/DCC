# edca-set: runtime EDCA on an ath11k OCB interface

[Overview](../README.md) · [CAM over OCB](cam-ocb-transport.md)

`edca-set` changes AIFSN, CWmin, CWmax and TXOP of the four access categories
of an ath11k OCB vdev **while it runs**, without rebuilding the kernel or the
driver. It is a standalone tool. Inside DCC the same mechanism is available
as `--cam-edca` ([CAM EDCA on ath11k](cam-ocb-transport.md#cam-edca-on-ath11k---cam-edca)).

## Target driver prerequisites

These instructions and results refer to the project's patched ath11k OCB driver.
The patch set and firmware are not included in this repository. OCB support,
`CONFIG_NL80211_TESTMODE`, the WMI passthrough and optional `ocb_*`/`v2x_diag`
module parameters are not guaranteed on a stock distribution driver. Record the
kernel, patch and firmware versions and verify the named parameters exist before
using diagnostic commands. HTT CBR is a separate feature and does not imply this
EDCA path is available.

## How it works

nl80211 only lets userspace set EDCA on AP/P2P-GO interfaces. The installed
`ath11k.ko` (built with `CONFIG_NL80211_TESTMODE`) has a testmode passthrough
(`ath11k_tm_cmd`, command `WMI` = 1) that forwards any WMI command to the
firmware. `edca-set` sends through it the same command the driver sends when
mac80211 configures the queues, `WMI_VDEV_SET_WMM_PARAMS` (`0x500D`).

Layout, read from the installed module (`ath11k_wmi_send_wmm_update_cmd_tlv`):

| Offset | Field |
| --- | --- |
| 0 | TLV header `0x00C70078` |
| 4 | vdev id |
| 8 + 28·i | 4 blocks, order **BE, BK, VI, VO**: TLV header `0x00C70018`, cwmin, cwmax, aifs, txop (32 µs units), acm = 0, no_ack = 0 |
| 120 | wmm_param_type = 0 |

`tests/test_edca_wmi.cpp` checks this layout and the testmode attributes.

## Build and use

```bash
make edca-set                     # needs libnl-3 / libnl-genl-3, like dcc

sudo ./edca-set wlp1s0 --vdev 0 --ac be --aifsn 9 --cwmin 31 --cwmax 1023
sudo ./edca-set wlp1s0 --vdev 0 --ac vo --aifsn 2 --cwmin 3 --cwmax 7 --ac vi --txop 47
sudo ./edca-set wlp1s0 --vdev 0 --reset         # mac80211 OCB defaults
./edca-set wlp1s0 --vdev 0 --ac be --aifsn 9 --dry-run   # print the bytes, send nothing
./edca-set wlp1s0 --show                        # last values sent
```

* The command always carries all four ACs. ACs you do not name keep the values
  last sent by `edca-set` (state file `/run/edca-set/<iface>.state`), or the
  defaults if nothing was sent yet (`--from-defaults` forces the defaults).
* Defaults are the mac80211 OCB set (802.11p): BE 6/15/1023, BK 9/15/1023,
  VI 3/7/15, VO 2/3/7 (AIFSN/CWmin/CWmax, TXOP 0), with the ath11k
  `ocb_vo_aifsn/cwmin/cwmax` module overrides applied to VO when set.
* Validation: AIFSN 1..15 (warning below 2), CW values of the form 2ⁿ−1 up to
  32767, CWmin ≤ CWmax, TXOP 0..65535.
* The tool refuses interfaces whose driver is not ath11k: raw WMI bytes must
  never reach another driver's testmode handler.

### Finding the vdev id

The OCB interface is normally vdev **0** (it is created before the monitor vdev
that `ocb_auto_monitor` adds). To confirm it, enable the driver's V2X log and
rejoin OCB:

```bash
echo Y | sudo tee /sys/module/ath11k/parameters/v2x_diag
# leave and join OCB again with your usual setup, then:
sudo dmesg | grep "V2X OCB vdev"        # "V2X OCB vdev 0 up bssid ..."
echo N | sudo tee /sys/module/ath11k/parameters/v2x_diag
```

## Limits

* **No readback.** The driver accepting the command means it was queued to the
  firmware, not that the firmware applied it. `--show` prints what the tool
  sent, not what the firmware uses.
* **mac80211 restores its own values** whenever it reconfigures the queues
  (OCB leave/join, interface down/up, firmware recovery). Send them again
  afterwards; the state file is then stale.
* **Which AC carries the CAMs.** With `--cam-tx-ocb`, CAMs are broadcast
  without a QoS header, so ath11k gives them the non-QoS TID 16 whatever
  `--cam-priority` says (see [CAM over OCB](cam-ocb-transport.md)). They all use
  the single AC the firmware maps TID 16 to: **BE**, measured below.

## Measured results (2026-12-01, rock-3a, ath11k OCB 10 MHz, `ocb_tx_inflight=1`)

Saturating load with `tools/edca/edca_load.py`, one AC slowed at a time
(AIFSN 15, CWmin = CWmax), all others at the defaults:

| Slowed AC | OCB Ethernet frames (TID 16) | Injected QoS TID 0 / TID 6 via `mon0` |
| --- | --- | --- |
| none (defaults) | 574 /s | 579 / 577 /s |
| BE, CW 1023 | **135 /s** | **152 / 143 /s** |
| BK, VI | ≈ 565 /s (unchanged) | not measured |
| VO, CW 1023 | ≈ 565 /s (unchanged) | 573 / 575 /s (unchanged) |
| BE, CW 4095 / 32767 | 131 / 138 /s (same as 1023) | not measured |

What this establishes:

* **The firmware applies `edca-set` values at runtime** on the OCB vdev, and
  `--reset` restores the defaults (≈ 565 /s again). Per-frame time went from
  1.8 to 7.4 ms (+5.6 ms). The mean backoff alone grows by about 6.6 ms
  ((511.5 − 7.5) × 13 µs). The difference is consistent with part of the
  backoff running during the ~1.5 ms idle gap that `ocb_tx_inflight=1` leaves
  between frames.
* **All broadcast data uses the BE parameters**: the Ethernet/OCB frames (TID 16),
  and also injected QoS frames carrying TID 6. In this firmware the TID does
  not select the AC for group-addressed frames. `--cam-priority` therefore has
  no effect on channel access, on either transport. To change the CAM EDCA,
  change **BE**.
* **CW is capped at 1023** (aCWmax): 4095 and 32767 behave like 1023.
  `edca-set` warns above 1023.
* For injected frames the `tx_packets` counters stay at 0 on both `mon0` and
  `wlp1s0`. The rate in the table is the sender's own rate, which the
  socket send buffer limits to the completion rate. Over-air reception of the
  injected frames was not checked.

### Standard EDCA rows applied to BE

The four EN 302 663 / 802.11p rows (VO 2/3/7, VI 3/7/15, BE 6/15/1023,
BK 9/15/1023; AIFSN/CWmin/CWmax, TXOP 0) were applied in turn **to BE**, the
queue the CAMs use, with 3 runs of 5 s each, 200-byte payload.

| Row applied to BE | `ocb_tx_inflight=1` | `ocb_tx_inflight=0` | Per-frame Δ vs VO, measured (`=0`) | Δ expected (AIFS + mean backoff) |
| --- | --- | --- | --- | --- |
| VO 2/3/7 | 568.7 /s | 1380 /s (724.6 µs) | — | — |
| VI 3/7/15 | 567.2 /s | 1376 /s (726.9 µs) | +2.3 µs | +39 µs |
| BE 6/15/1023 | 564.3 /s | 1357 /s (736.7 µs) | +12.1 µs | +130 µs |
| BK 9/15/1023 | 564.1 /s | 1351 /s (740.3 µs) | +15.7 µs | +169 µs |
| AIFSN 6, CW 63 | — | 1299 /s, 1 run (769.8 µs) | +45 µs | +442 µs |

* The order is always right (VO < VI < BE < BK < CW 63) and the runs are
  stable within a few frames/s. Repeating VO at the end gives the same value.
* With `ocb_tx_inflight=1` the differences are hidden. The backoff (≤ 0.2 ms
  with these values) ends during the idle gap between frames.
* With `ocb_tx_inflight=0` every row shows about **one tenth** of the expected
  difference, always with the same ratio. With BE defaults only ~46 µs per frame
  is left beyond the airtime, which is less than the BE AIFS (110 µs). So not
  every frame pays a full EDCA access, which points to firmware bursting:
  roughly 10 frames per channel access. The driver parameter
  `ocb_burst_enable` is left at the firmware default.
* Conclusion: the values are applied proportionally to what is configured, but
  a single node cannot measure them exactly. Real CAMs (one every 100 ms) are
  never sent in bursts. The two-station test below confirms the values under
  contention.

> **Warning: never run with `ocb_tx_inflight=0` under load.** During this test,
> after about a minute of saturating traffic with `ocb_tx_inflight=0`, the
> firmware crashed (`Hardware restart was requested`, then
> `pdev 0 successfully recovered`). No `edca-set` command was sent between the
> last good run and the crash. After the automatic recovery the OCB data path
> was **not** working: the driver reported ~3800 completions/s with
> `ocb_tx_inflight=1`, which is impossible on air, so frames were being
> dropped. Only a module reload (`modprobe -r ath11k_pci && modprobe ath11k_pci`)
> followed by a new OCB setup restored it. Keep `ocb_tx_inflight=1`, as set in
> `/etc/modprobe.d/ath11k-v2x.conf`. After any `pdev ... recovered` message,
> reload the module before trusting the radio. Recovery also resets the EDCA
> values to the mac80211 defaults.

### With a second station loading the channel (2026-12-01, 14:21–14:25)

Node A (this board, `ocb_tx_inflight=1`) ran `edca_load.py` (200-byte
broadcast, 3 runs of 10 s per row), with each standard row applied **to BE**.
Board B, the same hardware on the same OCB channel with default BE EDCA,
saturated the channel with UDP unicast to node A:

```bash
# node A
iperf3 -s -1 -B 10.1.1.170 --timestamps -i 1
# board B
iperf3 -c 10.1.1.170 -u -b 100M -l 1400 -t 420 -i 1 --timestamps
```

| Row applied to node A's BE | Node A frames/s (run 1 · 2 · 3) | Mean | B datagrams received at A /s |
| --- | --- | --- | --- |
| B alone (before) | — | — | 754 |
| VO 2/3/7 | 559.9 · 553.4 · 549.9 | **554** | 586 |
| VI 3/7/15 | 524.1 · 527.0 · 521.5 | **524** | 564 |
| BE 6/15/1023 | 374.4 · 379.3 · 372.9 | **376** | 587 |
| BK 9/15/1023 | 289.6 · 284.4 · 291.5 | **288** | 617 |
| AIFSN 15, CW 1023/1023 | 1.2 · 0.8 · 0.7 | **~1** | 750 |
| VO again | 556.9 · 559.3 · 549.8 | **555** | 586 |

What this establishes (node A's column is the measurement to rely on):

* **Each row is applied and gives a distinct result** in the expected order
  VO > VI > BE > BK. Under contention the differences are 30–50 %, against
  1–2 % on an idle channel. Runs are stable, and going back to VO restores
  the first value (554 → 555).
* **AIFSN alone is applied.** BE and BK share CW 15/1023 and differ only in
  AIFSN (6 vs 9): 376 vs 288 frames/s.
* **Very slow values starve the node** (~1 frame/s): it almost never wins the
  contention against a default-BE station.
* The effect is much larger than the extra AIFS + mean backoff alone. Each
  extra slot gives the competing station a chance to seize the channel
  first, which costs a whole frame of the other station.
* Board B's column agrees in direction: it gets less through when node A is
  aggressive, and is back to its solo rate when node A starves. The
  intermediate rows are noisy (VI below VO and BE), because node A cannot
  receive while it transmits and B's unicast suffers retries and losses (B
  offered 1200–1600 datagrams/s, ~750 arrived). Do not draw conclusions from
  that column alone.
* TXOP was not tested. No firmware crash occurred during this test
  (`ocb_tx_inflight=1` on both boards). EDCA was reset to the defaults
  afterwards.

## Load-generator reference

`tools/edca/edca_load.py` uses only Python's standard library and requires root.
It is a standalone saturation diagnostic, not CAM generation or DCC admission.
Keep DCC stopped for the queue-isolation procedure below.

| Argument | Default | Meaning |
| --- | --- | --- |
| `ocb` or `monitor` | Required | Ethernet/OCB or monitor injection transport |
| `--ocb-if <if>` | Required | OCB interface, also supplies the source MAC |
| `--mon-if <if>` | Unset | Required in monitor mode |
| `--tid <0-7>` | `0` | Injected monitor QoS TID |
| `--seconds <s>` | `5` | Nominal send-loop duration |
| `--size <bytes>` | `200` | Experimental payload size |
| `--report-every <s>` | `0` | Periodic interface-counter reporting; zero disables |

The report distinguishes offered successful socket sends from interface
`tx_packets` deltas and includes a short completion drain. Neither is an
independent reception measurement. The measured monitor path left interface
counters at zero, so those counters cannot substitute for its sender count.

## Hardware test procedure

Run on the node with the ath11k OCB interface up (`wlp1s0` below). Steps 1–2
only prove the command path; step 3 proves the firmware applies the values.

### 1. Offline check

```bash
make edca-set build/tests/test_edca_wmi && ./build/tests/test_edca_wmi
./edca-set wlp1s0 --vdev 0 --ac be --aifsn 9 --dry-run
```

Expected: `test_edca_wmi: OK`; the dump starts with `78 00 c7 00 00 00 00 00`.

### 2. Driver accepts the command

```bash
echo 0x400 | sudo tee /sys/module/ath11k/parameters/debug_mask   # testmode log
sudo ./edca-set wlp1s0 --vdev 0 --reset                          # harmless: defaults
sudo dmesg | tail -5
echo 0 | sudo tee /sys/module/ath11k/parameters/debug_mask
```

Expected: `Accepted by the driver`, and in dmesg
`testmode cmd wmi cmd_id 20493 ... buf_len 124`. There must be **no**
`firmware crashed` / recovery message. If the driver refuses, the error says why:
`ENETDOWN` = interface down, `EOPNOTSUPP` = no testmode.

### 3. Firmware applies the values and identifies the broadcast queue

The measurements above found CW capped at 1023. A previous procedure assumed
CW 32767 would cause about 210 ms mean backoff and reduce 10 Hz CAMs to 4–5/s;
that assumption does not hold on this firmware. Use a saturating test source or
a competing second node so a change in contention parameters is observable.
At 10 Hz on an idle channel, even CW 1023 can finish before the next CAM.

With DCC stopped and the OCB interface prepared:

1. Record a short baseline with the OCB load generator, for example:
   ```bash
   sudo python3 tools/edca/edca_load.py ocb --ocb-if wlp1s0 --seconds 5 --size 200
   ```
   It sends experimental EtherType `0x88B5` traffic outside DCC's gate. Repeat the
   same bounded load for each configuration; record sender/interface counters
   and preferably capture independent reception on a second node. These counts
   have different meanings. The helper uses blocking sends, so `--seconds`
   controls the loop duration and does not guarantee a strict stop deadline.
2. Apply defaults, record a baseline, then slow only BE:
   ```bash
   sudo ./edca-set wlp1s0 --vdev 0 --reset
   sudo ./edca-set wlp1s0 --vdev 0 --from-defaults --ac be --aifsn 15 --cwmin 1023 --cwmax 1023
   ```
3. Repeat with BK, VI and VO, using `--from-defaults` each time. Keep
   `ocb_tx_inflight=1` on the tested driver; unrestricted inflight load caused the
   recorded firmware crash. Do not use DCC's periodic `--cam-edca` concurrently.
4. Return to defaults and repeat the baseline:
   ```bash
   sudo ./edca-set wlp1s0 --vdev 0 --reset
   ```

A strong slowdown only when BE changes identifies BE as the broadcast contention
path under those conditions. No visible difference can mean insufficient offered
load, firmware behaviour or an unapplied command; an ACK alone does not resolve
which. A second station loading the channel makes standard-row differences easier
to distinguish, as the dated two-node experiment shows. Interface counters or
sender rates are not independent over-air delivery counts, particularly for
monitor injection. TXOP remains unverified.

Always finish with `--reset` or rejoin OCB. This restores driver defaults, not an
arbitrary configuration that existed before the experiment. After a firmware
recovery, follow the reload/setup procedure recorded above before trusting data.
