#!/usr/bin/env python3
"""One-command deploy / update / rollback for MAA >= v6.23.5 (MaaFw plugin mode).

Usage:
  python scripts/install_maafw.py --maa-dir E:\\MAA\\Arknights \
      [--plugin path/to/MaaLinuxControlUnit.dll] [--gui path/to/patched/MAA.dll] \
      [--dry-run] [--restore] [--no-restart]
"""
import argparse
import os
import re
import shutil
import subprocess
import time

PLUGIN_NAME = "MaaLinuxControlUnit.dll"
GUI_NAME = "MAA.dll"
GUI_OFFICIAL_BAK = "MAA.dll.official.bak"


def find_maa_pid():
    raw = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq MAA.exe", "/FO", "CSV", "/NH"],
        capture_output=True, check=False,
    ).stdout or b""
    out = raw.decode("ascii", errors="ignore")
    pids = []
    for line in out.splitlines():
        if line.startswith('"MAA.exe"'):
            parts = line.split(",")
            if len(parts) > 1 and parts[1].strip('"').isdigit():
                pids.append(int(parts[1].strip('"')))
    return pids


def stop_maa(dry_run):
    pids = find_maa_pid()
    if not pids:
        return
    print(f"{'[dry-run] Would stop' if dry_run else 'Stopping'} MAA (PIDs: {pids})...")
    if not dry_run:
        for pid in pids:
            try:
                import ctypes
                # WM_CLOSE for graceful shutdown so GUI saves config cleanly.
                hwnd = ctypes.windll.user32.FindWindowW(None, None)
                # Send WM_CLOSE to all top-level windows of this PID.
                target = []

                @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
                def _cb(h, _):
                    p = ctypes.c_ulong()
                    ctypes.windll.user32.GetWindowThreadProcessId(h, ctypes.byref(p))
                    if p.value == pid and ctypes.windll.user32.IsWindowVisible(h):
                        target.append(h)
                    return True

                ctypes.windll.user32.EnumWindows(_cb, 0)
                for h in target:
                    ctypes.windll.user32.PostMessageW(h, 0x0010, 0, 0)
            except Exception:
                pass
        deadline = time.time() + 8
        while time.time() < deadline and find_maa_pid():
            time.sleep(0.5)
        for pid in find_maa_pid():
            subprocess.run(["taskkill", "/PID", str(pid), "/F"], check=False)
        time.sleep(1)


def set_touch_mode(maa_dir, dry_run):
    cfg = os.path.join(maa_dir, "config", "gui.new.json")
    with open(cfg, "r", encoding="utf-8") as f:
        text = f.read()
    new_text, count = re.subn(r'"TouchMode"\s*:\s*"[^"]*"', '"TouchMode": "MaaFw"', text, count=1)
    if count != 1:
        raise RuntimeError(f'Could not locate "TouchMode" in {cfg}')
    if not dry_run:
        shutil.copyfile(cfg, cfg + ".maafw.bak")
        with open(cfg, "w", encoding="utf-8", newline="") as f:
            f.write(new_text)
    print(f'Set TouchMode="MaaFw" in {cfg}')


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--maa-dir", default=r"E:\MAA\Arknights")
    ap.add_argument("--plugin", default=os.path.join(repo_root, "out", PLUGIN_NAME))
    ap.add_argument("--gui", default=os.path.join(repo_root, "out", GUI_NAME))
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--restore", action="store_true", help="Restore official MAA.dll from backup and exit")
    ap.add_argument("--no-restart", action="store_true")
    args = ap.parse_args()

    maa_dir = os.path.abspath(args.maa_dir)
    gui_target = os.path.join(maa_dir, GUI_NAME)
    gui_bak = os.path.join(maa_dir, GUI_OFFICIAL_BAK)
    plugin_target = os.path.join(maa_dir, PLUGIN_NAME)

    if args.restore:
        if not os.path.exists(gui_bak):
            raise SystemExit(f"Backup not found: {gui_bak}")
        stop_maa(args.dry_run)
        if not args.dry_run:
            shutil.copyfile(gui_bak, gui_target)
            cfg = os.path.join(maa_dir, "config", "gui.new.json")
            text = open(cfg, encoding="utf-8").read()
            open(cfg, "w", encoding="utf-8", newline="").write(
                re.sub(r'"TouchMode"\s*:\s*"[^"]*"', '"TouchMode": "MiniTouch"', text, count=1)
            )
        print("Restored official MAA.dll and reset TouchMode to MiniTouch.")
        return

    if not os.path.exists(args.plugin):
        raise SystemExit(f"Plugin DLL not found: {args.plugin} (run scripts/build_local.ps1 first)")
    if not os.path.exists(args.gui):
        raise SystemExit(f"Patched MAA.dll not found: {args.gui} (download from Release or build via CI)")

    stop_maa(args.dry_run)

    # Create official backup ONLY if missing — never overwrite an existing good backup
    # with an already-patched MAA.dll.
    if not os.path.exists(gui_bak) and not args.dry_run:
        shutil.copyfile(gui_target, gui_bak)
        print(f"Backed up official GUI -> {gui_bak}")

    if not args.dry_run:
        shutil.copyfile(args.plugin, plugin_target)
        shutil.copyfile(args.gui, gui_target)
    verb = "Would deploy" if args.dry_run else "Deployed"
    print(f"{verb} {PLUGIN_NAME} and patched {GUI_NAME} to {maa_dir}")

    set_touch_mode(maa_dir, args.dry_run)

    if not args.no_restart and not args.dry_run:
        subprocess.Popen([os.path.join(maa_dir, "MAA.exe")], cwd=maa_dir)
        print("Started MAA. In Settings -> Connection verify touch mode is MaaFw, then Link Start.")
    print("Done.")


if __name__ == "__main__":
    main()
