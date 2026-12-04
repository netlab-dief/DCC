# Validation and evidence guide

[Documentation](README.md) · [Field procedure](field-validation.md) ·
[Known limitations](known-limitations.md)

Use software tests for deterministic behaviour and independent radio measurements
for physical claims. Existing reports describe their own runs; they do not prove
that every later revision has the same behaviour.

## Software checks

```bash
make test
make test-cpp
make test-python
```

The current Makefile lists 12 portable C++ executables and adds
`test_radio_netlink` on Linux. Python unittest discovers the CLI, dashboard and
CBR-generator suites. CLI cases skip when `./dcc` is absent, so a passing portable
run with skips is not a Linux application build. Ubuntu CI builds `dcc` before
running `make test`.

| Suite / area | Coverage |
| --- | --- |
| State machine and control | Reactive persistence, adaptive equations and gate constraints/debt |
| Sampler and HTT | Timing/validity logic, text parsing, counters, history and path resolution |
| CAM and path history | Source parsing, encoding/decoding, generation, transports, lifecycle, enqueue and geometry |
| Architecture and manager | Entity contracts, shared admission, simulated radio, lifecycle and failures |
| NET and topology | SHB parsing/encoding, aggregation, neighbours, freshness and OCB relationships |
| EDCA and console | WMI bytes/category mapping and synchronized output |
| Linux backend | Synthetic Netlink/HTT worker inputs and radio-error paths without live hardware |
| Python | CSV/dashboard handling, synthetic trace generation and CLI validation |

The opt-in `check_radio_hardware` executable is excluded from `make test`. It
changes radio power/rate. Run it only on the prepared target with DCC stopped:

```bash
make build/tests/check_radio_hardware
sudo ./build/tests/check_radio_hardware wlan0
```

See [diagnostic and cleanup](usage.md#opt-in-radio-hardware-check) for the exact
settings, restore behaviour and limitations.

## Existing evidence in chronological context

| Evidence | Outcome recorded | Boundary |
| --- | --- | --- |
| [Initial radio checks](radio-validation.md), 2026-11-19 | 15 power/rate combinations accepted with power readback | Kernel configuration, not physical rate/EIRP |
| [CAM capture](cam-validation-2026-11-19.md), 2026-11-19 | 795 enqueues matched local successful TX statuses across seven runs | Same-PHY capture; no independent receiver |
| [CAM sizes](cam-size-validation-2026-11-19.md), 2026-11-19 | 430 statuses; variable payload/history sizes | Before geometric history selection |
| [Path history](path-history.md#radio-check-after-implementation--2026-11-19), 2026-11-19 | 42 matched local statuses after selection | Simulated GPS and local capture |
| [Revalidation](revalidation-2026-11-19.md), later on 2026-11-19 | 765 matched submissions/statuses in 23 sessions, including two real-GPS sessions | Real GPS demonstrated locally; independent NET exchange still open |
| [EDCA experiments](edca-set.md), 2026-12-01 | Broadcast uses BE parameters on the tested patched ath11k; runtime contention changes measured | Host/driver/firmware-specific; no generic queue guarantee |
| [Code audit](audit-standard-2026-12-04.md), 2026-12-04 | Portable suites, targeted defect reproductions and codec analysis | macOS audit; no new Linux/RF validation |

Early reports mention phy0; later reports mention phy1. Treat PHY indices as
run-local observations and discover the current relationship with `iw dev`.
Likewise, an early report's untested real GPS was exercised by the later
revalidation. Historical report text should be read with its date and scope.

## Measurements still needed

Use the [field procedure](field-validation.md) for independent reception, real
GPS payload comparison, neighbour expiry and remote-load propagation. For OCB
TX, follow the [transport-specific checklist](cam-ocb-transport.md#hardware-verification-still-required).
HTT needs firmware-window age/continuity fixes plus RF comparison, including
traffic addressed to other stations and own TX. Physical bitrate, EIRP, airtime,
Toff and station-wide duty cycle need independent measurements with uncertainty
and background traffic recorded. Standards conformance also requires closing
the software/profile gaps in [known limitations](known-limitations.md).

## Recording a reproducible experiment

Record the Git revision and local changes, complete commands, controller and
backend, interface-to-PHY/channel/width mapping, kernel/driver/firmware and patch
versions, GPS configuration, antenna/cable assumptions, clock synchronization,
other TX traffic, duration and acceptance criteria. Retain console output, all
CSV logs, captures and analysis scripts. Separate local injection/TX-status
records from packets received by another radio.

Controller and CAM CSVs append across runs; NET truncates at startup. Archive logs
before restarting when necessary. Raw artifacts under `build/` are ignored by
Git and removed by `make clean`; copy evidence to a durable experiment directory
before cleaning. A fresh checkout contains the tracked reports, not necessarily
the listed raw captures or host-specific reproduction scripts.
