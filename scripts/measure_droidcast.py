# -*- coding: utf-8 -*-
"""Probe DroidCast cost structure: quality / resize params / direct vs forward.

Serial HTTP requests to 127.0.0.1:53516 (adb forward) and optionally the
device LAN IP. Keeps MAA's own frames in mind (device service is single
threaded) — modest request count, take medians.
"""
import socket
import struct
import time

FORWARD = ('127.0.0.1', 53516)
DIRECT = ('192.168.123.201', 53516)   # phone LAN IP (may be unreachable)


def http_get(hostport, path, timeout=6.0):
    t0 = time.time()
    s = socket.create_connection(hostport, timeout=timeout)
    req = ('GET /%s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' % path)
    s.sendall(req.encode())
    data = b''
    while True:
        try:
            c = s.recv(65536)
        except socket.timeout:
            break
        if not c:
            break
        data += c
    s.close()
    wall = (time.time() - t0) * 1000
    _, _, body = data.partition(b'\r\n\r\n')
    if len(body) < 4:
        return None, 0, 0, 0, wall
    # JPEG dims via SOF scan
    w = h = 0
    i = 2
    while i < len(body) - 9:
        if body[i] != 0xFF:
            i += 1
            continue
        m = body[i + 1]
        if m in (0xC0, 0xC1, 0xC2, 0xC3):
            h, w = struct.unpack('>HH', body[i + 5:i + 9])
            break
        i += 1
    return len(body), w, h, body, wall


def bench(label, hostport, path, n=5):
    vals = []
    for _ in range(n):
        sz, w, h, _, ms = http_get(hostport, path)
        if sz:
            vals.append((ms, sz, w, h))
        time.sleep(0.25)
    if not vals:
        print('%-42s FAIL' % label)
        return
    vals.sort()
    ms, sz, w, h = vals[len(vals) // 2]
    print('%-42s %5.0f ms  %6.1f KB  %dx%d   (n=%d)' % (label, ms, sz / 1024, w, h, len(vals)))


print('=== cost structure (median of runs) ===')
bench('forward q85 native   (current)', FORWARD, 'screenshot?format=jpeg&quality=85')
bench('forward q70 native          ', FORWARD, 'screenshot?format=jpeg&quality=70')
bench('forward q55 native          ', FORWARD, 'screenshot?format=jpeg&quality=55')
time.sleep(0.5)
bench('forward q85 width=1280      ', FORWARD, 'screenshot?format=jpeg&width=1280&quality=85')
bench('forward q85 width=960       ', FORWARD, 'screenshot?format=jpeg&width=960&quality=85')
bench('forward q85 width=960 h=540 ', FORWARD, 'screenshot?format=jpeg&width=960&height=540&quality=85')
time.sleep(0.5)
print('=== transport: adb forward vs LAN direct ===')
bench('forward q70 native (repeat) ', FORWARD, 'screenshot?format=jpeg&quality=70')
bench('LAN direct q70 native       ', DIRECT, 'screenshot?format=jpeg&quality=70')
