"""MAA 响应延迟拆解：从 asst.log 统计各环节耗时分布。

用法: python latency_probe.py [asst.log] [HH:MM:SS 起] [HH:MM:SS 止]

统计三件事：
  1) 各函数自身耗时（screencap / click / swipe / 识别）
  2) 帧间隔（有效 FPS）
  3) 端到端决策链路：最近一帧截图完成 -> 发出动作（识别+决策+派发）
"""
import io
import re
import sys

LINE = re.compile(r'^\[(\d{4}-\d{2}-\d{2} (\d{2}:\d{2}:\d{2})\.(\d{3}))\]')
LEAVE = re.compile(r'leave, (\d+) ms')

# (键, enter 特征, leave 特征)
TRACK = [
    ('screencap', 'MaaFwAdbController::screencap | enter', 'MaaFwAdbController::screencap | leave'),
    ('click', 'MaaFwAdbController::click | enter', 'MaaFwAdbController::click | leave'),
    ('swipe', 'MaaFwAdbController::swipe | enter', 'MaaFwAdbController::swipe | leave'),
    ('deploy_oper', 'BattleHelper::deploy_oper | enter', 'BattleHelper::deploy_oper | leave'),
    ('update_deployment_', 'BattleHelper::update_deployment_ | enter', 'BattleHelper::update_deployment_ | leave'),
    ('update_deployment', 'BattleHelper::update_deployment | enter', 'BattleHelper::update_deployment | leave'),
    ('battle_process', 'BattleProcessTask::run | enter', 'BattleProcessTask::run | leave'),
    ('ocr', 'asst::OcrPack::recognize | enter', 'asst::OcrPack::recognize | leave'),
]


def to_ms(hms, ms):
    h, m, s = int(hms[:2]), int(hms[3:5]), int(hms[6:8])
    return ((h * 60 + m) * 60 + s) * 1000 + int(ms)


def dist(name, arr):
    if not arr:
        print('%-26s (无数据)' % name)
        return None
    v = sorted(arr)
    n = len(v)
    q = lambda p: v[min(n - 1, int(p * n))]
    print('%-26s n=%-6d mean=%7.1f  p50=%5d  p90=%5d  p99=%5d  max=%6d'
          % (name, n, sum(v) / n, q(.5), q(.9), q(.99), v[-1]))
    return v


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else 'asst.log'
    lo = sys.argv[2] if len(sys.argv) > 2 else ''
    hi = sys.argv[3] if len(sys.argv) > 3 else '~'

    dur = {k: [] for k, _, _ in TRACK}
    pending = {}
    cap_enter_ts = []
    cap_done = []            # (t, dur) 截图完成的时刻
    act_start = []           # click/swipe enter 的时刻
    lines = 0

    with io.open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            lines += 1
            m = LINE.match(line)
            if not m:
                continue
            hms, ms = m.group(2), m.group(3)
            if not (lo <= hms <= hi):
                continue
            t = to_ms(hms, ms)
            body = line[m.end():]
            for key, enter, leave in TRACK:
                if enter in body:
                    pending[key] = t
                elif leave in body:
                    st = pending.pop(key, None)
                    if st is not None and 0 <= t - st < 30000:
                        dur[key].append(t - st)
                        if key == 'screencap':
                            cap_done.append(t)
            if 'MaaFwAdbController::screencap | enter' in body:
                cap_enter_ts.append(t)
            elif 'MaaFwAdbController::click | enter' in body:
                act_start.append(('click', t))
            elif 'MaaFwAdbController::swipe | enter' in body:
                act_start.append(('swipe', t))

    print('文件 %s | 扫描 %d 行 | 窗口 %s .. %s' % (path, lines, lo or '(全量)', hi or '(全量)'))
    print()
    print('--- 各环节自身耗时 ---')
    for key, _, _ in TRACK:
        dist(key, dur[key])

    print()
    print('--- 帧率 ---')
    gaps = [b - a for a, b in zip(cap_enter_ts, cap_enter_ts[1:]) if 0 < b - a < 10000]
    if gaps:
        v = dist('帧间隔', gaps)
        print('   → 平均 %.1f FPS，中位 %.1f FPS'
              % (1000.0 / (sum(gaps) / len(gaps)), 1000.0 / v[len(v) // 2]))

    print()
    print('--- 端到端决策链路（最后一帧完成 -> 发出动作）---')
    if cap_done and act_start:
        cd = sorted(cap_done)
        lags = []
        for kind, t in act_start:
            prev = None
            for c in cd:
                if c <= t:
                    prev = c
                else:
                    break
            if prev is not None and 0 <= t - prev < 5000:
                lags.append(t - prev)
        dist('识别+决策+派发', lags)
        if lags:
            print('   （其中不含截图本身耗时；截图 p50=%d ms，故端到端约 p50=%d ms）'
                  % (sorted(dur['screencap'])[len(dur['screencap']) // 2],
                     sorted(dur['screencap'])[len(dur['screencap']) // 2]
                     + sorted(lags)[len(lags) // 2]))
    else:
        print('   (无配对数据)')


if __name__ == '__main__':
    main()
