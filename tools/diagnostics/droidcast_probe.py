"""拆分 DroidCast HTTP 截图链路的耗时构成，并测质量/尺寸敏感度。"""
import socket
import time

HOST, PORT = '127.0.0.1', 53516


def one(width=720, height=1280, q=85):
    t0 = time.perf_counter()
    s = socket.create_connection((HOST, PORT), 1.0)
    t1 = time.perf_counter()
    req = ('GET /screenshot?format=jpeg&width=%d&height=%d&quality=%d HTTP/1.1\r\n'
           'Host: localhost\r\nConnection: close\r\n\r\n' % (width, height, q)).encode()
    s.sendall(req)
    t2 = time.perf_counter()
    buf = b''
    while True:
        d = s.recv(65536)
        if not d:
            break
        buf += d
    s.close()
    t3 = time.perf_counter()
    i = buf.find(b'\r\n\r\n')
    size = (len(buf) - i - 4) if i >= 0 else -1
    return (t1 - t0) * 1000, (t2 - t1) * 1000, (t3 - t2) * 1000, (t3 - t0) * 1000, size


def run(label, **kw):
    one()  # 预热
    C, T, S, Z = [], [], [], []
    for _ in range(25):
        c, tr, rd, tot, sz = one(**kw)
        C.append(c); T.append(tr); S.append(sz); Z.append(tot)
    C.sort(); T.sort(); S.sort(); Z.sort()
    n = len(Z)
    print('%-24s 总p50=%6.1f | connect=%5.2f send=%4.2f | %4dKB | p90=%6.1f max=%6.1f'
          % (label, Z[n // 2], C[n // 2], T[1], S[n // 2] // 1024, Z[int(n * .9)], Z[-1]))


run('720p q85 (现状)', width=720, height=1280, q=85)
run('720p q75', width=720, height=1280, q=75)
run('720p q65', width=720, height=1280, q=65)
run('720p q50', width=720, height=1280, q=50)
run('小图64px q85 (固定开销)', width=64, height=64, q=85)
run('1080p q85', width=1080, height=1920, q=85)
