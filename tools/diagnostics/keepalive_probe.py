#!/usr/bin/env python3
"""Compare fresh TCP vs keep-alive HTTP for DroidCast, and optionally verify idle-socket reuse.

Examples:
  python keepalive_probe.py
  python keepalive_probe.py --requests 50 --stability 200 --idle-s 30
  python keepalive_probe.py --lan-host 192.168.123.222   # optional direct LAN test (no adb forward)
"""
import argparse
import re
import socket
import time

QUERY = "width=720&height=1280&format=jpeg&quality=85"
REQ_CLOSE = (f"GET /screenshot?{QUERY} HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n").encode()
REQ_KA = (f"GET /screenshot?{QUERY} HTTP/1.1\r\nHost: localhost\r\n\r\n").encode()
CLEN = re.compile(rb"Content-Length:\s*(\d+)", re.I)


def recv_response_exact(s):
    """Read one HTTP response by Content-Length on a persistent connection."""
    head = b""
    while b"\r\n\r\n" not in head:
        chunk = s.recv(65536)
        if not chunk:
            raise OSError("server closed connection")
        head += chunk
    idx = head.find(b"\r\n\r\n")
    m = CLEN.search(head[:idx])
    if not m:
        raise OSError("missing Content-Length")
    status_line = head.split(b"\r\n", 1)[0].decode("latin-1", errors="replace")
    if " 200 " not in status_line + " ":
        raise OSError(f"non-200 response ({status_line}); is DroidCast running and forwarded?")
    need = int(m.group(1))
    have = len(head) - (idx + 4)
    body = bytearray(head[idx + 4:])
    while have < need:
        chunk = s.recv(min(65536, need - have))
        if not chunk:
            raise OSError("server closed mid-body")
        body.extend(chunk)
        have += len(chunk)
    return bytes(body[:need])


def bench_close(host, port, n):
    out = []
    for _ in range(n):
        t0 = time.perf_counter()
        with socket.create_connection((host, port), timeout=3.0) as s:
            s.sendall(REQ_CLOSE)
            data = bytearray()
            while True:
                d = s.recv(65536)
                if not d:
                    break
                data.extend(d)
            first_line = bytes(data).split(b"\r\n", 1)[0].decode("latin-1", errors="replace")
            if " 200 " not in first_line + " ":
                raise SystemExit(f"DroidCast non-200 response ({first_line}); connect MAA once so DroidCast runs.")
        out.append((time.perf_counter() - t0) * 1000)
    return out


def bench_keepalive(host, port, n):
    out = []
    with socket.create_connection((host, port), timeout=3.0) as s:
        s.settimeout(3.0)
        for _ in range(n):
            t0 = time.perf_counter()
            s.sendall(REQ_KA)
            recv_response_exact(s)
            out.append((time.perf_counter() - t0) * 1000)
    return out


def show(label, vals):
    if not vals:
        print(f"{label:<34} failed / no data")
        return
    v = sorted(vals)
    print(f"{label:<34} n={len(v):<4} p50={v[len(v)//2]:6.1f} ms  p90={v[int(len(v)*0.9)]:6.1f} ms  max={v[-1]:6.1f} ms")


def run_pair(label, host, port, n):
    print(f"=== {label} ({host}:{port}) ===")
    show("fresh TCP (Connection: close)", bench_close(host, port, n))
    show("keep-alive (single socket)", bench_keepalive(host, port, n))


def run_stability(host, port, n, idle_s):
    print(f"\n=== Keep-alive stability: {n} frames + {idle_s}s idle reuse ({host}:{port}) ===")
    ok, reconnects = 0, 0
    lat = []
    s = socket.create_connection((host, port), timeout=3.0)
    s.settimeout(3.0)
    for i in range(n):
        t0 = time.perf_counter()
        try:
            s.sendall(REQ_KA)
            recv_response_exact(s)
            lat.append((time.perf_counter() - t0) * 1000)
            ok += 1
        except OSError as e:
            print(f"  frame {i}: socket error ({e}) -> reconnecting")
            reconnects += 1
            s.close()
            s = socket.create_connection((host, port), timeout=3.0)
            s.settimeout(3.0)
        if idle_s > 0 and i == n // 2 - 1:
            print(f"  idling {idle_s}s mid-run...")
            time.sleep(idle_s)
    s.close()
    show("stability run frames", lat)
    print(f"completed {ok}/{n} frames, reconnects={reconnects}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--host", default="127.0.0.1", help="adb forward host (default 127.0.0.1)")
    ap.add_argument("--port", type=int, default=53516)
    ap.add_argument("--lan-host", default="", help="Optional phone LAN IP for direct (no forward) comparison")
    ap.add_argument("--requests", type=int, default=30)
    ap.add_argument("--stability", type=int, default=0, help="If >0, also run N sequential keep-alive frames")
    ap.add_argument("--idle-s", type=float, default=10.0, help="Idle pause inside the stability run")
    args = ap.parse_args()

    run_pair("adb forward", args.host, args.port, args.requests)
    if args.lan_host:
        try:
            run_pair("direct LAN (bypassing adb)", args.lan_host, args.port, args.requests)
        except OSError as e:
            print(f"direct LAN test failed (device hotspot/firewall?): {e}")
    if args.stability > 0:
        run_stability(args.host, args.port, args.stability, args.idle_s)


if __name__ == "__main__":
    main()
