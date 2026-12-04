# DCC code audit against ETSI references — 2026-12-04

[Documentation](README.md) · [Current limitations](known-limitations.md) ·
[Standards profile](standards.md) · [Validation overview](validation.md)

Audited revision: `633b96f23bced432567942ce043562b5eeec3e15`.
This English editorial revision preserves the finding IDs, evidence and scope of
the audit. Source line references below refer to the audited revision. F03 was
subsequently corrected in the working tree; its original finding remains below.

## Assessment

The code provides an experimental ITS-G5 Release 1 DCC implementation. Adaptive
equations, reactive progression, normal CAM generation and much of NET follow
the declared references. Complete conformity cannot be claimed: HTT measurement
timing, adaptive phase under NET, GN/security gaps and missing RF evidence remain.

Relative to ETSI TR 104 073 V2.1.1, the project implements some of the Release 1
functions reviewed by the report. It does not implement the Release 2 Facilities
Resource Management discussed there. The TR is a study; proposed mechanisms are
not automatically mandatory requirements, and their absence does not itself
violate Release 1 standards.

Findings distinguish software defects, normative deviations, declared
experimental choices and requirements needing hardware verification. No
conformity percentage is assigned: without an applicable PICS/test plan, such a
number would be arbitrary.

## Scope and method

The review covered application modules, handwritten CAM files, the ASN.1
integration in `cam/UtilsEncode/utils.c`, tools, tests, Makefile, CI workflows,
schemas and documentation. Generated ASN.1/runtime sources were compiled and
statically analyzed; this is not a formal absence-of-defects proof for every
runtime function, including unused codecs.

| Area at the audited revision | Size | Review |
| --- | --- | --- |
| `src/` | 48 files, 5,249 lines | Flows, contracts, timing, I/O and errors |
| Handwritten C++/headers directly in `cam/` | 10 files, 1,392 lines | Generation, GN/BTP, GPS, pending slot, transport, history, airtime and logs |
| `cam/UtilsEncode/` | 395 C/header files, about 38,163 lines | Manual integration review, compilation, static analysis of all 201 C files and sanitized CAM tests |
| `tools/` | 4 files, 654 lines | Dashboard, CBR generator, WMI EDCA and load generator |
| `tests/` | 17 C++/Python files, 2,911 lines | Coverage review and portable execution |
| Schemas, docs and build | 2 ASN.1 schemas, Markdown, Makefile, 2 workflows | Traceability, profile and historical-evidence boundaries |

Execution environment: macOS/Darwin arm64. The repository does not include the
board's ath11k/mac80211 patches or firmware source; this user-space audit cannot
establish their actual behaviour. Historical radio runs were not repeated.
No transmissions or board configuration changes were performed for this audit.

## References and editions

| Document | Audit use |
| --- | --- |
| [TR 104 073 V2.1.1](https://www.etsi.org/deliver/etsi_tr/104000_104099/104073/02.01.01_60/tr_104073v020101p.pdf) | Supplied report; §§5.2–5.5, 6–7 and controller-analysis annexes |
| [TS 102 687 V1.2.1](https://www.etsi.org/deliver/etsi_ts/102600_102699/102687/01.02.01_60/ts_102687v010201p.pdf) | Access, reactive §5.3, adaptive §5.4; informative Annexes A/B |
| [TS 103 175 V1.1.1](https://www.etsi.org/deliver/etsi_ts/103100_103199/103175/01.01.01_60/ts_103175v010101p.pdf) | Architecture, CROSS contracts, resource availability and limits |
| [TS 102 636-4-2 V1.4.1](https://www.etsi.org/deliver/etsi_ts/102600_102699/1026360402/01.04.01_60/ts_1026360402v010401p.pdf) | NET, aggregation, SHB and TC/UP/AC |
| [EN 302 636-4-1 V1.4.1](https://www.etsi.org/deliver/etsi_en/302600_302699/3026360401/01.04.01_60/en_3026360401v010401p.pdf) | GN format, position, timestamp and mobility |
| [EN 302 637-2 V1.4.1](https://www.etsi.org/deliver/etsi_en/302600_302699/30263702/01.04.01_60/en_30263702v010401p.pdf) | CAM generation, containers, timestamps and signing |
| [EN 302 571 V2.1.1](https://www.etsi.org/deliver/etsi_en/302500_302599/302571/02.01.01_60/en_302571v020101p.pdf) | CBR definition/accuracy, Ton, Toff and duty cycle |
| [EN 302 663 V1.3.1](https://www.etsi.org/deliver/etsi_en/302600_302699/302663/01.03.01_60/en_302663v010301p.pdf) | ITS-G5 access, PHY timing and EDCA |

These editions match the repository profile. Conclusions do not automatically
apply to other releases.

## Software findings

P1 affects measurement/control validity or can block operation; P2 concerns
profile, interoperability or robustness; P3 concerns narrower tools/unused paths.

### F01 — P1: HTT measurement receives the next callback's timestamp

**Sources:** `src/radio/CBRReader.cpp:369–405,431–505`,
`src/radio/cbr_sampler.cpp:73–93`, `src/radio/cbr_sampler.h:41–43`.

HTT consumes the previous request's result and launches the next request, but
returns only a float. The sampler assigns `measured_at = read_started` and the
current UTC slot. `completed_at` marks debugfs completion, not the firmware
window's end. The 150 ms check therefore bounds result-delivery age, while the
sampler's 90–110 ms test bounds successive pipeline consumptions rather than
firmware-window placement.

A value can be older than reported and paired with the wrong UTC interval.
Relevant references: TS 102 687 §5.4, TS 103 175 REQ006, EN 302 571 §4.2.10.1.
Return a structured measurement with source, sequence, window interval and
uncertainty; distinguish acquisition, firmware response and controller delivery.
Polling periodicity alone does not establish UTC-aligned radio measurement.

### F02 — P1: lost HTT windows do not break controller continuity

**Sources:** `src/radio/CBRReader.cpp:487–505`, `src/radio/htt_cca.cpp:251–285`,
`src/dcc/dcc_cross.cpp:51–59`.

The tracker detects advancement by multiple windows, but both `advanced` with
`new_windows > 1` and `unverified` reach `evaluate_window()`. Plausible counters
become valid; lost-window counts reach diagnostics only. Sampler sequences still
advance by one per callback, so CROSS can treat nonconsecutive radio windows as
consecutive observations, affecting adaptive pairing and reactive persistence.

Reproduction using fixtures a → b → c, where b → c advances two windows:

```text
HTT lost=1 accepted=1 window_valid=1
```

The Linux test at `tests/test_radio_netlink.cpp:132` explicitly expects a valid
value after the lost window. Separate numerical validity from control continuity
and propagate firmware gaps/sequence. The earlier HTT guide's claim that all
lost windows invalidate a slot did not match the implementation.

### F03 — P1: AF_PACKET enqueue had no wait bound

**Status: corrected in the working tree after this audit, 2026-12-04.**

Both transports now use nonblocking sockets and `MSG_DONTWAIT`, with a 50 ms retry
budget and 5 ms waits outside the radio mutex. Each attempt re-enters dispatch
and checks DCC validity, shutdown, deadline and CAM lifetime. Timeout reports a
TX error and retains the closed reservation without accounting. Cancellation
before enqueue does not add a TX error; an already successful send is accounted
once. Saturated datagram-socket tests cover timeout, cancellation, recovery and
expiry; an Access integration test covers concurrent configuration/revalidation.
Driver configuration retains its own I/O bounds: this is not a real-time bound
on the complete shutdown path.

Original finding: `cam/cam_sender.cpp:118,140,241–245`,
`src/dcc/dcc_access.cpp:74–83`, shutdown `cam/cam_sender.cpp:38–40`.
Blocking TX sockets used `sendto()` with flags zero and no `SO_SNDTIMEO` under
`radio_mutex_`. A congested socket/driver could wait indefinitely, preventing
radio configuration and worker join. This was an identified unbounded path,
not an observed hardware hang. The remedy was bounded/cancellable enqueue,
rechecking validity and lifetime before retries and retaining uncertain debt.

### F04 — P2: adaptive control inherits NET's random phase

**Sources:** `src/net/gn_receiver.cpp:87–96`, `src/dcc/dcc_manager.cpp:181–188`,
`src/dcc/dcc_adaptive.h:14–24`.

NET correctly randomizes aggregation phase, but its event also wakes adaptive
control. An even `floor(UTC_ms/100)` slot does not imply execution at
`UTC_ms mod 200 = 0` as required by TS 102 687 §5.4. Deterministic observations
at slots 1/2, published at 173/273 ms, produced:

```text
NET_phase_ms=73 adaptive_updated=1
```

This reproduces sample consumption, not Linux hardware scheduling jitter.
Keep NET's random phase and give adaptive execution a distinct UTC 200 ms timer
with an explicit available-sample selection policy.

### F05 — P2: monitor transport has incomplete PHY/channel validation

**Sources:** `src/app/main.cpp:195–226`, `cam/cam_sender.cpp:115–134`,
`src/radio/dcc_radio.cpp:18–23`, `src/net/gn_receiver.cpp:30–37`.

OCB TX validates PHY, type and channel. Monitor TX without NET checks an active
monitor but not its relationship to the measured radio. NET checks same PHY
without equivalent full channel validation on this path. Misnamed interfaces
can couple one radio's measurement to another's TX; an unchecked 5 MHz channel
would also make the 10 MHz airtime model underestimate duration.

Different virtual interfaces on the same PHY/channel are expected and supported;
this finding does not require the same netdev for measurement and injection.
Extend read-only topology checks to monitor TX and consider runtime channel changes.

### F06 — P2: GN Common Header always declares a stationary station

**Sources:** `cam/cam_message.cpp:171`, `cam/cam_message.h:22–23`.

Flags remain zero even when CAM data describe movement. EN 302 636-4-1 §9.7.2,
table 8 requires representation of `itsGnIsMobile`. At 10 m/s the reproduction
printed `Moving_GN_flags=0`. Represent station mobility in the profile and encode
it correctly; mobility is a station property, not a bit to toggle at each stop.

### F07 — P2: GN timestamp refreshes without new position acquisition

**Sources:** `cam/cam_message.cpp:114–115,176`, `cam/cam_sender.cpp:303–325`.

CAM retains RMC fix time, but GN LPV TST uses generation time, so reusing a fix
refreshes GN TST. EN 302 636-4-1 §9.5.2.2 defines acquisition time at the GN
router. Measurement and fix-receipt times can differ; reconstruction is not a
new acquisition. Fix at 60,000 ms and generation at 60,500 ms produced:

```text
GN_TST=60500 source_sample_ms=60000
```

Retain EPV/acquisition time and apply profile-specific rules, including stationary
behaviour. November's report had already left this semantic audit open.

### F08 — P2, conditional: DCC-rate OCB estimate can race with configuration

**Sources:** `cam/cam_sender.cpp:255–274`, `cam/cam_sender.h:43–57`,
`src/dcc/dcc_access.cpp:42–56,74–83`.

With `--cam-ocb-airtime-rate dcc`, estimation snapshots rate before reservation.
The controller can change multicast rate before dispatch, and OCB has no frozen
per-packet radiotap RATE. Estimating at 24 then sending after a change to 12 can
underestimate airtime even if the driver honors both requests. The default fixed
nominal 6 / 10 MHz model avoids this specific race. Higher fixed model rates
also need justification. Bind rate/estimate/reservation atomically or retain a
conservative rate-independent estimate, then verify actual RF rate.

### F09 — P3: HTT reset retains ordering evidence

**Sources:** `src/radio/htt_cca.h:119`, `src/radio/htt_cca.cpp:275–285`.

`reset()` clears `previous_` but not `order_confirmed_`; a later nonoverlapping
history can pass as `unverified`. Reproduction:
`HTT order_confirmed_after_reset=1`. Firmware order may remain stable, but reset
must state which acquisition guarantees it discards and which it retains.

### F10 — P3: generator and reader defaults differ

**Sources:** `tools/cbr_generator.py:93`, `src/radio/dcc_radio.cpp:29`.

The generator writes `cbr`; fake mode reads `fake_cbr_value`. Running both with
defaults silently leaves the reader on radio input. The guide already supplies
`--output fake_cbr_value`. Align defaults or expose a reader path. Positive
timing arguments also need validation (`--osc-period 0` can divide by zero).
The last file value persists without expiry after generation stops.

### F11 — P3: defects in legacy helpers outside the current control path

**Sources:** `src/common/utils.cpp:240–373,375–461,464–556,573–577`.

- `get_rssi_from_netlink()` / `get_all_rssi_from_netlink()` leak messages and lack
  systematic attribute-length/parsing checks.
- `get_rssi_from_iw()` omits `pclose()`, inserts the interface into a shell,
  misassociates a following signal line with the selected MAC and uses some
  unchecked null tokens.
- `setNewTxPower()` lacks socket/message checks and message cleanup.
- `getTxPower()` returns constant 24 rather than hardware readback.

Reference searches found no callers on the current application path. Production
power uses `TxPowerManager`; NET RSSI comes from radiotap. These are not active
controller failures, but the helpers need correction before reuse.

### F12 — P2: configured power is not checked against the requested limit

**Source:** `src/dcc/dcc_access.cpp:42–56`.

When required, readback need only exist and be finite. A value above the requested
upper limit leaves admission enabled. Production does not require readback
without NET. Real Access with a simulated backend produced:

```text
Power_requested=10 readback=30 ready=1
```

This establishes missing software validation, not actual transmission at 30 dBm.
The separate hardware diagnostic does compare request/readback. Production should
check the upper limit with explicit tolerance, accepting permissible driver
reductions but disabling admission on excess. Radiated power needs separate RF
measurement.

## Profile gaps and unproven properties

### G01 — CAM security and secured-GN reception

`cam/cam_message.cpp:171` generates unsecured GN; `src/net/dcc_net.cpp:24`
accepts Basic Header NH=Common Header only. Secured packets are correctly rejected
rather than parsed as plaintext. CAM signing, Authorization Tickets, BitmapSsp,
verification and decapsulation are absent. EN 302 637-2 §6.2.2.2 requires signing;
this prevents complete CAM conformity and limits NET interoperability with
secured peers. It is an already declared limitation.

### G02 — NET is optional in CLI but conditional in the profile

`main.cpp:72` defaults NET off, although CAMs still use GN SHB. TS 103 175 REQ002
and TS 102 636-4-2 §5.4 require NET when GeoNetworking operates over ITS-G5.
Local-only operation remains useful experimentally; the switch does not remove
the requirement when that profile applies.

### G03 — CROSS idle advice does not include all gate constraints

`src/dcc/dcc_cross.cpp:120–123` uses TS 103 175 REQ015's formula with the airtime
fraction. Reactive fraction remains 0.03 even when state/radio constraints are
stricter. At CBR 0.9 and estimated Ton 500 µs:

```text
CROSS idle_us=16167 required_radio_idle_us=621723 admission_us=1000000
```

The delta formula matches the cited expression, but `estimated_idle_time` is not
the complete enforced Toff. The current sender uses admission advice and the
gate enforces the guard, so this is not evidence of early CAM transmission.
Clarify the relationship between CBRa, granted resources and effective Toff
before claiming a fully equivalent CROSS/NET resource contract.

### G04 — RF CBR is not calibrated

Survey uses deltaBusy/deltaActive; HTT uses rx_clear/cnt. Names alone do not
prove ETSI-equivalent measurement. EN 302 571 §4.2.10.1 specifies a 100 ms
measurement at −85 dBm or an equivalent method within ±3%. Neither equivalence
nor that RF threshold is established here; HTT fixtures are explicitly synthetic.
Measure unrelated traffic, interference, external busy and own TX. Do not add
RX/TX to rx_clear without checking inclusion and avoiding double counting.

### G05 — Gate limits are enforced on estimates

Ton ≤4 ms, a rolling 30 ms/second ledger and CBR-dependent Toff operate on this
process's estimates. Successful `sendto()` and ACCOUNT do not establish physical
start/end, remote reception or EIRP. Firmware/kernel queues can alter intervals;
ACK/readback does not measure per-packet RF. Independent Ton/Toff/duty-cycle
measurements remain necessary; this audit is not EN 302 571 §5.3.11 testing.

### G06 — EDCA table and experimental application

`edca::ocb_defaults()` uses VO 2/3/7, VI 3/7/15, BE 6/15/1023, BK 9/15/1023
(AIFSN/CWmin/CWmax), TXOP zero. At 10 MHz, slot 13 µs and SIFS 32 µs give
AIFS 58/71/110/149 µs. `--cam-edca vo` copies VO parameters into BE because
project measurements place ath11k group traffic there; it does not change the
CAM to standard TC0/VO. Priority overrides likewise retain GN TC2.

WMI vdev ID is explicit (default zero), not discovered from the netdev. Restoring
defaults does not restore an arbitrary prior configuration. Record vdev identity,
patch/firmware version and the absence of EDCA readback in experiments.

### G07 — Gate budget covers one instance

Only producers sharing this gate are accounted. Other processes, DCC instances,
iperf/services and autonomous firmware traffic are outside it. Radio/station-wide
limits cannot be claimed from CAM estimates alone while other TX traffic exists.
System-level integration must aggregate all transmitters.

### G08 — Facilities and Release 2

`dcc_facilities.h` adapts advice to one CAM generator. There is no service
registration, flow request/allocator, CAM/CPM/DENM arbitration, ALI/ALI groups,
multichannel resource management or RM queue/drop notifications. TR 104 073
§§5.5, 6–7 studies such features. A packet gate is not BME service Admission
Control; variable payload/airtime support is useful groundwork, not that allocator.
Release 2 RM is outside the declared profile, not a Release 1 regression. The
TR's fairness algorithms and technique catalogue are not automatically mandatory.

### G09 — Other conformity boundaries

- Geometric history, units and caps are tested, but complete SAE J2735 (2009)
  equivalence is unproven; 1 m is calibration, not a universal ETSI requirement.
- Both source modes describe a passenger car. Running a synthetic vehicle CAM
  on an RSU does not implement that RSU's own CAM containers/rules.
- DCC review does not cover all EN 302 571 RF requirements, including emissions,
  sensitivity, radiated power, coexistence and protected zones.
- Accepting 20 MHz or a frequency outside the operating ITS-G5 channel does not
  establish a 10 MHz ITS-G5 profile.
- Nominal 10 ms CAM checks have no hard real-time guarantee. Earlier stationary
  medians were about 1006–1009 ms; no new RF latency measurements were made here.

## Consistent mechanisms and declared choices

| Mechanism | Audit assessment |
| --- | --- |
| Adaptive equations | Pair filter, α=0.016, β=0.0012, target 0.68, offset −0.00025/+0.0005 and delta 0.0006–0.03 match TS 102 687 §5.4; input provenance/timing remains problematic |
| Reactive transitions | Adjacent progression after initialization; invalid observations interrupt persistence |
| Reactive table | 50/100/200/400/1000 ms, 23/19/16/13/10 dBm and nominal 6/12/18/24/24 rates are project policies; Annex A is informative |
| RESTRICTIVE threshold | Current threshold is 65%, not 60%; use 30/40/50/65% when describing this revision |
| 0.62 versus 0.68 | GN/CTH and controller targets are distinct; TS 102 636-4-2 Annex A allows this distinction |
| Gate constraints | Toff, Ton maximum, rolling duty ledger and debt retention are implemented/tested in the model |
| Invalid input | Admission closes and NET never silently switches to local control, subject to F01/F02 |
| Normal CAM policy | 100–1000 ms, >4 m/>4°/>0.5 m/s, N_GenCam=3 and initial/≥500 ms LF follow the generation structure |
| Forced generation | Declared experiment; gate remains enforced; not evidence for the normal algorithm |
| Pending CAM | Latest version retained, no catch-up burst, expiry/lifetime checked, newer pending version survives older completion |
| GN/BTP/CAM | SHB, BTP-B port 2001, hop limit and CAM fields covered; F06/F07 and security remain |
| Default priority | TC2 → UP3 → AC_BE logical mapping; physical ath11k queues have G06 qualifications |
| Airtime | Full MAC/FCS/OFDM estimate excluding radiotap; Linux nominal 20 MHz rates correspond to half-rate PHY at 10 MHz, not HT/HE MCS indices |
| NET numerics | Aggregation, max/second-max, previous local term, expiry, duplicates and timestamp wrap implemented; sparse convention declared |
| ITS time | Known leap insertions tested; this does not resolve LPV acquisition semantics |
| Telemetry | Kernel submissions and estimated accounting are distinguished from hardware confirmations |

## Checks performed during the audit

`make test` passed 12 portable C++ executables: state machine, gate/control,
sampler, CAM, PathHistory, console, NET, architecture, manager, HTT, OCB topology
and WMI EDCA. Python discovered 17 tests: 10 ran/passed and seven CLI tests skipped
because the Linux binary was absent. `test_radio_netlink` is excluded on macOS;
its expectations were reviewed but it was not run. Manager tests use simulated
radio and do not test the real Linux driver.

A temporary harness linked actual CROSS, HTT tracker, GN/CAM and Access code:

```text
HTT lost=1 accepted=1 window_valid=1
HTT order_confirmed_after_reset=1
CROSS idle_us=16167 required_radio_idle_us=621723 admission_us=1000000
NET_phase_ms=73 adaptive_updated=1
Moving_GN_flags=0 GN_TST=60500 source_sample_ms=60000
Power_requested=10 readback=30 ready=1
```

Inputs were existing HTT fixtures a/b/c; CROSS CBR 0.9 with 500 µs feedback;
NET slots 1/2 published at 173/273 ms; a moving position at 10 m/s with fix
60,000 ms and construction 60,500 ms; and valid acquisition with simulated
power readback 30 dBm after a 10 dBm request.

`clang --analyze` covered all 201 C codec sources: no analysis/compilation errors,
17 warnings in seven files, mainly BER/OER, potential null access and runtime
bit operations. These require qualification; they are not 17 proven CAM-TX
vulnerabilities. Rebuilding the C codec and `test_cam`/dependencies with ASan and
UBSan produced `CAM tests passed` without reports in covered paths. LeakSanitizer
was not used. This is not exhaustive decoder fuzzing; qualify warnings and fuzz
the exposed decoder before using codecs on untrusted radio input.

No new RF testing, independent NET peer exchange or complete Linux backend
build/execution was performed in this audit.

## Follow-up priorities

1. Fix HTT provenance/age/uncertainty and continuity together (F01/F02) before
   claiming accurate ath11k DCC measurements.
2. F03 enqueue bound was subsequently implemented; retain regression coverage.
3. Separate adaptive timing from NET random phase (F04).
4. Complete monitor topology, power-upper-limit checks and GN mobility/acquisition
   fields (F05–F07, F12).
5. Reconcile OCB rate estimates, CROSS resources and enforced gate constraints;
   correct secondary tools and unused helpers.
6. Build/test on Linux, then independently measure RF CBR, rate, airtime,
   Toff/duty cycle, EDCA and NET interoperability.
7. Add security for complete CAM/GN conformity; add a full Facilities allocator
   only if extending the goal to Release 2 Resource Management.

The supported description is an experimental ath11k DCC/CAM implementation based
on ETSI Release 1 mechanisms, with estimated software limits and optional NET.
Full conformity requires the corrections and independent evidence described here.
