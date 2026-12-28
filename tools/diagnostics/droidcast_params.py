"""探测 DroidCast 的 HTTP 参数：质量/尺寸到底哪个被采纳，以及载荷-耗时关系。"""
import socket
import time

HOST, PORT = '127.0.0.1', 53516


def one(query):
    t0 = time.perf_counter()
    s = socket.create_connection((HOST, PORT), 1.0)
    req = ('GET /screenshot?%s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' % query).encode()
    s.sendall(req)
    buf = b''
    while True:
        d = s.recv(65536)
        if not d:
            break
        buf += d
    s.close()
    t1 = time.perf_counter()
    i = buf.find(b'\r\n\r\n')
    size = (len(buf) - i - 4) if i >= 0 else -1
    return (t1 - t0) * 1000, size


def run(label, query, n=12):
    one(query)
    T, S = [], []
    for _ in range(n):
        ms, sz = one(query)
        T.append(ms); S.append(sz)
    T.sort(); S.sort()
    k = len(T) // 2
    print('%-40s p50=%6.1fms  载荷中位=%8dB' % (label, T[k], S[k]))


Q = 'width=720&height=1280'
run('现状 quality=85', Q + '&format=jpeg&quality=85')
run('quality=30', Q + '&format=jpeg&quality=30')
run('q=30', Q + '&format=jpeg&q=30')
run('jpegQuality=30', Q + '&format=jpeg&jpegQuality=30')
run('compress=30', Q + '&format=jpeg&compress=30')
run('无 format 无 quality（默认）', Q)
run('scale=0.5', Q + '&format=jpeg&quality=85&scale=0.5')
run('width=360&height=640（真正小图）', 'width=360&height=640&format=jpeg&quality=85')
run('width=1280&height=720（横写）', 'width=1280&height=720&format=jpeg&quality=85')
