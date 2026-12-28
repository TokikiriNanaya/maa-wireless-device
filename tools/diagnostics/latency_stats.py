#!/usr/bin/env python3
"""Summarize screencap latency from MAA asst.log (works for both MaaFw and legacy controllers).

Examples:
  python latency_stats.py                                  # auto-detects log path
  python latency_stats.py E:/MAA/Arknights/debug/asst.log --from 11:37:00 --to 11:41:00
  python latency_stats.py --tail-mb 0 --by-minute           # scan whole file, per-minute rows
"""
import argparse
import os
import re
from collections import defaultdict

TS_RE = re.compile(r"^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2})\.(\d{3})\]")
LEAVE_DUR_RE = re.compile(r"leave,\s*(\d+)\s*ms")

# Ordered newest-first; pick whichever controller produced records in the scanned slice.
CONTROLLER_PROFILES = [
    ("MaaFwController (MaaFw slot)", "MaaFwController::screencap_impl | leave,"),
    ("MaaFwAdbController (legacy)", "MaaFwAdbController::screencap | leave,"),
    ("AdbController (official)", "AdbController::screencap | leave,"),
]

DEFAULT_LOG_CANDIDATES = [
    r"E:\MAA\Arknights\debug\asst.log",
    "asst.log",
]


def pct(sorted_vals, p):
    return sorted_vals[min(len(sorted_vals) - 1, int(len(sorted_vals) * p))]


def describe(label, arr):
    if not arr:
        print(f"{label:<26} (no data)")
        return
    v = sorted(arr)
    n = len(v)
    print(
        f"{label:<26} n={n:<6} mean={sum(v)/n:7.1f}  "
        f"p50={pct(v, 0.5):5d}  p90={pct(v, 0.9):5d}  "
        f"p99={pct(v, 0.99):5d}  max={v[-1]:6d}"
    )


def read_lines(path, tail_mb):
    with open(path, "rb") as f:
        if tail_mb > 0:
            f.seek(0, os.SEEK_END)
            size = f.tell()
            f.seek(max(0, size - int(tail_mb * 1024 * 1024)))
        data = f.read().decode("utf-8", errors="replace")
    lines = data.splitlines()
    if tail_mb > 0 and lines and not lines[0].startswith("["):
        lines = lines[1:]
    return lines


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log", nargs="?", help="Path to asst.log (auto-detected if omitted)")
    ap.add_argument("--from", dest="t_from", default="", help="Start time HH:MM:SS (inclusive)")
    ap.add_argument("--to", dest="t_to", default="", help="End time HH:MM:SS (inclusive)")
    ap.add_argument("--tail-mb", type=float, default=100, help="Only read last N MiB (0 = whole file)")
    ap.add_argument("--by-minute", action="store_true", help="Print per-minute screencap stats")
    args = ap.parse_args()

    path = args.log or next((p for p in DEFAULT_LOG_CANDIDATES if os.path.exists(p)), None)
    if not path or not os.path.exists(path):
        raise SystemExit("asst.log not found; pass its path explicitly, e.g. python latency_stats.py D:/.../asst.log")

    lines = read_lines(path, args.tail_mb)

    leave_key = None
    for label, key in CONTROLLER_PROFILES:
        if any(key in ln for ln in lines):
            leave_key = key
            ctrl_label = label
            break
    else:
        raise SystemExit(f"No known screencap leave lines found in last {args.tail_mb} MiB of {path}")

    print(f"Log: {path} | matched: {ctrl_label}")

    sc_all, sc_battle = [], []
    clicks, swipes, ocrs = [], [], []
    cap_done_ts = []
    in_battle = False
    per_min = defaultdict(list)

    for ln in lines:
        m = TS_RE.match(ln)
        if not m:
            continue
        hms = m.group(1)[11:]
        if (args.t_from and hms < args.t_from) or (args.t_to and hms > args.t_to):
            continue
        t = (int(hms[:2]) * 3600 + int(hms[3:5]) * 60 + int(hms[6:8])) * 1000 + int(m.group(2))

        if "BattleStartPreFlag" in ln and not in_battle:
            in_battle = True
        if leave_key in ln:
            d = LEAVE_DUR_RE.search(ln)
            if d:
                dur = int(d.group(1))
                sc_all.append(dur)
                if in_battle:
                    sc_battle.append(dur)
                per_min[hms[:5]].append(dur)
            cap_done_ts.append(t)

        if "::click | leave," in ln:
            d = LEAVE_DUR_RE.search(ln)
            if d:
                clicks.append(int(d.group(1)))
        elif "::swipe | leave," in ln:
            d = LEAVE_DUR_RE.search(ln)
            if d:
                swipes.append(int(d.group(1)))
        elif "OcrPack::recognize | leave," in ln:
            d = LEAVE_DUR_RE.search(ln)
            if d:
                ocrs.append(int(d.group(1)))

        if in_battle and ("match_templ" in ln and "EndOfAction" in ln or "任务失败" in ln):
            in_battle = False

    print(f"Window filter: {args.t_from or '(start)'} .. {args.t_to or '(end)'}\n--- Durations (ms) ---")
    describe("screencap (all)", sc_all)
    if sc_battle and len(sc_battle) != len(sc_all):
        describe("screencap (in battle)", sc_battle)
    describe("click", clicks)
    describe("swipe", swipes)
    describe("OCR recognize", ocrs)

    gaps = [b - a for a, b in zip(cap_done_ts, cap_done_ts[1:]) if 0 < b - a < 10000]
    if gaps:
        print("\n--- Frame cadence (between completed screencaps) ---")
        describe("frame gap (ms)", gaps)
        v = sorted(gaps)
        print(f"effective FPS: mean={1000.0/(sum(gaps)/len(gaps)):.2f}  median={1000.0/pct(v, 0.5):.2f}")

    if args.by_minute and per_min:
        print("\n--- Per-minute screencap (HH:MM: n p50 p90) ---")
        for minute in sorted(per_min):
            vals = sorted(per_min[minute])
            print(f"{minute}: n={len(vals):<5} p50={pct(vals, 0.5)} p90={pct(vals, 0.9)}")


if __name__ == "__main__":
    main()
