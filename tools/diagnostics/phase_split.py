"""phase_split.py — split screencap durations into pre-battle / in-battle
segments so two runs with different stage content can be compared fairly.

usage: python phase_split.py <asst.log> <HH:MM:SS起> <HH:MM:SS止>
"""
import io
import re
import sys

LINE = re.compile(r'^\[(\d{4}-\d{2}-\d{2} (\d{2}:\d{2}:\d{2})\.(\d{3}))\]')
ENTER = 'MaaFwAdbController::screencap | enter'
LEAVE = 'MaaFwAdbController::screencap | leave'
LEAVE_DUR = re.compile(r'leave, (\d+) ms')
# battle-phase markers
B_START = 'BattleStartPreFlag'          # entering battle
B_END = ['FightMissionFailed', 'MissionFailedThen', 'BattleEnd']


def to_ms(hms, ms):
    h, m, s = int(hms[:2]), int(hms[3:5]), int(hms[6:8])
    return ((h * 60 + m) * 60 + s) * 1000 + int(ms)


def pct(v, p):
    v = sorted(v)
    return v[min(len(v) - 1, int(p * len(v)))]


def main():
    path, lo, hi = sys.argv[1], sys.argv[2], sys.argv[3]
    battle_start = None
    battle_end = None
    caps = []          # (enter_t, leave_t)
    pending = None
    with io.open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = LINE.match(line)
            if not m:
                continue
            hms, ms = m.group(2), m.group(3)
            if not (lo <= hms <= hi):
                continue
            t = to_ms(hms, ms)
            body = line[m.end():]
            if B_START in body and battle_start is None:
                battle_start = t
            if battle_end is None and any(k in body for k in B_END):
                battle_end = t
            if ENTER in body:
                pending = t
            elif LEAVE in body:
                d = LEAVE_DUR.search(body)
                if pending is not None and d and 0 <= t - pending < 30000:
                    caps.append((pending, t - pending))
                pending = None

    if battle_start is None:
        print('no battle-start marker found in window')
        return
    print('battle window: %s .. %s (markers)' % (battle_start, battle_end))
    pre = [d for s, d in caps if s < battle_start]
    inn = [d for s, d in caps if s >= battle_start and (battle_end is None or s <= battle_end)]
    post = [d for s, d in caps if battle_end is not None and s > battle_end]
    for name, arr in (('pre-battle', pre), ('in-battle', inn), ('post-battle', post)):
        if arr:
            print('%-12s n=%-5d mean=%6.1f p50=%4d p90=%4d p99=%4d max=%5d'
                  % (name, len(arr), sum(arr) / len(arr), pct(arr, .5),
                     pct(arr, .9), pct(arr, .99), max(arr)))
        else:
            print('%-12s (no frames)' % name)


if __name__ == '__main__':
    main()
