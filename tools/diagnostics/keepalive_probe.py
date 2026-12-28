"""对比取帧方式：新建连接 vs keep-alive 长连接，forward vs 直连 LAN。

read 按 Content-Length 精确读取（keep-alive 下服务端不会关连接）。
"""
import re
import socket
import time

Q = 'width=720&height=1280&format=jpeg&quality=85'
REQ_CLOSE = ('GET /screenshot?%s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' % Q).encode()
REQ_KA = ('GET /screenshot?%s HTTP/1.1\r\nHost: localhost\r\n\r\n' % Q).encode()
CLEN = re.compile(rb'Content-Length:\s*(\d+)', re.I)


def read_close(s):
    buf = b''
    while True:
        d = s.recv(65536)
        if not d:
            break
        buf += d
    return buf


def read_exact(s, n):
    buf = b''
    while len(buf) < n:
        d = s.recv(min(65536, n - len(buf)))
        if not d:
            break
        buf += d
    return buf


def parse(buf):
    i = buf.find(b'\r\n\r\n')
    if i < 0:
        return None, None
    m = CLEN.search(buf[:i])
    if not m:
        return None, None
    n = int(m.group(1))
    return n, buf[i + 4:i + 4 + n]


def bench_new_conn(host, port, n=25):
    t = []
    for _ in range(n):
        t0 = time.perf_counter()
        s = socket.create_connection((host, port), 2.0)
        s.sendall(REQ_CLOSE)
        read_close(s)
        s.close()
        t.append((time.perf_counter() - t0) * 1000)
    return t


def bench_keepalive(host, port, n=25):
    try:
        s = socket.create_connection((host, port), 2.0)
        s.settimeout(3.0)
        s.sendall(REQ_KA)
        head = b''
        while b'\r\n\r\n' not in head:
            d = s.recv(4096)
            if not d:
                s.close()
                return None
            head += d
        n1, _ = parse(head)
        if n1 is None:
            s.close()
            return None
        read_exact(s, max(0, n1 - (len(head) - head.find(b'\r\n\r\n') - 4)))
        s.close()
    except Exception:
        return None
    # 正式测量：一条连接反复用
    t = []
    try:
        s = socket.create_connection((host, port), 2.0)
        s.settimeout(3.0)
        for _ in range(n):
            t0 = time.perf_counter()
            s.sendall(REQ_KA)
            head = b''
            while b'\r\n\r\n' not in head:
                d = s.recv(4096)
                if not d:
                    raise IOError('closed')
                head += d
            n1, _ = parse(head)
            body_have = len(head) - head.find(b'\r\n\r\n') - 4
            if body_have < n1:
                read_exact(s, n1 - body_have)
            t.append((time.perf_counter() - t0) * 1000)
        s.close()
    except Exception as e:
        print('   (keep-alive 中途失败: %s)' % e)
        return t if t else None
    return t


def show(label, t):
    if not t:
        print('%-30s 失败/不支持' % label)
        return
    t = sorted(t)
    k = len(t)
    print('%-30s p50=%6.1f  p90=%6.1f  max=%6.1f  (n=%d)'
          % (label, t[k // 2], t[int(k * .9)], t[-1], k))


print('=== adb forward (127.0.0.1:53516) ===')
show('新建连接（现状）', bench_new_conn('127.0.0.1', 53516))
show('keep-alive 长连接', bench_keepalive('127.0.0.1', 53516))
print()
print('=== 直连设备 LAN (192.168.123.201:53516) ===')
show('新建连接', bench_new_conn('192.168.123.201', 53516))
show('keep-alive 长连接', bench_keepalive('192.168.123.201', 53516))
