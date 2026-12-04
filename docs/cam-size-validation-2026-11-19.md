# CAM size validation — 2026-11-19

[Documentation](README.md) · [Validation overview](validation.md) · [Path history](path-history.md)

Historical report: these captures predate geometric path-history selection.
For the subsequent implementation and its conformance boundary, see
[PathHistory](path-history.md). Counts and findings below describe these runs.

Twelve configurations were exercised in 17 radio sessions: 430 CAM TX-status
records and the same number of injection copies. Captures had no tshark decoding
errors, GN length mismatches, TX-failure flags or kernel drops. These results
check construction and driver submission, not reception on an independent radio.

## Environment and method

- `wlan0`: OCB, 5900 MHz / 10 MHz; `wlan2`: monitor on the same phy1.
  `wlan1` was unchanged. PHY indices are specific to this run.
- `make test`: nine C++ executables and 13 Python tests passed;
  `make -j2 all` produced an updated build.
- Each session had a nominal five-second measurement window plus startup/stop.
  A worker could complete a cycle during shutdown.
- Simulated GPS used checksummed GPRMC sentences on a pseudo-terminal at about
  10 updates/s. No physical GPS receiver was checked in these sessions.
- tcpdump captured frames; tshark and binary checks validated GN/BTP lengths.
  CAM byte counts exclude radiotap, MAC, LLC/SNAP, GN and BTP.
- Repeated configurations use the second measurement in the table. Intervals
  are medians between TX statuses, not guaranteed sustained frequencies.

## Measurements

| Configuration | CAM TX statuses | CAM bytes | Median interval, ms | Observed history points |
| --- | ---: | --- | ---: | --- |
| reactive-static | 6 | 43 | 1008.27 | 0 |
| reactive-forced | 58 | 41, 43 | 100.68 | 0 |
| adaptive-static | 6 | 43 | 1008.15 | 0 |
| adaptive-forced | 25 | 41, 43 | 100.69 | 0 |
| reactive-net | 46 | 41, 43 | 100.74 | 0 |
| adaptive-net | 44 | 41, 43 | 100.73 | 0 |
| gps-stationary | 6 | 43 | 1006.46 | 0 |
| gps-jitter | 6 | 43, 129, 216, 241 | 1006.38 | 0, 10, 20, 23 |
| gps-moving | 33 | 41, 43, 95, 147, 190, 241 | 150.66 | 0, 6, 12, 17, 23 |
| gps-no-fix | 0 | — | — | — |
| gps-clock-offset | 0 | — | — | — |
| gps-dropout | 3 | 43 | 986.1 | 0 |

The forced and two NET cases use `--cam-force-100ms`. Other GPS cases use normal
generation. `gps-jitter` changes latitude by less than 15 cm with declared speed
zero: it does not cross the 4 m motion threshold, but populated the old history.
`gps-moving` simulates about 22 m/s; `gps-no-fix` sends status V;
`gps-clock-offset` sends UTC 10 s ahead; `gps-dropout` stops input after about 1 s.

## Interpreting sizes

This implementation's base CAM occupied 41 bytes, or 43 with the low-frequency
container and empty history. Forced generation included LF initially and at the
first generation at least 500 ms after its previous inclusion, producing shorter
and longer CAMs. At normal stationary frequency, about 1 Hz, every CAM had LF.

Before geometric selection, coordinate jitter could grow history to the local
23-point limit, with observed sizes 43, 129, 216 and 241 bytes. These are
input-dependent measurements, not universal CAM sizes. NET patches four SHB
bytes without increasing CAM length.

Wireshark Length includes radiotap and other layers. In this local capture,
injection radiotap was 9 bytes and TX-status radiotap 13 bytes: the same 43-byte
CAM appeared as 130- and 134-byte records. These are two local records of one
submission. Other radios can report different metadata/FCS layouts.

## Standards interpretation and limits at the time

The project reference was EN 302 637-2 V1.4.1: §6.1.3 describes periodic LF
inclusion; §7.6.2 and Annex A define UPER ASN.1 with optional fields. The variable
sizes are consistent with that format. Section B.38 permits up to 23 history
points and references SAE J2735 selection. At the time of these captures, the
project retained previous fixes without that geometric selection/compression.
Successful decoding therefore did not establish history conformance. The later
[path-history guide](path-history.md) describes the replacement algorithm.
Forced generation is experimental and does not validate normal ETSI timing.

During the first static reactive run, CBR temporarily became invalid (`-1%`):
three CAMs expired and the maximum TX-status gap was about 4.33 s. The repeat
produced six CAMs with a median around 1.008 s. The second forced adaptive run
also sent fewer CAMs during unavailable CBR. These runs did not diagnose the
invalid survey readings; the effect was independent of GPS and payload size.

GPS cases showed about 1 Hz with a valid stationary fix, no generation for status
V or out-of-tolerance UTC, and cessation after source expiry when input stopped.
The ±2 s UTC tolerance and 2 s source validity are project policies.

In the first four fast captures, tcpdump left one or two submissions buffered at
exit without kernel drops. Repeating with `--immediate-mode` and a one-second
drain gave matching injection, TX-status and Submitted counts in all five repeats.

## Local evidence and cleanup

Ignored artifact directories:

```text
build/cam-size-validation-20261119-160251/
build/cam-size-validation-20261119-160435/
```

Each scenario contains `capture.pcap`, `decoded.tsv`, `dcc.log`, `tcpdump.log`
and telemetry CSVs. Directories also contain `results.json` and a reproduction
script; the first has `software-tests.log`. Scripts require privileges and alter
power/rate through DCC; adapt them before use on another host. Original power
23 dBm and nominal multicast rate 6 were restored; no test process remained.
`make clean` removes these local artifacts.
