"""Install MaaWirelessDevice.dll into the MAA root folder (next to MAA.exe).

Usage:
    python scripts/install_plugin.py --maa-dir <MAA install dir>
    python scripts/install_plugin.py --maa-dir <MAA install dir> --dry-run --no-restart

For MAA built from the feat/wireless-device-unit branch: GUI scans root *.dll
for matching exports and Core loads <stem>.dll from the application root.
Uses Python standard library only.
"""
import argparse
import ctypes
import json
import os
import shutil
import subprocess
import sys
import time
from ctypes import wintypes

DLL_NAME = "MaaWirelessDevice.dll"
UNIT_STEM = "MaaWirelessDevice"
WM_CLOSE = 0x0010


def find_maa_pids():
    out = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq MAA.exe", "/FO", "CSV", "/NH"],
        capture_output=True, check=False,
    ).stdout.decode("gbk", errors="replace")
    pids = []
    for line in out.splitlines():
        parts = line.split(",")
        if len(parts) > 1 and parts[0].strip('"').lower() == "maa.exe":
            try:
                pids.append(int(parts[1].strip('"')))
            except ValueError:
                pass
    return pids


def request_close(pids):
    if not pids:
        return
    u = ctypes.windll.user32
    target = set(pids)

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)
    def cb(hwnd, _):
        pid = wintypes.DWORD()
        u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in target and u.IsWindowVisible(hwnd):
            u.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        return True

    u.EnumWindows(cb, 0)


def stop_maa(dry_run):
    pids = find_maa_pids()
    if not pids:
        return
    print(f"Stopping MAA (PIDs: {pids})")
    if dry_run:
        return
    request_close(pids)
    deadline = time.time() + 8
    while time.time() < deadline:
        if not find_maa_pids():
            return
        time.sleep(0.5)
    for pid in find_maa_pids():
        subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True, check=False)
    time.sleep(0.5)


def find_connect_settings(obj):
    if isinstance(obj, dict):
        if "TouchMode" in obj and ("ConnectAddress" in obj or "Address" in obj):
            return obj
        for v in obj.values():
            r = find_connect_settings(v)
            if r is not None:
                return r
    elif isinstance(obj, list):
        for v in obj:
            r = find_connect_settings(v)
            if r is not None:
                return r
    return None


def find_default_dll():
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (
        os.path.join(here, "..", "out", DLL_NAME),
        os.path.join(os.path.dirname(here), DLL_NAME),
        os.path.join(here, DLL_NAME),
    ):
        if os.path.isfile(cand):
            return os.path.normpath(cand)
    raise SystemExit("MaaWirelessDevice.dll not found; run scripts/build_local.ps1 first or pass --dll")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--maa-dir", required=True, help="MAA install directory (containing MAA.exe)")
    ap.add_argument("--dll", default=None, help="Path to MaaWirelessDevice.dll (auto-detected if omitted)")
    ap.add_argument("--dry-run", action="store_true", help="Print plan without stopping or modifying anything")
    ap.add_argument("--no-restart", action="store_true", help="Do not start MAA after installing")
    args = ap.parse_args()

    maa_dir = os.path.abspath(args.maa_dir)
    maa_exe = os.path.join(maa_dir, "MAA.exe")
    if not os.path.isfile(maa_exe):
        raise SystemExit(f"Not an MAA install directory (MAA.exe missing): {maa_dir}")

    dll = os.path.abspath(args.dll) if args.dll else find_default_dll()
    data = open(dll, "rb").read()
    if UNIT_STEM.encode() + b"Create" not in data:
        raise SystemExit(f"{dll} lacks {UNIT_STEM}Create export; rebuild with scripts/build_local.ps1")

    cfg_path = next(
        (os.path.join(maa_dir, "config", n) for n in ("gui.new.json", "gui.json")
         if os.path.isfile(os.path.join(maa_dir, "config", n))),
        None,
    )
    target_dll = os.path.join(maa_dir, DLL_NAME)
    print(f"Plugin : {dll} ({len(data)} bytes) -> {target_dll}")
    print(f"Config : {cfg_path} -> TouchMode=MaaFw, CustomControlUnit={UNIT_STEM}")
    print(f"Restart: {not args.no_restart and not args.dry_run}")
    if args.dry_run:
        return

    stop_maa(False)
    shutil.copyfile(dll, target_dll)
    # Clean up earlier subfolder placement if present.
    old_sub = os.path.join(maa_dir, "control_units", DLL_NAME)
    if os.path.isfile(old_sub):
        os.remove(old_sub)
        cu = os.path.dirname(old_sub)
        if not os.listdir(cu):
            os.rmdir(cu)

    if cfg_path:
        with open(cfg_path, encoding="utf-8") as fh:
            cfg = json.load(fh)
        conn = find_connect_settings(cfg)
        if conn is None:
            raise SystemExit(f"Cannot locate ConnectSettings in {cfg_path}; plugin copied, please set mode in GUI")
        conn["TouchMode"] = "MaaFw"
        conn["CustomControlUnit"] = UNIT_STEM
        with open(cfg_path, "w", encoding="utf-8", newline="") as fh:
            json.dump(cfg, fh, ensure_ascii=False, indent=2)

    if not args.no_restart:
        subprocess.Popen([maa_exe], cwd=maa_dir)
    print("Done.")


if __name__ == "__main__":
    sys.exit(main())
