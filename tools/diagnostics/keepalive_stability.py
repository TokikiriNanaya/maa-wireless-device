"""长连接稳定性测试：连续大量请求 + 空闲间隔后是否仍可用。

决定 DLL 能否安全地复用 socket（以及需要多激进的重连策略）。
"""
import re
import socket
import time

HOST, PORT = '127.0.0.1', 53516
REQ_KA = ('GET /screenshot?width=720&height=1280&format=jpeg&quality=85 '
          'HTTP/1.1\r\nHost: localhost\r\n\r\n').encode()
CLEN = re.compile(rb'Content-Length:\s*(\d+)', re.I)


def read_response(s):
    head = b''
    while b'\r\n\r\n' not in head:
        d = s.recv(4096)
        if not d:
            raise IOError('连接被服务端关闭')
        head += d
    i = head.find(b'\r\n\r\n')
    m = CLEN.search(head[:i])
    if not m:
        raise IOError('无 Content-Length')
    n = int(m.group(1))
    body = head[i + 4:]
    while len(body) < n:
        d = s.recv(min(65536, n - len(body)))
        if not d:
            raise IOError('body 读取中断')
        body += d
    return n, head[:i].decode('latin1')


def new_conn():
    s = socket.create_connection((HOST, PORT), 2.0)
    s.settimeout(3.0)
    return s


print('--- 连续 200 次请求（同一条连接）---')
s = new_conn()
t = []
fail = 0
sizes = set()
for i in range(200):
    try:
        t0 = time.perf_counter()
        s.sendall(REQ_KA)
        n, hdr = read_response(s)
        t.append((time.perf_counter() - t0) * 1000)
        sizes.add(n)
    except Exception as e:
        fail += 1
        print('  第 %d 次失败: %s' % (i, e))
        try:
            s.close()
        except Exception:
            pass
        s = new_conn()
t.sort()
k = len(t)
print('  n=%d 失败=%d  p50=%.1f p90=%.1f p99=%.1f max=%.1f  载荷种类=%s'
      % (k, fail, t[k // 2], t[int(k * .9)], t[int(k * .99)], t[-1],
         ('恒定 %dB' % list(sizes)[0]) if len(sizes) == 1 else sorted(sizes)))
s.close()

print()
print('--- 空闲间隔后是否仍可用 ---')
for gap in (0.5, 2, 5, 10, 20):
    try:
        s = new_conn()
        t0 = time.perf_counter()
        s.sendall(REQ_KA)
        n, _ = read_response(s)
        first = (time.perf_counter() - t0) * 1000
        time.sleep(gap)
        t0 = time.perf_counter()
        s.sendall(REQ_KA)
        n2, _ = read_response(s)
        second = (time.perf_counter() - t0) * 1000
        print('  空闲 %5.1fs 后：仍可用，首帧 %.1fms / 空闲后 %.1fms（载荷 %dB）' % (gap, first, second, n2))
        s.close()
    except Exception as e:
        print('  空闲 %5.1fs 后：连接已失效（%s）→ 需要重连' % (gap, e))
        try:
            s.close()
        except Exception:
            pass
