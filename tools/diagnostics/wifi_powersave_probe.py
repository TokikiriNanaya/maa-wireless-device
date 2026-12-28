"""WiFi power_save 对 DroidCast 截图链路的影响：测量 -> 关休眠 -> 再测量。"""
import socket
import subprocess
import time

HOST, PORT = '127.0.0.1', 53516
ADB = r'E:\MAA\Arknights\adb\platform-tools\adb.exe'
Q = 'width=720&height=1280&format=jpeg&quality=85'


def sh(cmd):
    return subprocess.run([ADB, 'shell', cmd], capture_output=True, text=True, timeout=120).stdout.strip()


def one():
    t0 = time.perf_counter()
    s = socket.create_connection((HOST, PORT), 1.0)
    s.sendall(('GET /screenshot?%s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n' % Q).encode())
    buf = b''
    while True:
        d = s.recv(65536)
        if not d:
            break
        buf += d
    s.close()
    return (time.perf_counter() - t0) * 1000


def measure(n=40):
    one()
    v = sorted(one() for _ in range(n))
    k = len(v)
    return v[k // 2], v[int(k * .9)], v[-1], sum(v) / k


print('power_save 当前状态 :', sh('su -c "iw wlan0 get power_save"') or sh('iw wlan0 get power_save') or '(读不到)')
p50, p90, mx, mean = measure()
print('基线   p50=%6.1f  p90=%6.1f  max=%6.1f  mean=%6.1f' % (p50, p90, mx, mean))

r = sh('su -c "iw wlan0 set power_save off"')
print('执行 set power_save off ->', r or '(已执行，无输出)')
print('现在状态 :', sh('su -c "iw wlan0 get power_save"') or '(读不到)')
time.sleep(1.0)
p50b, p90b, mxb, meanb = measure()
print('关休眠后 p50=%6.1f  p90=%6.1f  max=%6.1f  mean=%6.1f' % (p50b, p90b, mxb, meanb))
print()
print('Δ p50 = %+.1f ms (%+.0f%%)   p90 = %+.1f ms   max = %+.1f ms'
      % (p50b - p50, (p50b - p50) / p50 * 100, p90b - p90, mxb - mx))
