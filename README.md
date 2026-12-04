# DCC: Decentralized Congestion Control

DCC is a C++17 research application for congestion-control experiments on one
Linux ITS-G5 radio/channel. It measures Channel Busy Ratio (CBR), runs a reactive
or adaptive controller, requests TX power and legacy bitrate settings, and paces
its integrated Cooperative Awareness Message (CAM) sender using estimated airtime.
Optional DCC_NET exchanges channel-load information with neighbours.

The implementation follows an ETSI Release 1 profile with separate Access,
Cross-layer and Network entities and a CAM Facilities adapter. It is experimental:
CAMs are unsigned, airtime accounting records kernel enqueue rather than physical
transmission, and known timing/profile gaps remain. Start with the
[known limitations](docs/known-limitations.md) when interpreting research results.

## Start here

| Your goal | Read |
| --- | --- |
| Install and run your first experiment | [Usage guide](docs/usage.md) |
| Choose a reading path or find a topic | [Documentation index](docs/README.md) |
| Understand modules, threads and data flow | [Architecture](docs/architecture.md) |
| Understand implementation choices or modify the software | [Developer guide](docs/development.md) |
| Understand CAM construction, generation and accounting | [CAM guide](cam/README.md) |
| Select Ethernet/OCB instead of monitor injection | [CAM transports](docs/cam-ocb-transport.md) |
| Use ath11k firmware counters or tune contention | [HTT CBR](docs/cbr-htt.md), [EDCA tool](docs/edca-set.md) |
| Use neighbour load in the controller | [DCC_NET](docs/dcc-net.md) |
| Plan or assess measurements | [Validation guide](docs/validation.md), [standards profile](docs/standards.md) |

## Build

The full application requires Linux. On Debian/Ubuntu, from the repository root:

```bash
sudo apt update
sudo apt install build-essential pkg-config libssl-dev libnl-3-dev libnl-genl-3-dev iw python3
make
```

This produces `./dcc`; the ASN.1 codec is bundled. Python tools use the standard
library. A portable subset of the tests also runs on macOS.

## First run

Inspect the radio before selecting interface names:

```bash
iw dev
ip -brief link
```

DCC expects an already configured radio. It does not create interfaces, set their
type or join a channel. Follow [radio preparation](docs/usage.md#radio-preparation)
first. All names below are examples; `wlan0` is an OCB interface and `wlan2` a
monitor on the same PHY/channel.

```text
sudo ./dcc <measurement_interface> <monitor_interface|-> [options]
```

| Configuration | Command |
| --- | --- |
| Reactive control, no CAMs | `sudo ./dcc wlan0 -` |
| Adaptive control, no CAMs | `sudo ./dcc wlan0 - --limeric` |
| Static CAMs through monitor injection | `sudo ./dcc wlan0 wlan2 --cam-static` |
| Static CAMs through OCB Ethernet | `sudo ./dcc wlan0 - --cam-static --cam-tx-ocb wlan0` |
| GPS CAMs with adaptive control | `sudo ./dcc wlan0 wlan2 --limeric --cam-gps /dev/ttyACM0` |
| OCB CAMs and neighbour exchange | `sudo ./dcc wlan0 wlan2 --cam-static --cam-tx-ocb wlan0 --dcc-net` |

The first argument selects measurement. Power/bitrate also target it unless
`--cam-tx-ocb <if>` selects another OCB TX interface. The second argument is used
for monitor TX and/or NET reception; use `-` when neither is needed. Distinct
virtual interfaces on the same PHY/channel are expected in the monitor setup.
The [complete option reference](docs/usage.md#command-line-reference) lists
constraints and defaults.

Reactive control, survey measurement, no CAM generation and no NET are the
defaults. `--limeric` is the historical CLI name for adaptive control. A static
source normally generates at 1 Hz; `--cam-force-100ms` requests nominal 10 Hz
generation. Admission can reduce the enqueue rate in either case.

Press Ctrl+C or send SIGTERM to stop. Normal shutdown leaves the last power and
bitrate configured; [restore your baseline](docs/usage.md#opt-in-radio-hardware-check)
after the experiment.

## Observe a run

In another terminal on the same host:

```bash
python3 tools/dashboard.py
```

| File in the process working directory | Contents | Write policy |
| --- | --- | --- |
| `dcc_telemetry_log.csv` | Controller input, mode, requested radio settings | Append |
| `cam_telemetry_estimated_log.csv` | CAM lifecycle and estimated accounting | Append; session counters restart |
| `dcc_net_telemetry_log.csv` | Local/remote/global load and neighbours | Recreated at NET startup |

`Submitted` means a complete successful `sendto()`. `Estimated_Accounted` means
the gate charged an airtime estimate. Neither is a hardware delivery counter.
See [telemetry](docs/usage.md#telemetry) for every column and timing definition.

## Synthetic input and tests

Run these in separate terminals from the same directory:

```bash
python3 tools/cbr_generator.py --output fake_cbr_value
sudo ./dcc wlan0 - --fake-cbr
```

Synthetic input is reactive-only and replaces measurement values. Radio
configuration and enabled transmissions still operate on real hardware. Stop
the generator and remove `fake_cbr_value` to remove its last persistent value.

```bash
make test
```

Tests exercise algorithms, integration, CAM encoding, acquisition, tools and
failure handling without a radio. CLI tests skip if `./dcc` is absent; Linux adds
radio-backend tests. See [validation](docs/validation.md) for what these checks
establish and what needs independent RF measurements.

## Repository map

| Path | Purpose |
| --- | --- |
| `src/app/` | CLI, startup validation, monitoring and shutdown |
| `src/dcc/` | ACC/CROSS, controller algorithms, contracts, Facilities adapter and shared gate |
| `src/radio/` | Linux measurement, power/rate control, topology and EDCA backends |
| `src/net/` | NET aggregation, GN parsing and monitor receiver |
| `src/common/` | Logging, time conversion, frame/data types and legacy utilities |
| `cam/` | CAM producer/sender, codec, schemas and algorithm helpers |
| `tools/` | Dashboard, synthetic CBR generator and standalone EDCA tools |
| `tests/` | Portable tests, Linux backend tests and opt-in hardware diagnostic |
| `docs/` | Current guides and dated evidence reports |
| `build/` | Generated objects, headers and tests; also historical local evidence, if present |

`make clean` removes all of `build/`, including any locally retained evidence.
The root pages `USAGE.md`, `GUIDA_USO.md`, `DCC_NET.md` and `CODEBASE_ANALYSIS.md`
remain forwarding links for older references.

Authors: netlab-dief team.
