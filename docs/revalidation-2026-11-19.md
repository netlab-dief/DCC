# Functional and standards revalidation — 2026-11-19

[Documentation](README.md) · [Validation overview](validation.md) · [Standards](standards.md)

Historical evidence: the functional checks below passed, but complete ETSI
conformity was not established. CAM signing was absent, some switches were
experimental and local radio records did not replace independent RF testing.
Later findings are recorded in the [2026-12-04 audit](audit-standard-2026-12-04.md).

## Repeated checks

- `make -j2 all test`: updated build, 10 C++ executables and 13 Python tests
  passed, including the new randomized geometry tests.
- History: 16 deterministic random paths of 400 observations each. Every update
  compared emitted segments with represented original samples using an
  independent planar calculation and a coordinate-quantization margin.
  Existing straight, circle, reversal, stationary-noise, limits, gap,
  dateline and polar cases also passed.
- The geometry executable passed AddressSanitizer and UBSan without reports.
  This instrumentation covered history, not the entire stack.
- Hardware: 15 combinations of 10/15/20 dBm and nominal rates 6/9/12/18/24 passed
  ACK/power-readback checks. Rate 999 was rejected.
- 23 radio sessions: 20 matrix configurations, congestion/recovery, and two
  sessions with a real u-blox GPS on `/dev/ttyACM0`.
- 765 submissions: Submitted, Estimated_Accounted, injection copies and TX
  statuses matched in every session. No TX-failure flags, tshark errors,
  GN/BTP length mismatches or capture kernel drops.
- `wlan0`: OCB, 5900 MHz / 10 MHz; `wlan2`: monitor on the same phy1.
  `wlan1` was unchanged. Power 23 dBm, nominal multicast rate 6 and GPS serial
  settings were restored. PHY indices are run-local.

## Measurements by configuration

Matrix sessions lasted nominally 5 s plus startup/stop; real-GPS sessions lasted
nominally 10 s. Counts include any final worker submissions during stop. Sizes
are CAM payload bytes; intervals are TX-status medians, not measured PHY timing.

| Configuration | CAMs / TX statuses | CAM bytes | Median interval, ms | PathHistory points |
| --- | ---: | --- | ---: | --- |
| reactive-static | 6 | 43 | 1007.77 | 0 |
| reactive-forced | 45 | 41, 43 | 100.66 | 0 |
| adaptive-static | 6 | 43 | 1008.65 | 0 |
| adaptive-forced | 55 | 41, 43 | 100.73 | 0 |
| reactive-net | 47 | 41, 43 | 100.67 | 0 |
| adaptive-net | 44 | 41, 43 | 100.76 | 0 |
| gps-stationary | 6 | 43 | 1005.91 | 0 |
| gps-jitter | 6 | 43 | 1006.11 | 0 |
| gps-moving | 27 | 41, 43, 52 | 201.34 | 0, 1 |
| gps-no-fix | 0 | — | — | — |
| gps-clock-offset | 0 | — | — | — |
| gps-dropout | 3 | 43 | 996.61 | 0 |
| adaptive-gps-stationary | 5 | 43 | 1002.3 | 0 |
| adaptive-net-gps-stationary | 5 | 43 | 1006.71 | 0 |
| reactive-net-gps-moving | 35 | 41, 43, 52 | 130.86 | 0, 1 |
| adaptive-net-gps-moving | 33 | 41, 43, 52 | 131.85 | 0, 1 |
| gps-forced-jitter | 58 | 41, 43 | 100.71 | 0 |
| gps-turning | 25 | 41, 43, 52, 60, 69, 78 | 201.3 | 0, 1, 2, 3, 4 |
| net-eirp-offset | 47 | 41, 43 | 100.7 | 0 |
| priority-7 | 58 | 41, 43 | 100.68 | 0 |
| reactive-congestion | 233 | 41, 43 | 100.76 | 0 |
| real-gps-reactive | 11 | 43, 52 | 1006.82 | 0, 1 |
| real-gps-adaptive-net | 10 | 43, 52 | 1006.94 | 0, 1 |


Forced cases, static `reactive-net`/`adaptive-net`, `gps-forced-jitter`,
`net-eirp-offset` and `priority-7` used nominal 100 ms generation. Other GPS cases
used normal policy. `priority-7` deliberately overrides the ordinary TC2/UP3
mapping and does not validate that standard mapping.

## Specific observations

The real GPS supplied checksummed status-A GPRMC/GNRMC. It was used sequentially
after verifying no competing process had the port open. The two sessions sent
11 and 10 CAMs, with medians 1006.82 and 1006.94 ms. This demonstrated stationary
operation with the physical receiver under these conditions. History contained
zero or one point, consistent with small position changes.

Simulated no-fix and UTC-plus-10-s cases sent no CAMs. Stopping data after about
1 s stopped transmission after freshness expired. Sub-metre jitter did not fill
history; the turning case included up to four LF history points. Geometric error
and limits were checked separately by the geometry tests.

Synthetic CBR was 0% for 3 s, 35% for 3 s, 45% for 3 s, 55% for 3 s, 80% for
6 s, then 0% for 24 s. Radio/transmission were real; no RF congestion was created.
Telemetry progressed upward from UNKNOWN through all five states to RESTRICTIVE,
then downward one state at a time to RELAXED. It produced 233 CAMs and showed
nominal rates 6/12/18/24. EIRP offset +2.5 dB advertised 25 at configured 23 dBm
with flooring. Default TID was 3; override TID was 7. Without NET, SHB extension
bytes were zero.

A separate binary analyzer checked CAM v2/id2, station ID 4316, GN SHB/BTP-B,
hop limit, traffic class, lengths, lifetime, BTP port, TID and DCC-MCO. Observed
model-based limits:

- Maximum estimated Ton: **480 µs**.
- Maximum estimated airtime in a rolling second: **4160 µs**.
- Minimum TX-status spacing minus preceding estimated Ton: **43725.15 µs**.

These diagnostics use the 10 MHz OFDM model and TX-status timestamps. They do
not measure actual channel timing or traffic outside this application's gate.

## Standards review at the time

The review used the fixed editions in [standards.md](standards.md).
Software verification is distinct from certification.

| Area | Reference | Result and boundary |
| --- | --- | --- |
| CAM containers, UPER, unavailable data | EN 302 637-2 V1.4.1 §7, Annexes A/B | Covered codec constraints, units, LF and capture decoding passed; variable size is expected |
| CAM triggers/timing/LF | EN 302 637-2 §6.1.3 | Threshold/timer tests passed; normal limits 100–1000 ms, forced mode experimental |
| CAM security | EN 302 637-2 §6.2.2.2 | Missing signing, Authorization Tickets, BitmapSsp and TS 103 097 security |
| PathHistory | EN 302 637-2 §B.38; SAE J2735 (2009) | VSC-A selection checked on sampled paths; complete SAE comparison still open; 1 m is calibration |
| Reactive DCC | TS 102 687 V1.2.1 §5.3 | Adjacent transitions and response checked; project table is declared, Annex A informative |
| Adaptive DCC | TS 102 687 §5.4 | Equations, filter, clamps, pairs/UTC slots tested; run with/without NET; no hard real-time claim |
| CROSS/ACC/NET/FAC entities | TS 103 175 V1.1.1 §§5–7 | Contracts/integration checked; local-only mode does not satisfy the full GN/ITS-G5 REQ002 profile |
| DCC_NET | TS 102 636-4-2 V1.4.1 §§5–7 | Parser, aggregation, duplicates, wrap, expiry and integration tested; MCO seen locally; independent exchange unproven |
| TC/UP/AC | TS 102 636-4-2 §8, table 4 | Default TC2/UP3 checked; priority 7 retains TC2 and deliberately deviates |
| Airtime/duty cycle/Toff | EN 302 571 V2.1.1 §4.2.10.2 | Model/gate tests and capture estimates consistent; physical conformity unproven |
| CBR | EN 302 571 §4.2.10.1 | Survey/invalid-input handling tested; −85 dBm threshold and ±3% equivalent accuracy uncalibrated |
| PHY/power/EDCA | EN 302 663 V1.3.1; EN 302 571 | ACK/readback, OCB, TID and RATE checked; actual modulation, EIRP, contention, sensitivity, emissions and coexistence untested here |

Stationary medians around 1006–1009 ms show execution jitter; nominal timers do
not guarantee strict Linux process timing. Construction taking 50 ms or more is
discarded, but no exhaustive worst-case loaded measurement was performed.
Local captures do not replace independent reception or RF uncertainty estimates.

GN TST uses generation time; CAM generationDeltaTime uses RMC time when present.
Full EPV/acquisition semantics, including stationary rules, remained open; correct
units and epoch alone do not close that audit.

## Primary references consulted

The editions and official URLs are retained in the [standards profile](standards.md):
EN 302 637-2 V1.4.1, TS 102 687 V1.2.1, TS 103 175 V1.1.1,
TS 102 636-4-2 V1.4.1, EN 302 636-4-1 V1.4.1, EN 302 663 V1.3.1,
and EN 302 571 V2.1.1. TS 103 175 was downloaded from the official source when
the web reader could not open it.

## Evidence and reproduction

Ignored local directories:

```text
build/cam-size-validation-20261119-162853/
build/cam-size-validation-20261119-163203/
build/cam-size-validation-20261119-163441/
```

They contain JSON, independent binary audit results, PCAPs, decoded TSVs, logs
and per-session telemetry. The first includes suite/sanitizer logs; the second,
hardware checks and CBR phases; the third, real NMEA input and summary.
Reproduction scripts in these directories require privileges and this host's
configuration; they check for another DCC instance or serial reader first.
`make clean` deletes this evidence.

This historical revalidation changed no production code: it added randomized
geometry tests and made conformity gaps explicit in documentation.
