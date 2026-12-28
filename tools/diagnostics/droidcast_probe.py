#!/usr/bin/env python3
"""Probe DroidCast HTTP parameter sensitivity (JPEG quality / requested size) with fresh connections.

Run while MAA is idle (DroidCast serves frames serially). Requires `adb forward tcp:53516 tcp:53516`.

Examples:
  python droidcast_probe.py
  python droidcast_probe.py --host 192.168.x.x --port 53516 --requests 15
"""
import argparse
import socket
import time


def one(host, port, width, height, quality, timeout=5.0):
    t0 = time.perf_counter()
    with socket.create_connection((host, port), timeout=timeout) as s:
        t1 = time.perf_counter()
        req = (
            f"GET /screenshot?format=jpeg&width={width}&height={height}&quality={quality} HTTP/1.1\r\n"
            "Host: localhost\r\nConnection: close\r\n\r\n"
        ).encode()
        s.sendall(req)
        t2 = time.perf_counter()
        buf = bytearray()
        while True:
            chunk = s.recv(65536)
            if not chunk:
                break
            buf.extend(chunk)
    t3 = time.perf_counter()
    hdr_end = bytes(buf).find(b"\r\n\r\n")
    head = bytes(buf[:hdr_end]) if hdr_end >= 0 else bytes(buf[:200])
    status_line = head.split(b"\r\n", 1)[0].decode("latin-1", errors="replace")
    body = bytes(buf[hdr_end + 4:]) if hdr_end >= 0 else b""
    if not status_line.startswith("HTTP/") or " 200 " not in status_line + " " or body[:2] != b"\xff\xd8":
        raise SystemExit(
            f"DroidCast is not serving JPEG frames right now ({status_line}, body {len(body)} B). "
            "Start MAA and connect once so the DLL brings up DroidCast and adb forward tcp:53516."
        )
    return (t3 - t0) * 1000, (t1 - t0) * 1000, len(body)


def med(vals):
    vals = sorted(vals)
    return vals[len(vals) // 2]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--host", default="127.0.0.1", help="Host of DroidCast (127.0.0.1 via adb forward)")
    ap.add_argument("--port", type=int, default=53516)
    ap.add_argument("--requests", type=int, default=15, help="Samples per parameter set (after 2 warmups)")
    args = ap.parse_args()

    cases = [
        ("720p q85 (current)", 720, 1280, 85),
        ("720p q75", 720, 1280, 75),
        ("720p q65", 720, 1280, 65),
        ("540p q85", 540, 960, 85),
        ("tiny 64x64 q85 (overhead)", 64, 64, 85),
        ("1080p q85", 1080, 1920, 85),
    ]

    print(f"Target: {args.host}:{args.port} | fresh TCP per request (Connection: close)")
    for label, w, h, q in cases:
        for _ in range(2):
            one(args.host, args.port, w, h, q)
        tot, xfer, sz = [], [], []
        conns = []
        for _ in range(args.requests):
            total, conn, size = one(args.host, args.port, w, h, q)
            tot.append(total)
            conns.append(conn)
            sz.append(size)
        mt, mc, msz = med(tot), med(conns), med(sz)
        mbps = (msz / 1e6) / (mt / 1000) if mt > 0 else 0
        print(
            f"{label:<28} total p50={mt:6.1f} ms (connect {mc:.1f})  p90={sorted(tot)[int(len(tot)*0.9)]:6.1f} ms  "
            f"body={msz//1024:5d} KB  (~{mbps:.1f} MB/s)"
        )


if __name__ == "__main__":
    main()
