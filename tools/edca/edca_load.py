#!/usr/bin/env python3
"""Saturating load generator for edca-set tests (stdlib only, run as root).

Sends broadcast frames as fast as possible for a few seconds and reports how
many the radio actually took (tx_packets delta), so that EDCA changes of a few
milliseconds become visible as a throughput change.

  ocb      Ethernet frames on the OCB interface (same path as --cam-tx-ocb:
           no QoS header, ath11k TID 16).
  monitor  802.11 QoS data frames with an explicit TID injected on a monitor;
           SA = MAC of the OCB interface so mac80211 sends them through it.

EtherType 0x88B5 (IEEE local experimental) so ITS receivers ignore the frames.
The channel is fully occupied while this runs: keep --seconds short.
"""
import argparse
import os
import socket
import time

ETHERTYPE = 0x88B5


def mac_of(iface):
    with open(f"/sys/class/net/{iface}/address") as f:
        return bytes.fromhex(f.read().strip().replace(":", ""))


def tx_packets(iface):
    with open(f"/sys/class/net/{iface}/statistics/tx_packets") as f:
        return int(f.read())


def ocb_frame(src, size):
    return b"\xff" * 6 + src + ETHERTYPE.to_bytes(2, "big") + bytes(size)


def monitor_frame(src, tid, size):
    radiotap = bytes([0, 0, 8, 0, 0, 0, 0, 0])
    header = (bytes([0x88, 0x00, 0, 0]) + b"\xff" * 6 + src + b"\xff" * 6 +
              bytes([0, 0]) + bytes([tid & 0x0F, 0]))
    llc = bytes([0xAA, 0xAA, 0x03, 0, 0, 0]) + ETHERTYPE.to_bytes(2, "big")
    return radiotap + header + llc + bytes(size)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("mode", choices=["ocb", "monitor"])
    p.add_argument("--ocb-if", required=True, help="OCB interface (e.g. wlp1s0)")
    p.add_argument("--mon-if", help="monitor interface for mode 'monitor' (e.g. mon0)")
    p.add_argument("--tid", type=int, default=0, help="TID 0-7 for mode 'monitor' (0,3=BE 1,2=BK 4,5=VI 6,7=VO)")
    p.add_argument("--seconds", type=float, default=5.0)
    p.add_argument("--size", type=int, default=200, help="payload bytes")
    p.add_argument("--report-every", type=float, default=0.0,
                   help="also print the tx_packets rate every N seconds, with wall-clock time")
    a = p.parse_args()
    if a.mode == "monitor" and not a.mon_if:
        p.error("mode 'monitor' needs --mon-if")
    if not 0 <= a.tid <= 7:
        p.error("--tid must be 0-7")

    src = mac_of(a.ocb_if)
    tx_if = a.ocb_if if a.mode == "ocb" else a.mon_if
    frame = ocb_frame(src, a.size) if a.mode == "ocb" else monitor_frame(src, a.tid, a.size)
    sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, 0)
    sock.bind((tx_if, 0))

    counted = sorted({a.ocb_if, tx_if})
    before = {i: tx_packets(i) for i in counted}
    sent = errors = 0
    end = time.monotonic() + a.seconds
    start = time.monotonic()
    next_report = start + a.report_every if a.report_every > 0 else None
    last_time, last_count = start, before[a.ocb_if]
    while time.monotonic() < end:
        try:
            sock.send(frame)
            sent += 1
        except OSError:
            errors += 1
        if next_report is not None and time.monotonic() >= next_report:
            now, count = time.monotonic(), tx_packets(a.ocb_if)
            print(f"{time.strftime('%H:%M:%S')} {a.ocb_if} {(count - last_count) / (now - last_time):.1f}/s", flush=True)
            last_time, last_count = now, count
            next_report += a.report_every
    elapsed = time.monotonic() - start
    time.sleep(0.5)  # let the last frames complete
    after = {i: tx_packets(i) for i in counted}

    label = f"{a.mode}" + (f" TID {a.tid}" if a.mode == "monitor" else "")
    print(f"{label}: offered {sent / elapsed:.0f}/s (send errors {errors})")
    for i in counted:
        print(f"  {i}: tx_packets {(after[i] - before[i]) / elapsed:.1f}/s")


if __name__ == "__main__":
    if os.geteuid() != 0:
        raise SystemExit("run as root")
    main()
