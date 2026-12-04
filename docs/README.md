# Documentation index

[Project overview](../README.md)

These guides describe the current working tree. Dated reports record earlier
checks; their results are bounded by the recorded revision, host and procedure.
The [known limitations](known-limitations.md) reconcile current operating
instructions with the findings of the latest code audit.

## Recommended reading paths

| Reader | Reading order |
| --- | --- |
| First-time operator | [Usage](usage.md) → [CAM](../cam/README.md) → [validation](validation.md) |
| New developer | [Architecture](architecture.md) → [development](development.md) → [limitations](known-limitations.md) → [standards](standards.md) |
| ath11k experimenter | [Radio preparation](usage.md#radio-preparation) → [OCB transport](cam-ocb-transport.md) → [HTT counters](cbr-htt.md) → [EDCA](edca-set.md) |
| Researcher assessing results | [Standards](standards.md) → [limitations](known-limitations.md) → [validation evidence](validation.md) |

## Current guides

| Document | Scope |
| --- | --- |
| [Usage](usage.md) | Build, interfaces, complete CLI, controllers, logs, dashboard and troubleshooting |
| [Architecture](architecture.md) | Entity ownership, contracts, synchronization, validity and gate timing |
| [Development](development.md) | Source reading order, design rationale, extension points and checks |
| [CAM](../cam/README.md) | Sources, encoding, generation, pending messages, QoS and airtime |
| [CAM transports](cam-ocb-transport.md) | Monitor/OCB differences, startup checks, EDCA and estimate assumptions |
| [Path history](path-history.md) | Geometric selection, representation, calibration and boundaries |
| [DCC_NET](dcc-net.md) | Neighbour state, aggregation, SHB bytes, freshness and interoperability |
| [HTT CBR](cbr-htt.md) | Firmware windows, parsing, continuity, debugfs and diagnostics |
| [EDCA tool](edca-set.md) | Standalone WMI tool, driver prerequisites, measured behaviour and reproduction |
| [Standards](standards.md) | Fixed reference versions and requirement-to-implementation mapping |
| [Known limitations](known-limitations.md) | Current defects, experimental choices and evidence limits |
| [Validation](validation.md) | Test commands, evidence catalogue and outstanding measurements |
| [Field procedure](field-validation.md) | Real GPS and independent two-node reception/NET checks |

## Dated evidence

| Report | What it records |
| --- | --- |
| [Radio checks, 2026-11-19](radio-validation.md) | Initial configuration and monitor-TX checks |
| [CAM capture, 2026-11-19](cam-validation-2026-11-19.md) | Seven runs, 795 matched enqueues and local TX statuses |
| [CAM sizes, 2026-11-19](cam-size-validation-2026-11-19.md) | Measurements before geometric path selection |
| [Functional revalidation, 2026-11-19](revalidation-2026-11-19.md) | Later checks including geometric history and real GPS |
| [Code audit, 2026-12-04](audit-standard-2026-12-04.md) | Findings F01–F12 and profile gaps G01–G09; F03 subsequently corrected |

The EDCA guide also contains dated 2026-12-01 measurements. Raw capture paths
listed in reports are local ignored artifacts; a fresh checkout need not contain
them. A dated test count describes that run, not the current suite size.

## Terminology and units

| Term | Meaning in this project |
| --- | --- |
| CBR | Busy/observation-time ratio; fraction internally, percent in most logs |
| Delta | Per-instance airtime budget fraction, not a packet rate |
| Ton / Toff | Estimated transmission duration / idle interval; generation timing is separate |
| Admission | Permission from the shared gate to attempt enqueue |
| Submission | Full frame accepted by the kernel socket |
| Accounting | Estimated airtime charged after submission |
| Legacy rate | Nominal Linux/radiotap 20 MHz rate label, not an HT/HE MCS index |
| Configured power | Driver readback, not a measurement of radiated EIRP |
| PHY / virtual interface | Physical radio / netdev attached to that radio |
| ACC / CROSS / NET / FAC | Access / Cross-layer management / Network / Facilities responsibilities |

At 10 MHz the physical rate associated with a legacy label is half its nominal
20 MHz value. Always state channel width and rate convention with measurements.
