# -*- coding: utf-8 -*-
"""Parse MAA asst.log screencap timing records and print latency stats."""
import re
from datetime import datetime

LOG = r'E:\MAA\Arknights\debug\asst.log'

with open(LOG, 'rb') as f:
    f.seek(0, 2)
    size = f.tell()
    f.seek(max(0, size - 10_000_000))
    lines = f.read().decode('utf-8', errors='replace').splitlines()

ts_re = re.compile(r'^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\]')
val_re = re.compile(r'leave,\s*(\d+)\s*ms')

frames = []
for ln in lines:
    if 'MaaFwAdbController::screencap | leave,' not in ln:
        continue
    m = ts_re.match(ln)
    d = val_re.search(ln)
    if not (m and d):
        continue
    t = datetime.strptime(m.group(1), '%Y-%m-%d %H:%M:%S.%f')
    frames.append((t, int(d.group(1))))

print('parsed screencap frames:', len(frames))
if len(frames) < 10:
    raise SystemExit(1)

frames.sort(key=lambda x: x[0])
lat = sorted(x[1] for x in frames)
n = len(lat)


def pct(p):
    k = (n - 1) * p
    lo, hi = int(k), min(int(k) + 1, n - 1)
    return lat[lo] + (lat[hi] - lat[lo]) * (k - lo)


print('window:', frames[0][0].strftime('%H:%M:%S'), '->',
      frames[-1][0].strftime('%H:%M:%S'), '| frames:', n)
print('--- per-screencap latency (ms) ---')
print('avg   :', round(sum(lat) / n, 1))
print('median:', lat[n // 2])
print('p10   :', lat[int(n * 0.1)])
print('p90   :', round(pct(0.90), 1))
print('p95   :', round(pct(0.95), 1))
print('max   :', lat[-1])

st = [x[0] for x in frames]
gaps = sorted((b - a).total_seconds() * 1000 for a, b in zip(st, st[1:]))
print('--- cadence between frames (ms) ---')
print('avg   :', round(sum(gaps) / len(gaps), 1))
print('median:', round(gaps[len(gaps) // 2], 1))
print('p95   :', round(gaps[int(len(gaps) * 0.95)], 1))

cutoff = frames[-1][0].timestamp() - 120
recent = sorted(x[1] for x in frames if x[0].timestamp() >= cutoff)
if recent:
    print(f'--- last 120s: {len(recent)} frames ---')
    print('avg   :', round(sum(recent) / len(recent), 1),
          '| median:', recent[len(recent) // 2],
          '| p90:', recent[int(len(recent) * 0.9)], '| max:', recent[-1])
