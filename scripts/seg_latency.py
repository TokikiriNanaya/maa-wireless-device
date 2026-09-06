# -*- coding: utf-8 -*-
"""Segment MAA asst.log screencap latency around a DLL swap time.

Usage: python seg_latency.py [cutoff HH:MM:SS]  (default 02:03:00)
"""
import re
import sys
from datetime import datetime
from collections import defaultdict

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

print('parsed frames:', len(frames))
if len(frames) < 10:
    raise SystemExit(1)
frames.sort(key=lambda x: x[0])

cut_s = sys.argv[1] if len(sys.argv) > 1 else '02:03:00'
cut = datetime.strptime(cut_s, '%H:%M:%S').replace(year=2026, month=9, day=6)
if frames[0][0] > cut:
    cut = frames[0][0]


def st(name, v):
    if not v:
        print('%-26s (no frames)' % name)
        return
    v = sorted(v)
    n = len(v)
    print('%-26s n=%4d  avg=%5d  med=%5d  p10=%5d  p90=%5d  max=%5d' %
          (name, n, round(sum(v) / n), v[n // 2], v[int(n * 0.1)],
           v[int(n * 0.9)], v[-1]))


old = [v for t, v in frames if t < cut]
new = [v for t, v in frames if t >= cut]
print('cutoff at', cut.strftime('%H:%M:%S'), '(assumed DLL swap time)')
st('before swap', old)
st('after  swap', new)

print('\nafter-swap, per minute:')
mb = defaultdict(list)
for t, v in frames:
    if t >= cut:
        mb[t.strftime('%H:%M')].append(v)
for k in sorted(mb):
    v = sorted(mb[k])
    n = len(v)
    if n >= 5:
        print('  %s  n=%3d  avg=%4d  med=%4d  p90=%4d' %
              (k, n, round(sum(v) / n), v[n // 2], v[int(n * 0.9)]))

# cadence inside the new session
nf = [(t, v) for t, v in frames if t >= cut]
gaps = sorted((b[0] - a[0]).total_seconds() * 1000 for a, b in zip(nf, nf[1:]))
if gaps:
    print('\nafter-swap frame cadence (ms): avg=%d med=%d p10=%d p90=%d' %
          (round(sum(gaps) / len(gaps)), gaps[len(gaps) // 2],
           gaps[int(len(gaps) * 0.1)], gaps[int(len(gaps) * 0.9)]))

# per-session: gaps > 60 s start a new session
sessions = []
cur = [frames[0]]
for a, b in zip(frames, frames[1:]):
    if (b[0] - a[0]).total_seconds() > 60:
        sessions.append(cur)
        cur = []
    cur.append(b)
sessions.append(cur)
print('\nper-session (gap > 60s splits):')
for i, s in enumerate(sessions):
    if len(s) < 5:
        continue
    vals = [v for _, v in s]
    st('session %d %s~%s' % (i, s[0][0].strftime('%H:%M'), s[-1][0].strftime('%H:%M')), vals)
