#!/usr/bin/env python3
"""One-command deploy / update / rollback for MAA >= v6.23.5 (MaaFw plugin mode).

Works both from the repository and from an unzipped Release bundle (where
install_maafw.py sits right next to MaaLinuxControlUnit.dll and MAA.dll).

Examples:
  python install_maafw.py --maa-dir E:\\MAA\\Arknights
  python install_maafw.py --maa-dir E:\\MAA\\Arknights --plugin out/MaaLinuxControlUnit.dll
  python install_maafw.py --maa-dir E:\\MAA\\Arknights --restore
"""
import argparse
import ctypes
import os
import re
import shutil
import subprocess
import time

PLUGIN_NAME = "MaaLinuxControlUnit.dll"
GUI_NAME = "MAA.dll"
GUI_OFFICIAL_BAK = "MAA.dll.official.bak"
TOUCH_RE = re.compile(r'"TouchMode"\s*:\s*"([^"]*)"')
# TouchMode values an official unpatched GUI knows; "MaaFw" only exists in patched GUI.
OFFICIAL_TOUCH_MODES = {"MiniTouch", "MaaTouch", "Adb", "MumuExtras", "ModAvdExtras", "WsaExtras"}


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
    if dry_run:
        return
    user32 = ctypes.windll.user32
    for pid in pids:
        targets = []

        @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
        def _cb(h, _):
            p = ctypes.c_ulong()
            user32.GetWindowThreadProcessId(h, ctypes.byref(p))
            if p.value == pid and user32.IsWindowVisible(h):
                targets.append(h)
            return True

        user32.EnumWindows(_cb, 0)
        for h in targets:
            user32.PostMessageW(h, 0x0010, 0, 0)  # WM_CLOSE so GUI saves settings
    deadline = time.time() + 8
    while time.time() < deadline and find_maa_pid():
        time.sleep(0.5)
    for pid in find_maa_pid():
        subprocess.run(["taskkill", "/PID", str(pid), "/F"], check=False)
    time.sleep(1)


def find_gui_config(maa_dir):
    for name in ("gui.new.json", "gui.json"):
        cfg = os.path.join(maa_dir, "config", name)
        if os.path.exists(cfg):
            with open(cfg, "r", encoding="utf-8") as f:
                if TOUCH_RE.search(f.read()):
                    return cfg
    raise RuntimeError(f"Could not find a GUI config with 'TouchMode' under {os.path.join(maa_dir, 'config')}")


def write_touch_mode(cfg, mode, dry_run, backup_once=False):
    with open(cfg, "r", encoding="utf-8") as f:
        text = f.read()
    new_text, count = TOUCH_RE.subn(f'"TouchMode": "{mode}"', text, count=1)
    if count != 1:
        raise RuntimeError(f'Could not locate "TouchMode" in {cfg}')
    if not dry_run:
        bak = cfg + ".maafw.bak"
        if backup_once and not os.path.exists(bak):
            # Preserve the ORIGINAL pre-patch config once; repeated installs never
            # overwrite it with an already-MaaFw config.
            shutil.copyfile(cfg, bak)
        with open(cfg, "w", encoding="utf-8", newline="") as f:
            f.write(new_text)
    print(f'Set TouchMode="{mode}" in {cfg}')


def find_default_file(explicit, filename, extra_dirs):
    if explicit:
        return explicit, True
    script_dir = os.path.dirname(os.path.abspath(__file__))
    for d in extra_dirs + [script_dir]:
        cand = os.path.join(d, filename)
        if os.path.exists(cand):
            return cand, False
    return None, False


def validate_binaries(plugin_path, gui_path):
    with open(plugin_path, "rb") as f:
        pb = f.read()
    if b"MaaLinuxControlUnitCreate" not in pb:
        raise SystemExit(f"{plugin_path} does not export MaaLinuxControlUnitCreate (wrong DLL?)")
    if gui_path:
        with open(gui_path, "rb") as f:
            gb = f.read()
        if b"Connection.TouchMode.MaaFw" not in gb:
            raise SystemExit(
                f"{gui_path} does NOT contain the MaaFw GUI patch (is it an official unpatched MAA.dll?). "
                "Refusing to overwrite. Pass the patched MAA.dll from Release, or use --restore for official GUI."
            )


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    out_dir = os.path.normpath(os.path.join(here, "..", "out")) if os.path.basename(here) == "scripts" else here

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--maa-dir", default=r"E:\MAA\Arknights")
    ap.add_argument("--plugin", default=None, help=f"Path to {PLUGIN_NAME} (auto-found next to script or in out/)")
    ap.add_argument("--gui", default=None, help=f"Path to patched {GUI_NAME} (auto-found; skipped if none found)")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--restore", action="store_true", help="Restore official MAA.dll and the pre-patch TouchMode")
    ap.add_argument("--no-restart", action="store_true")
    args = ap.parse_args()

    maa_dir = os.path.abspath(args.maa_dir)
    gui_target = os.path.join(maa_dir, GUI_NAME)
    gui_bak = os.path.join(maa_dir, GUI_OFFICIAL_BAK)

    if not os.path.exists(os.path.join(maa_dir, "MAA.exe")):
        raise SystemExit(f"Not an MAA install directory (MAA.exe missing): {maa_dir}")

    if args.restore:
        if not os.path.exists(gui_bak):
            raise SystemExit(f"Official GUI backup not found: {gui_bak}")
        cfg = find_gui_config(maa_dir)
        cfg_bak = cfg + ".maafw.bak"
        prev_mode = None
        if os.path.exists(cfg_bak):
            m = TOUCH_RE.search(open(cfg_bak, encoding="utf-8").read())
            if m:
                prev_mode = m.group(1)

        stop_maa(args.dry_run)
        if not args.dry_run:
            shutil.copyfile(gui_bak, gui_target)
        print(f"{'Would restore' if args.dry_run else 'Restored'} official MAA.dll from {gui_bak}")
        if prev_mode and prev_mode not in OFFICIAL_TOUCH_MODES:
            print(f"Pre-patch backup TouchMode '{prev_mode}' is not an official GUI value (backup polluted); "
                  "falling back to MiniTouch.")
            prev_mode = "MiniTouch"
        if prev_mode:
            write_touch_mode(cfg, prev_mode, args.dry_run)
            if prev_mode == "MiniTouch":
                print("Note: pre-patch TouchMode was MiniTouch. On SELinux Enforcing real phones official MiniTouch "
                      "lacks /dev/input access; pick a working touch mode in GUI after starting.")
        else:
            print("Pre-patch config backup not found; TouchMode left unchanged (change it in GUI settings).")
        if not args.no_restart and not args.dry_run:
            subprocess.Popen([os.path.join(maa_dir, "MAA.exe")], cwd=maa_dir)
        return

    plugin_src, _ = find_default_file(args.plugin, PLUGIN_NAME, [out_dir])
    gui_src, _ = find_default_file(args.gui, GUI_NAME, [out_dir])
    if not plugin_src:
        raise SystemExit(f"{PLUGIN_NAME} not found next to script or in {out_dir}; pass --plugin or run build_local.ps1")
    if args.gui and not gui_src:
        raise SystemExit(f"Patched MAA.dll not found: {args.gui}")

    validate_binaries(plugin_src, gui_src)

    stop_maa(args.dry_run)
    plugin_target = os.path.join(maa_dir, PLUGIN_NAME)
    if not args.dry_run:
        shutil.copyfile(plugin_src, plugin_target)
    print(f"{'Would deploy' if args.dry_run else 'Deployed'} {PLUGIN_NAME} -> {plugin_target}")

    if gui_src:
        # Back up official GUI only once — never overwrite with an already-patched file.
        if not os.path.exists(gui_bak):
            if not args.dry_run:
                shutil.copyfile(gui_target, gui_bak)
            print(f"{'Would back up' if args.dry_run else 'Backed up'} official GUI -> {gui_bak}")
        if not args.dry_run:
            shutil.copyfile(gui_src, gui_target)
        print(f"{'Would deploy' if args.dry_run else 'Deployed'} patched {GUI_NAME} -> {gui_target}")
    else:
        print("Patched MAA.dll not supplied/found: keeping current GUI file untouched (plugin-only update).")

    cfg = find_gui_config(maa_dir)
    write_touch_mode(cfg, "MaaFw", args.dry_run, backup_once=True)

    if not args.no_restart and not args.dry_run:
        subprocess.Popen([os.path.join(maa_dir, "MAA.exe")], cwd=maa_dir)
        print("Started MAA. Touch mode is MaaFw; click Link Start if auto-connect is off.")
    print("Done.")


if __name__ == "__main__":
    main()
