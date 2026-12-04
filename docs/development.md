# Developer guide

[Documentation](README.md) · [Architecture](architecture.md) · [Usage](usage.md)

This guide explains how the software is assembled and where to make changes.
The architecture guide defines the runtime contracts; the standards profile
explains which behaviours are requirements and which are project choices.

## Design and development rationale

The application combines a Linux radio backend with testable C++ control
entities. `DccManager` composes ACC, CROSS and optional NET. Hardware calls are
behind `DccRadio`, allowing the manager and its error/lifecycle paths to run
against simulated hardware in tests. Entity names describe in-process roles;
there are no separate ACC/NET daemons or external gate service.

The CAM codec and schemas were imported from `ETSI_stack/cam_c++` and remain
bundled under `cam/`. The integration uses complete UPER payloads rather than
the historical fixed 50-byte payload and binary/hex conversion. Handwritten
CAM generation, frame handling and sender logic sit outside the generated codec.
A separate stack checkout or ASN.1 generation step is not required to build.

Generation runs independently of transmission so a congested transmitter does
not stop GPS processing or message generation. One pending slot keeps the newest
CAM. Every producer must share one gate per channel to retain a common airtime
debt. Accounting follows successful kernel enqueue because the production path
has no per-packet PHY completion feedback.

The default monitor transport builds radiotap and 802.11 explicitly. The optional
OCB transport gives Ethernet frames to mac80211/firmware. `tx::Frame` records the
encapsulation and GN offset so GN decoration/lifetime code can serve both paths
without treating Ethernet bytes as radiotap.

HTT acquisition has a separate worker because debugfs open/read can wait for
firmware. This protects the user-space sampler from blocking, but does not
establish accurate firmware measurement timestamps or eliminate kernel lock
contention. See [current timing limitations](known-limitations.md).

## Source reading order

| Step | Files | Questions answered |
| --- | --- | --- |
| 1 | `src/app/main.cpp` | How are options validated, interfaces selected and workers stopped? |
| 2 | `src/dcc/dcc_manager.*`, `dcc_contracts.h` | Who owns the entities and routes control, feedback and telemetry? |
| 3 | `src/dcc/dcc_cross.*`, `dcc_state_machine.*`, `dcc_adaptive.h` | How does an observation become a policy? |
| 4 | `src/dcc/dcc_access.*`, `airtime_gate.*`, `radio_limits.h` | How are freshness, radio configuration and shared admission enforced? |
| 5 | `src/radio/dcc_radio.*`, `CBRReader.*`, `cbr_sampler.*`, `htt_cca.*` | How does hardware input reach the controller? |
| 6 | `src/net/dcc_network.*`, `gn_receiver.*`, `dcc_net.*` | How are remote observations parsed, aggregated and advertised? |
| 7 | `cam/cam_generation.h`, `cam_sender.*`, `tx_enqueue.h` | How are pending versions, enqueue retries and accounting coordinated? |
| 8 | `cam/cam_message.*`, `frame_ops.h`, `airtime_estimator.h`, `path_history.h` | How are payloads, transport frames, estimates and history constructed? |

`src/common/its_time.h` centralizes UTC/ITS conversion; `src/common/tx_frame.h`
defines encapsulation. `cam/cam_telemetry.h` and `tools/dashboard.py` define the
CAM log writer and reader. Legacy helpers in `src/common/utils.cpp` are not all
used by the current application; see audit F11 before reusing them.

## Build structure

The Makefile builds bundled C codec objects and handwritten C++17 objects under
`build/`, then links `./dcc`. Generated dependency files track includes. Generated
forwarding headers in `build/include/` preserve CAM's older relative includes;
do not edit these generated headers. `make tools` builds `edca-set` separately.

```bash
make
make test
make tools
```

A clean rebuild is `make clean` followed by `make`. Archive any captures below
`build/` first. The full binary needs Linux/libnl; portable tests do not need a
radio. See [test coverage](validation.md) for platform differences and skips.

## Runtime paths

### Startup and shutdown

`main` validates CLI combinations and, for OCB TX, reads the interface topology.
Optional `CamEdca` is started before the manager. The manager starts Access and
acquisition, optional NET, then the controller. CAM starts only after control is
running. The main loop monitors worker errors and samples CAM telemetry.

On shutdown the manager stops/joins CAM, disables admission, stops NET and
acquisition, joins control and disables admission again. Control restart resets
pairing/state; it does not clear gate debt or an uncertain reservation. The
optional EDCA helper restores driver defaults on orderly exit. Power and bitrate
remain at their last requested settings. A debugfs request already in the driver
may delay termination until its timeout.

### One control observation

The sampler publishes a value with local timestamps, slot, sequence and validity.
Without NET the manager consumes it directly. With NET, a separate aggregation
worker publishes global observations and wakes control. CROSS checks input and
continuity, computes policy, and gives Access a deadline-bound budget. Access
serializes power/rate changes and configures the gate without extending validity.
The current HTT timestamp and NET phase defects are documented explicitly in
[known limitations](known-limitations.md).

### One CAM submission

```mermaid
flowchart TD
    Source["Valid source data"] --> Generate["Generation rule and UPER encoding"]
    Generate --> Pending["Newest pending CAM"]
    Pending --> Reserve["Estimate airtime and reserve gate ticket"]
    Reserve --> Dispatch["Lock radio; recheck validity and decorate GN"]
    Dispatch --> Send{"Nonblocking enqueue"}
    Send -->|"Queue full; deadline remains"| Retry["Unlock; wait up to 5 ms"]
    Retry --> Dispatch
    Send -->|"Complete success"| Account["Charge estimated airtime once"]
    Send -->|"Timeout or error"| Failure["Propagate failure; retain closed reservation"]
```

Retry is bounded by a 50 ms enqueue deadline; every retry enters dispatch again.
The bound excludes earlier waits for admission and cannot bound all driver I/O.
Cancellation before enqueue adds no TX error; an already successful enqueue must
still be accounted. Consult `tx_enqueue.h` and the CAM tests before changing this
path, because releasing an uncertain reservation can permit unbudgeted traffic.

## Extending the software

| Change | Main integration points | Checks to update |
| --- | --- | --- |
| CLI option | `main.cpp`, typed options | CLI rejection/default tests and usage table |
| Controller policy | CROSS and algorithm classes | Formula/transition, continuity and architecture tests |
| Measurement backend | `DccRadio`, reader, sampler contract | Units, measurement age, gaps, resets and failure propagation |
| Radio operation | `src/radio/`, Access serialization | Linux backend error paths and explicit hardware validation |
| CAM field/source | Message builder, generation/source validation | UPER round trip, unavailable values, units and expiry |
| Transport | `tx::Frame`, sender, frame helpers | Encapsulation, GN offsets, lifetime, topology and model assumptions |
| Additional message service | Facilities advice and shared ACC gate | Multiple-producer admission, IDs, retained debt and accounting |
| CSV field | Writer and dashboard parser | Reader compatibility, session semantics and documented units |

Keep fractional CBR/delta separate from telemetry percentages. Use monotonic time
for expiry/deadlines and UTC slots for algorithm pairing. A timestamp attached to
a delivered value is not proof of when hardware measured it. Distinguish requested
settings, driver acceptance/readback and RF observations throughout code and logs.

Radio configuration, NET decoration and enqueue share the Access radio mutex.
Retry waits must remain outside it. Avoid adding controller or neighbour-state
locks around driver calls. Keep failure propagation active even when CAM is off.
Do not reset debt on an ordinary policy change or start a separate gate per producer.

## Documentation maintenance

Update the CLI reference when parser behaviour changes, architecture when
ownership/timing changes, and the affected feature guide when transport or radio
assumptions change. Record new validation as dated evidence with revision,
commands, driver/firmware, channel, counts and limitations. Keep old results as
historical observations; do not silently relabel them as tests of new code.
Use [known limitations](known-limitations.md) for the current status and preserve
the audit IDs when closing findings.
