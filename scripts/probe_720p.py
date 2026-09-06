# -*- coding: utf-8 -*-
"""Benchmark the exact HTTP request the new DLL makes (720p device-side
downscale) vs native-res, measured over the same adb-forward transport the
DLL uses (127.0.0.1:53516). Median of runs.
"""
import socket
import struct
import time

FORWARD = ('127.0.0.1', 53516)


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
        return None, 0, 0, 0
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
    return len(body), w, h, wall


def bench(label, path, n=7):
    vals = []
    for _ in range(n):
        sz, w, h, ms = http_get(FORWARD, path)
        if sz:
            vals.append((ms, sz, w, h))
        time.sleep(0.2)
    if not vals:
        print('%-40s FAIL' % label)
        return
    vals.sort()
    ms, sz, w, h = vals[len(vals) // 2]
    print('%-40s %6.0f ms  %7.1f KB  %dx%d   (n=%d)' % (label, ms, sz / 1024, w, h, len(vals)))


print('transport: adb forward 127.0.0.1:53516 (same as DLL)')
print('--- native-res baselines ---')
bench('native q85 (old v1.4 style)', 'screenshot?format=jpeg&quality=85')
bench('native q70', 'screenshot?format=jpeg&quality=70')
time.sleep(0.4)
print('--- new DLL request (width=720&height=1280) ---')
bench('NEW w720 h1280 q85        ', 'screenshot?format=jpeg&width=720&height=1280&quality=85')
print('--- other resize candidates ---')
bench('w960 h540 q85 (landscape)  ', 'screenshot?format=jpeg&width=960&height=540&quality=85')
bench('w640 h360 q85 (landscape)  ', 'screenshot?format=jpeg&width=640&height=360&quality=85')
