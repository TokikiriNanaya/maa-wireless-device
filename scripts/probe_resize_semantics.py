# -*- coding: utf-8 -*-
"""Figure out DroidCast width/height resize semantics.

Question: requesting (w,h) returned (h,w) earlier — is the *content*
rotated (useless) or just the container written portrait (usable)?
Save samples for visual check.
"""
import socket
import struct
import time

OUT = r'D:\WorkSpace\MaaAssistantArknights\maa_fastcap\dist'
HOST = ('127.0.0.1', 53516)


def grab(path, fn, timeout=6.0):
    t0 = time.time()
    s = socket.create_connection(HOST, timeout=timeout)
    s.sendall(('GET /%s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' % path).encode())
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
    if fn and body:
        with open(fn, 'wb') as f:
            f.write(body)
    print('%-46s %5.0f ms %6.1f KB -> %dx%d %s' % (path, wall, len(body) / 1024, w, h, fn))


# native reference first
grab('screenshot?format=jpeg&quality=80', OUT + r'\sem_native.jpg')
time.sleep(0.4)
# portrait-written target that SHOULD yield landscape 1280x720? try both writes
grab('screenshot?format=jpeg&width=720&height=1280&quality=80', OUT + r'\sem_720x1280.jpg')
time.sleep(0.4)
grab('screenshot?format=jpeg&width=1280&height=720&quality=80', OUT + r'\sem_1280x720.jpg')
time.sleep(0.4)
grab('screenshot?format=jpeg&width=960&height=540&quality=80', OUT + r'\sem_960x540.jpg')
