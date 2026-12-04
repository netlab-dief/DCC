# CAM transport over an OCB interface (`--cam-tx-ocb`)

[Overview](../README.md) · [Usage](usage.md) · [CAM guide](../cam/README.md) ·
[DCC_NET](dcc-net.md)

DCC can hand CAMs to the kernel in two ways. The default is unchanged; the OCB
transport is selected explicitly.

| | Monitor (default) | OCB (`--cam-tx-ocb <if>`) |
| --- | --- | --- |
| TX interface | 2nd positional argument, a radiotap monitor | `<if>`, an nl80211 OCB netdev (`ARPHRD_ETHER`) |
| Buffer passed to `sendto()` | radiotap + 802.11 QoS data + LLC/SNAP + GN + BTP-B + CAM | Ethernet II: `ff:ff:ff:ff:ff:ff`, MAC of `<if>`, EtherType `0x8947` + GN + BTP-B + CAM |
| Socket | `AF_PACKET/SOCK_RAW`, `ETH_P_ALL` | `AF_PACKET/SOCK_RAW`, protocol 0 (TX only), `sll_protocol = 0x8947` |
| 802.11 header, LLC/SNAP, sequence | Built by DCC | Built by mac80211/driver |
| Priority | QoS TID in the injected header | `SO_PRIORITY = 256 + UP` |
| Bitrate | DCC rate frozen per packet in radiotap RATE | DCC rate requested as multicast rate (`NL80211_CMD_SET_MCAST_RATE`); **not guaranteed per packet** |
| TX power / rate control target | 1st positional argument | `<if>` (both settings are per virtual interface in mac80211) |
| Monitor required | Yes | Only with `--dcc-net` (reception) |

`--cam-tx-ocb` only selects the transport. CAMs are still enabled with
`--cam-static` or `--cam-gps <device>`; all other CAM options are unchanged.

## Commands

```bash
# Historical monitor injection (unchanged)
sudo ./dcc wlan0 wlan2 --cam-static
sudo ./dcc wlan0 wlan2 --limeric --cam-gps /dev/ttyACM0

# OCB Ethernet transport, no monitor ('-' = no radiotap interface)
sudo ./dcc wlan0 - --cam-static --cam-tx-ocb wlan0
sudo ./dcc wlan0 - --limeric --cam-gps /dev/ttyACM0 --cam-tx-ocb wlan0

# OCB transport; CBR measured on another virtual interface of the same PHY
sudo ./dcc mon0 - --cam-static --cam-tx-ocb wlan0

# OCB transport with DCC_NET: the monitor is still needed for reception
sudo ./dcc wlan0 wlan2 --dcc-net --cam-static --cam-tx-ocb wlan0

# Airtime model at the DCC-requested multicast rate (explicit assumption)
sudo ./dcc wlan0 - --cam-static --cam-tx-ocb wlan0 --cam-ocb-airtime-rate dcc
```

The second positional argument may be `-` only when no monitor is needed: never
with radiotap CAMs or `--dcc-net`. With `--cam-tx-ocb` and without `--dcc-net`,
a monitor name is accepted but unused (the startup log says so).

## Startup validation (read-only)

Before any radio configuration, DCC reads (ioctl + `NL80211_CMD_GET_INTERFACE`)
and checks; it never changes interface type, channel or state:

* the OCB interface exists, is UP, exposes `ARPHRD_ETHER`, is nl80211 iftype OCB
  and has joined a channel (frequency and width reported);
* the channel is in the 5 GHz band and 10 or 20 MHz wide (airtime model limits);
* the CBR interface (1st argument) and, with `--dcc-net`, the monitor are on the
  same wiphy as the OCB interface. Different names are expected;
* if those interfaces report a channel, frequency/width/center must equal the
  OCB channel. If one reports none (common for a monitor sharing a channel
  context), a `[MAIN] ATTENZIONE` line states that it is not verified.

Any mismatch stops DCC with an error; there is no fallback to the monitor path.
The CAM sender repeats existence/UP/`ARPHRD_ETHER` checks when opening its socket.

## Bitrate

On OCB, DCC's existing `RateManager` already detects the iftype and uses
`NL80211_CMD_SET_MCAST_RATE`; with `--cam-tx-ocb` it is applied to the OCB TX
interface. Broadcast Ethernet frames are sent at the driver's multicast/broadcast
rate. mac80211 or the firmware (e.g. ath11k `WMI_VDEV_PARAM_MCAST_DATA_RATE` /
`BCAST_DATA_RATE`) decides the actual rate; the kernel ACK only confirms that
the setting was accepted. There is no per-packet rate control on this path, no
readback and no radiotap RATE. Logs say so explicitly.

## Priority and EDCA

The CAM priority (`--cam-priority`, default UP3) is set as `SO_PRIORITY = 256 + UP`
and read back. For a non-IP EtherType, `cfg80211_classify8021d()` honours only
`skb->priority` in 256..263 as an explicit 802.1D priority; 0..7 would be ignored
and fall back to UP0. mac80211 treats OCB as QoS-capable in
`__ieee80211_select_queue()` and maps UP to AC (0,3 → BE; 1,2 → BK; 4,5 → VI;
6,7 → VO), possibly downgraded by ACM. Limits:

* this selects the local AC queue; whether a QoS Control/TID appears on air for
  OCB broadcast frames depends on the kernel/driver header construction;
* drivers with 802.3 encapsulation offload or firmware queues may apply their
  own mapping;
* on ath11k (measured, see [edca-set](edca-set.md)) group-addressed CAMs use
  the BE EDCA parameters whatever the priority: OCB Ethernet frames get the
  non-QoS TID 16, and even injected QoS frames with TID 6 use BE. Use
  `--cam-edca` (below) to give CAMs the channel access of another category;
* without `--cam-edca`, AIFS/CW/TXOP are not configured by DCC;
* values above 6 require `CAP_NET_ADMIN` (DCC runs as root).

## CAM EDCA on ath11k (`--cam-edca`)

Since `--cam-priority` cannot change the channel access of broadcast CAMs on
ath11k, `--cam-edca <ac>` changes the parameters of the queue they actually
use. DCC writes the standard AIFSN/CWmin/CWmax of the chosen category into the
**BE** queue of the OCB vdev:

| `--cam-edca` | BE queue becomes (AIFSN / CWmin / CWmax) |
| --- | --- |
| `vo` (or 6, 7) | 2 / 3 / 7 |
| `vi` (or 4, 5) | 3 / 7 / 15 |
| `be` (or 0, 3) | 6 / 15 / 1023 (the default) |
| `bk` (or 1, 2) | 9 / 15 / 1023 |

```bash
sudo ./dcc wlp1s0 - --cam-static --cam-tx-ocb wlp1s0 --cam-edca vo
sudo ./dcc wlp1s0 - --cam-static --cam-tx-ocb wlp1s0 --cam-edca 6 --cam-edca-vdev 0
```

* Without `--cam-edca` nothing is sent: the driver/mac80211 defaults apply.
* The other three queues are sent with the driver defaults: mac80211 OCB values,
  plus the ath11k `ocb_vo_*` overrides on VO. TXOP stays 0.
* Mechanism: `WMI_VDEV_SET_WMM_PARAMS` through the ath11k nl80211 testmode
  passthrough, the same one used by [edca-set](edca-set.md). Startup fails if
  the OCB interface is not ath11k or the driver refuses the command.
* mac80211 restores its defaults on OCB leave/join, interface down/up and
  firmware recovery, and the firmware has no readback. DCC therefore re-sends
  the values every 5 s. A failure is logged once, and so is the recovery.
* On exit (Ctrl+C / SIGTERM) DCC sends the defaults back. After a crash or
  `kill -9`, reset with `sudo ./edca-set <if> --vdev 0 --reset` or rejoin OCB.
* Do not run `edca-set` against the same vdev while DCC uses `--cam-edca`: DCC
  overwrites its values within 5 s.
* `--cam-edca-vdev` (default 0) selects the OCB vdev; see
  [finding the vdev id](edca-set.md#finding-the-vdev-id).
* Effect measured with a second station loading the channel: see the
  [edca-set results](edca-set.md#with-a-second-station-loading-the-channel-2026-12-01-14211425).
  On an idle channel the parameters make almost no difference, as expected.

## Estimated airtime

The gate still admits and accounts every CAM with an **estimated** airtime. The
Ethernet length is never used as the radio length. The PSDU is reconstructed as:

```text
PSDU = 26 (802.11 QoS data header, assumed) + 8 (LLC/SNAP) + (Ethernet length − 14) + 4 (FCS)
```

mac80211 builds a 24-byte 3-address header for OCB, plus 2 bytes when QoS data is
used. The model takes 26 bytes. That gives the same PSDU as the monitor frame for
the same CAM. No security header or A-MSDU is assumed.

The rate cannot be frozen per packet, so the default model rate is **6 Mb/s**,
the lowest 5 GHz OFDM rate. It gives the largest modelled airtime among the supported legacy OFDM rates,
under the stated header/10 MHz/single-attempt assumptions. This is a conservative
rate choice, not a guarantee covering arbitrary firmware transmissions.
`--cam-ocb-airtime-rate dcc` uses the rate DCC requested instead. This is an
assumption that the driver honours `mcast_rate`. A fixed value (`6`…`54`) asserts
that rate. Timings use the same 10 MHz model as the monitor path. Its timing constants match 10 MHz and overestimate 2× at 20 MHz for the same
modelled PSDU/rate; actual frame format/rate still needs measurement. 5 MHz channels are rejected because the
model would underestimate.

### DCC-rate estimate race

`--cam-ocb-airtime-rate dcc` snapshots a requested rate before reservation. The
controller can change the multicast rate before enqueue; no packet-specific RATE
binds the OCB frame to the estimate. A faster old estimate followed by a slower
configured rate can underestimate airtime (audit F08). The fixed default nominal
6 estimate avoids this specific race. Higher fixed model rates also require
independent justification.

## DCC_NET

The DCC-MCO field is written at the frame's declared GN offset. For OCB frames,
the EtherType and GN SHB header are validated; radiotap is never parsed.
Reception remains on the monitor. Own frames are filtered by the TX
interface's MAC, which is the GN address in OCB mode.

## Telemetry

Counters retain their meaning: Generated, Replaced, Expired, Invalidated,
Submitted (successful `sendto()`, handed to the kernel) and Estimated_Accounted
(estimated airtime charged to the gate). Console labels include `Accodati` and
`Contabilizzati (stima)` respectively. A successful `sendto()` does not
confirm physical transmission on either path.

## Automated checks

`make test` covers, without hardware:

* Ethernet structure (broadcast DA, OCB SA, EtherType bytes `0x89 0x47`), exact
  reuse of the GN/BTP/CAM bytes and UPER decoding (`tests/test_cam.cpp`);
* GN lifetime update on both paths; 802.11 sequence only on the monitor path;
  OCB TX preparation changes only the lifetime byte;
* refusal of radiotap RATE/sequence operations on OCB frames and of mismatched
  declared encapsulations;
* PSDU/airtime model, `SO_PRIORITY` mapping, DCC-MCO patch on Ethernet frames;
* byte-identical monitor frames (`make_frame`) and all pre-existing tests;
* topology validation rules (`tests/test_ocb_topology.cpp`), manager consistency
  (`tests/test_dcc_manager.cpp`) and CLI errors (`tests/test_cli.py`).

## Hardware verification still required

The [EDCA experiments](edca-set.md) provide host-specific queue/contention
evidence; they do not complete the following end-to-end transport checks.
Outstanding measurements include:

1. Over-air frame: capture CAMs from `--cam-tx-ocb` on a second station or a
   monitor; check 802.11 header type (QoS vs non-QoS), LLC/SNAP `0x8947`, the
   GN/BTP/CAM payload and the source MAC.
2. Actual bitrate: check the received rate for each DCC rate (6/12/24) after
   `SET_MCAST_RATE` on the target driver (ath11k firmware) at 10 MHz.
3. EDCA: determine the actual broadcast queue and over-air TID on the target
   driver/firmware. Do not expect `--cam-priority` to change channel access on
   the tested ath11k, where both transports used BE parameters. Validate
   `--cam-edca` separately under contention.
4. TX power: check that per-vif power set on the OCB interface applies to
   these frames (received RSSI vs setting) and that readback matches.
5. Airtime: compare estimates with measured channel occupancy.
6. DCC_NET in OCB mode: two-node exchange, own-frame filtering on the monitor.
7. Coexistence: OCB TX together with a monitor on the same PHY, and absence of
   a monitor (`-`), on the target kernel/driver.
