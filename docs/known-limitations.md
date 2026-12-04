# Known limitations and experimental scope

[Documentation](README.md) · [Standards](standards.md) · [Validation](validation.md)

This page describes the working tree reviewed on 2026-12-04. The detailed
[audit](audit-standard-2026-12-04.md) records the original revision, reproductions
and finding IDs. This documentation pass does not fix controller/radio behaviour.

## Open software findings

| Audit ID | Current behaviour | Implication for use |
| --- | --- | --- |
| F01 | HTT delivers an earlier firmware result as a scalar; the sampler timestamps the current callback | The 150 ms freshness check does not establish true firmware-window age or UTC phase |
| F02 | HTT lost-window counts do not reach controller continuity checks; numerically valid newest records can be accepted after gaps | Apparent consecutive samples need not represent consecutive radio windows |
| F04 | NET wakes adaptive control at its random aggregation phase; even UTC slot labels select updates | A separate UTC-aligned 200 ms execution timer is not implemented |
| F05 | Monitor TX without NET checks monitor type/state but not the complete measurement/TX PHY/channel relationship | Operators must verify the shared PHY/channel and model width; OCB TX has stronger startup checks |
| F06 | GN Common Header mobility flags remain zero | Moving-vehicle CAM content does not produce the corresponding GN mobility indication |
| F07 | GN position timestamp uses packet construction time while CAM may reuse an older RMC fix | GN timestamp does not consistently preserve position-acquisition semantics |
| F08 | OCB estimate at `dcc` rate is frozen before dispatch; radio rate may change meanwhile | The estimate can be too short; the default fixed nominal 6 model avoids this specific race |
| F09 | HTT history reset retains `order_confirmed_` | Ordering evidence can survive a history reset |
| F10 | Generator defaults to `cbr`; reader expects `fake_cbr_value`; the last value has no expiry | Supply `--output fake_cbr_value`, use positive timing arguments and remove the file after the experiment |
| F11 | Unused legacy RSSI/power helpers contain resource/parsing defects; `getTxPower()` returns a constant | Use current radio managers/radiotap paths; review legacy helpers before reuse |
| F12 | NET requires finite power readback but does not compare it with the requested upper limit | Readback availability is checked; upper-limit enforcement and radiated power remain unproven |

F03 (unbounded TX enqueue under the radio mutex) has been corrected in the
working tree: nonblocking enqueue, 5 ms retry waits outside the mutex and a 50 ms
deadline, with revalidation per attempt. A timeout stops TX and retains the
reservation. This does not impose a real-time bound on driver configuration or
an already running HTT request.

## Profile and measurement boundaries

| Area | Boundary |
| --- | --- |
| Security | No CAM signing, Authorization Tickets, BitmapSsp, secured-GN verification or decapsulation |
| NET | Opt-in CLI; the GN/ITS-G5 profile has conditional NET requirements. Sparse second-maximum and SHB offset interpretations are documented in the NET guide |
| CROSS resource advice | `estimated_idle_time` is delta-derived and can be shorter than the idle time imposed by other gate limits; use the admission interval/gate for actual permission |
| CBR | Counter ratios have not been calibrated against the RF threshold/equivalent-accuracy requirements; own-TX contribution to HTT `rx_clear` is unverified |
| Airtime | Estimates assume legacy OFDM, 10 MHz timings, one broadcast attempt and the stated frame/rate model; no per-packet physical start/end feedback |
| Budget scope | The gate covers this instance's cooperating producers. Other processes, firmware traffic and other DCC instances are not accounted |
| EDCA | UP/TID is a logical mapping. The tested patched ath11k uses BE parameters for broadcast; `--cam-edca vo` changes BE parameters, not GN traffic class |
| Driver dependence | HTT and WMI EDCA depend on driver/firmware support; the tested ath11k patches are not bundled here |
| Facilities | Single CAM adapter, without multi-service Release 2 Resource Management, ALI/ALI groups or multichannel allocation |
| Path history | Geometric selection tested against sampled paths; complete SAE J2735 (2009) equivalence remains open |
| Station type | Static and GPS modes describe a passenger car; running on an RSU does not create the RSU CAM profile |
| Timing | Linux scheduling and driver delays affect generation/control. Nominal periods are not hard real-time guarantees |

Successful configuration ACKs, TX-status copies and complete decoding are useful
evidence within their scope. They do not establish independent reception,
physical bitrate, radiated EIRP, RF CBR accuracy or station-wide Ton/Toff/duty-cycle
conformity. See [validation](validation.md) before making a conformity claim.
