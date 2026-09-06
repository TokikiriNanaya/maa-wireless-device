#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
maa_watchdog.py — MAA(MaaAssistantArknights)外部看门狗
=====================================================

零改动官方文件的外部守护进程: 通过「尾随 MAA 日志 + ADB 心跳」判断挂机是否
失败/卡死, 并按升级阶梯自动恢复:

    L1  游戏进程消失 / ADB 掉线   ->  adb 重新拉起游戏(或先 adb connect 重连)
    L2  日志停滞(疑似僵死)        ->  强杀并重启游戏进程
    L3  重启游戏仍无进展          ->  优雅退出并重启 MAA.exe(依赖 GUI 的
                                     "RunDirectly 启动后自动运行"续跑任务)

全程只读 MAA 日志、只用 ADB 命令和进程管理, 不修改任何官方文件。

用法:
    python maa_watchdog.py                前台运行守护循环(Ctrl+C 退出)
    python maa_watchdog.py --dry-run      单轮状态检测, 只报告不动作
    python maa_watchdog.py --once         单轮检测并允许动作(调试升级链用)
    python maa_watchdog.py --print-config 打印生效配置(含自动发现结果)
    python maa_watchdog.py --register-autostart    注册到 HKCU Run 随登录自启
    python maa_watchdog.py --unregister-autostart  取消自启注册

配置文件: 脚本同目录 config.json (不存在时首次运行自动生成, 可再手动微调)。
仅依赖 Python 标准库。
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from datetime import datetime

try:
    import winsound  # Windows only
except ImportError:  # pragma: no cover
    winsound = None

CONFIG_NAME = "config.json"
DEFAULT_LOG_NAME = "watchdog.log"

# MAA 官方客户端包名/启动 Activity
CLIENT_PACKAGES = {
    "Official": "com.hypergryph.arknights",
    "Bilibili": "com.hypergryph.arknights.bilibili",
}
GAME_ACTIVITY = "com.u8.sdk.U8UnityContext"

CREATE_NO_WINDOW = 0x08000000  # 隐藏子进程控制台窗口

DEFAULTS = {
    # ---- 路径与连接(留空则自动从 MAA GUI 配置发现) ----
    "maa_dir": "",                    # 如 E:\\MAA\\Arknights, 留空则从本机常见位置探测
    "gui_config": "",                 # 自动 = <maa_dir>/config/gui.new.json
    "maa_exe": "MAA.exe",
    "adb_address": "",                # 自动 = GUI ConnectSettings.Address
    "adb_path": "",                   # 自动 = GUI ConnectSettings.AdbPath
    "game_package": "",               # 自动按 ClientType 推导
    "game_activity": GAME_ACTIVITY,
    # ---- 检测阈值(秒) ----
    "check_interval_s": 30,           # 轮询周期
    "armed_log_fresh_s": 300,         # 日志距今超过该值 => 认为任务空闲, 进入被动(不动作)
    "log_stall_s": 600,               # 任务进行中日志停滞超过该值 => 判定卡死
    "game_down_s": 120,               # 游戏进程消失持续该值 => L1 拉起游戏
    "device_down_s": 180,             # adb 掉线持续该值 => 尝试 adb connect 重连
    "log_grace_after_game_restart_s": 120,  # 重启游戏后等待日志恢复的时间
    "post_maa_restart_wait_s": 60,    # 重启 MAA 后等待其自动开任务的时间
    "min_runtime_s": 60,              # 看门狗启动/动作后 N 秒内不动作(防误伤)
    # ---- 动作上限(防抖) ----
    "restart_game_max_streak": 2,     # 连续重启游戏上限, 超过 => 升级 L3
    "maa_restart_max_per_hour": 2,    # 每小时重启 MAA 上限
    "marker_cooldown_s": 600,         # 同一致命特征词的触发冷却
    # ---- 开关 ----
    "enable_game_restart": True,
    "enable_maa_restart": True,       # 需 MAA「RunDirectly/启动后自动运行」配合
    "check_run_directly": True,       # L3 前校验 GUI RunDirectly, 关闭则警告不重启
    "notify_sound": True,             # 动作时系统提示音
    "log_file": DEFAULT_LOG_NAME,
    # ---- 致命特征词(日志新行中出现 => 立即触发一次游戏重启) ----
    "fatal_markers": [
        "map_recovery_exhausted",
        "RecoverMapFailed",
        "ReconnectFailed",
        "游戏崩溃",
        "RecoveryExhausted",
    ],
}

COMMON_MAA_DIRS = [r"E:\MAA\Arknights", r"D:\MAA\Arknights", r"C:\MAA\Arknights"]


def now_str() -> str:
    return datetime.now().strftime("%Y-%m-%d %H:%M:%S")


class Logger:
    def __init__(self, path: str):
        self.path = path

    def log(self, level: str, msg: str) -> None:
        line = f"[{now_str()}][{level}] {msg}"
        print(line, flush=True)
        try:
            with open(self.path, "a", encoding="utf-8") as f:
                f.write(line + "\n")
        except OSError as e:
            print(f"[{now_str()}][WARN] 写日志失败: {e}", flush=True)


def run_cmd(cmd: list[str], timeout: int = 25, cwd: str | None = None) -> tuple[int, str]:
    """执行命令, 隐藏控制台窗口, 返回 (returncode, stdout+stderr)。"""
    try:
        p = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=timeout,
            cwd=cwd,
            creationflags=CREATE_NO_WINDOW,
            errors="replace",
        )
        return p.returncode, (p.stdout or "") + (p.stderr or "")
    except FileNotFoundError:
        return -1, f"命令不存在: {cmd[0]}"
    except subprocess.TimeoutExpired:
        return -2, "命令超时"


def find_maa_dir(cfg_dir: str) -> str:
    if cfg_dir and os.path.isdir(cfg_dir):
        return cfg_dir
    for d in COMMON_MAA_DIRS:
        if os.path.isdir(d):
            return d
    return cfg_dir or ""


def discover(cfg: dict) -> dict:
    """根据 MAA GUI 配置自动补全路径/连接/客户端等字段。"""
    out = dict(cfg)
    maa_dir = find_maa_dir(out.get("maa_dir", ""))
    out["maa_dir"] = maa_dir

    gui_path = out.get("gui_config") or ""
    if not gui_path and maa_dir:
        cand = os.path.join(maa_dir, "config", "gui.new.json")
        gui_path = cand if os.path.isfile(cand) else os.path.join(maa_dir, "config", "gui.json")
    out["gui_config"] = gui_path if os.path.isfile(gui_path) else ""

    gui = {}
    if out["gui_config"]:
        try:
            with open(out["gui_config"], "r", encoding="utf-8-sig") as f:
                raw = json.load(f)
            # MAA v6 配置: root.Configurations.<profile>.Gui
            profiles = (raw or {}).get("Configurations") or {}
            if isinstance(profiles, dict):
                cur = raw.get("Current") or ""
                prof = profiles.get(cur) if cur in profiles else next(iter(profiles.values()), {})
            else:
                prof = {}
            gui = (prof or {}).get("Gui", {}) if isinstance(prof, dict) else {}
        except (OSError, ValueError) as e:
            print(f"[{now_str()}][WARN] 读取 GUI 配置失败({out['gui_config']}): {e}", flush=True)

    cs = gui.get("ConnectSettings", {}) or {}
    rs = gui.get("RuntimeSettings", {}) or {}
    ss = gui.get("StartUpSettings", {}) or {}

    if not out.get("adb_address") and cs.get("Address"):
        out["adb_address"] = cs["Address"]
    if not out.get("adb_path"):
        p = cs.get("AdbPath") or ""
        out["adb_path"] = p if (p and os.path.isfile(p)) else ""
    if not out.get("game_package"):
        ct = rs.get("ClientType", "Official")
        if ct in CLIENT_PACKAGES:
            out["game_package"] = CLIENT_PACKAGES[ct]
            out["_client_type"] = ct
        else:
            out["game_package"] = CLIENT_PACKAGES["Official"]
            out["_client_type"] = f"{ct}(未知, 按官服处理)"
    out["_run_directly"] = bool(ss.get("RunDirectly", False))
    out["_start_emulator"] = bool(ss.get("StartEmulator", False) or ss.get("OpenEmulatorAfterLaunch", False))

    # adb 兜底路径: MAA 自带
    if not out.get("adb_path") and maa_dir:
        bundled = os.path.join(maa_dir, "adb", "platform-tools", "adb.exe")
        if os.path.isfile(bundled):
            out["adb_path"] = bundled
    if not out.get("adb_path"):
        found = __import__("shutil").which("adb")
        out["adb_path"] = found or ""
    return out


def ensure_config(path: str) -> dict:
    """config.json 不存在则自动生成(自动发现), 返回合并后的配置。"""
    cfg = dict(DEFAULTS)
    if os.path.isfile(path):
        try:
            with open(path, "r", encoding="utf-8") as f:
                user = json.load(f)
            cfg.update({k: v for k, v in user.items() if k in DEFAULTS})
        except (OSError, ValueError) as e:
            print(f"[{now_str()}][WARN] 配置解析失败({path}): {e}, 使用默认值", flush=True)
    else:
        discovered = discover(cfg)
        to_save = {k: v for k, v in discovered.items() if k in DEFAULTS}
        with open(path, "w", encoding="utf-8") as f:
            json.dump(to_save, f, ensure_ascii=False, indent=2)
        print(f"[{now_str()}][INFO] 已生成默认配置: {path}", flush=True)
        print(f"[{now_str()}][INFO] 可编辑该文件微调阈值后再运行。", flush=True)
    return discover(cfg)


def validate(cfg: dict, log: Logger) -> list[str]:
    warns = []
    if not cfg["maa_dir"] or not os.path.isdir(cfg["maa_dir"]):
        warns.append(f"maa_dir 不存在: {cfg['maa_dir']!r} (请检查 config.json)")
    if not cfg["gui_config"]:
        warns.append("未找到 GUI 配置(gui.new.json/gui.json), 无法自动发现连接参数")
    if not cfg["adb_path"] or not os.path.isfile(cfg["adb_path"]):
        warns.append(f"adb 不可用: {cfg['adb_path']!r} (游戏心跳检测将禁用)")
    if not cfg["adb_address"]:
        warns.append("adb_address 为空, 游戏心跳检测将禁用")
    if not cfg["game_package"]:
        warns.append("game_package 为空, 无法检测/重启游戏")
    if cfg["enable_maa_restart"] and cfg["check_run_directly"] and cfg["_run_directly"] is False:
        warns.append("GUI RunDirectly 未开启, 重启 MAA.exe 后不会自动续跑任务 (建议在 设置→启动设置 勾选)")
    for w in warns:
        log.log("WARN", w)
    return warns


class TailWatcher:
    """只做增量读, 不做 seek 到文件尾以外的动作, 兼容日志轮转(asst.bak.log)。"""

    def __init__(self, path: str):
        self.path = path
        self.size = 0
        self.reset()

    def reset(self):
        self.size = os.path.getsize(self.path) if os.path.isfile(self.path) else 0

    def read_new(self) -> list[str]:
        if not os.path.isfile(self.path):
            self.size = 0
            return []
        size = os.path.getsize(self.path)
        if size < self.size:  # 轮转/被清空
            self.size = 0
            lines = []
        else:
            try:
                with open(self.path, "r", encoding="utf-8", errors="replace") as f:
                    f.seek(self.size)
                    data = f.read()
                lines = data.splitlines()
            except OSError:
                return []
        self.size = size
        return lines


class Watchdog:
    def __init__(self, cfg: dict, log: Logger):
        self.cfg = cfg
        self.log = log
        self.asst = TailWatcher(self._asst_log_path())
        self.gui_tail = TailWatcher(self._gui_log_path())
        self._last_marker_hit: dict[str, float] = {}
        self._game_restart_streak = 0
        self._maa_restart_times: list[float] = []
        self._last_action_at = time.time()
        self._last_game_restart_at = 0.0
        self._first_down_at: float | None = None
        self._first_offline_at: float | None = None
        self._started_at = time.time()
        self._maa_was_up = False

    # ---- 路径 ----
    def _asst_log_path(self) -> str:
        return os.path.join(self.cfg["maa_dir"], "debug", "asst.log") if self.cfg["maa_dir"] else ""

    def _gui_log_path(self) -> str:
        return os.path.join(self.cfg["maa_dir"], "debug", "gui.log") if self.cfg["maa_dir"] else ""

    def _latest_log_mtime(self) -> float:
        mtimes = []
        for p in (self._asst_log_path(), self._gui_log_path()):
            if p and os.path.isfile(p):
                mtimes.append(os.path.getmtime(p))
        return max(mtimes) if mtimes else 0.0

    # ---- 基础探测 ----
    def maa_running(self) -> bool:
        code, out = run_cmd(["tasklist", "/FI", f"IMAGENAME eq {self.cfg['maa_exe']}", "/NH"], timeout=15)
        return code == 0 and self.cfg["maa_exe"].lower() in out.lower()

    def _adb(self, args: list[str], timeout: int = 25) -> tuple[int, str]:
        if not self.cfg["adb_path"]:
            return -1, "no adb"
        return run_cmd([self.cfg["adb_path"]] + args, timeout=timeout)

    def device_online(self) -> bool:
        addr = self.cfg["adb_address"]
        code, _ = self._adb(["-s", addr, "get-state"], timeout=10)
        if code == 0:
            return True
        # 尝试重连一次(幂等)
        self._adb(["connect", addr], timeout=15)
        code, _ = self._adb(["-s", addr, "get-state"], timeout=10)
        return code == 0

    def game_pid(self) -> str:
        code, out = self._adb(["-s", self.cfg["adb_address"], "shell", "pidof", self.cfg["game_package"]], timeout=15)
        return out.strip().splitlines()[0].strip() if code == 0 and out.strip() else ""

    # ---- 动作 ----
    def notify(self, level: str, msg: str, beep: bool = True) -> None:
        self.log.log(level, msg)
        if beep and self.cfg.get("notify_sound") and winsound:
            try:
                winsound.MessageBeep(winsound.MB_ICONEXCLAMATION)
            except Exception:
                pass

    def restart_game(self) -> bool:
        pkg = self.cfg["game_package"]
        act = self.cfg["game_activity"]
        if not pkg or not self.cfg["adb_address"]:
            return False
        self.notify("INFO", f"L1/L2: 重启游戏进程 {pkg}")
        self._adb(["-s", self.cfg["adb_address"], "shell", "am", "force-stop", pkg], timeout=20)
        time.sleep(2)
        code, out = self._adb(
            ["-s", self.cfg["adb_address"], "shell", "am", "start", "-n", f"{pkg}/{act}"], timeout=20
        )
        if code != 0:
            self.notify("ERROR", f"am start 失败: {out[:200]}")
            return False
        self._game_restart_streak += 1
        self._last_action_at = time.time()
        self._last_game_restart_at = time.time()
        return True

    def restart_maa(self) -> bool:
        if not self.cfg["enable_maa_restart"]:
            self.notify("INFO", "L3 被禁用(enable_maa_restart=false), 停止升级")
            return False
        if self.cfg["check_run_directly"] and self.cfg["_run_directly"] is False:
            self.notify("WARN", "L3 跳过: GUI RunDirectly 未开启, 重启 MAA 也无法自动续跑任务")
            return False
        # 每小时上限
        now = time.time()
        self._maa_restart_times = [t for t in self._maa_restart_times if now - t < 3600]
        if len(self._maa_restart_times) >= self.cfg["maa_restart_max_per_hour"]:
            self.notify("ERROR", "L3 跳过: 已达每小时重启 MAA 上限")
            return False

        maa_exe = os.path.join(self.cfg["maa_dir"], self.cfg["maa_exe"])
        if not os.path.isfile(maa_exe):
            self.notify("ERROR", f"L3 失败: 找不到 {maa_exe}")
            return False

        self.notify("WARN", "L3: 优雅退出 MAA.exe(任务卡死, 重启游戏无效)")
        # 先礼后兵: 不带 /F 发送 WM_CLOSE, 让 GUI 正常存配置; 超时再强杀
        run_cmd(["taskkill", "/IM", self.cfg["maa_exe"]], timeout=15)
        deadline = time.time() + 20
        while time.time() < deadline and self.maa_running():
            time.sleep(1)
        if self.maa_running():
            self.notify("WARN", "MAA 未在 20s 内退出, 强制结束")
            run_cmd(["taskkill", "/F", "/IM", self.cfg["maa_exe"]], timeout=15)
            time.sleep(3)
        # 重新拉起(不带 --skip-startup-auto-run; RunDirectly 会倒计时后自动跑任务)
        self.notify("INFO", f"L3: 重新启动 {maa_exe}")
        try:
            subprocess.Popen(
                [maa_exe],
                cwd=self.cfg["maa_dir"],
                creationflags=CREATE_NO_WINDOW,
            )
        except OSError as e:
            self.notify("ERROR", f"启动 MAA 失败: {e}")
            return False
        self._maa_restart_times.append(time.time())
        self._last_action_at = time.time()
        self._game_restart_streak = 0
        self._first_down_at = None
        self._first_offline_at = None
        return True

    # ---- 致命特征词 ----
    def scan_markers(self, lines: list[str]) -> bool:
        markers = self.cfg.get("fatal_markers") or []
        if not markers:
            return False
        now = time.time()
        hit = False
        for ln in lines:
            for m in markers:
                if m in ln:
                    last = self._last_marker_hit.get(m, 0.0)
                    if now - last > self.cfg.get("marker_cooldown_s", 600):
                        self._last_marker_hit[m] = now
                        self.notify("WARN", f"致命特征词命中: {m!r} -> 重启游戏")
                        hit = True
                    break  # 一行只算一次
        return hit

    # ---- 主循环 ----
    def cycle(self, allow_action: bool) -> str:
        """一轮检测。返回本次结论描述(用于 dry-run / 日志)。"""
        cfg = self.cfg
        now = time.time()
        maa_up = self.maa_running()
        log_age = now - self._latest_log_mtime() if self._latest_log_mtime() else float("inf")

        if not maa_up:
            self._first_down_at = None
            self._first_offline_at = None
            desc = f"MAA 未运行 (log_age={int(log_age)}s) -> 被动等待"
            if self._maa_was_up and allow_action and cfg["enable_maa_restart"]:
                # MAA 刚消失且之前有活动 -> 可能意外退出; 由下一轮 log 状态决定是否拉起
                pass
            self._maa_was_up = False
            return desc

        self._maa_was_up = True
        # 静默判定: 日志长期无更新 = 任务空闲(定时等待/手动停止), 不动作
        armed = log_age < cfg["armed_log_fresh_s"]
        if not armed:
            self._first_down_at = None
            self._first_offline_at = None
            return f"MAA 运行中但日志已停 {int(log_age)}s (任务空闲) -> 被动, 不动作"

        # 冷却(仅真实动作时生效; dry-run 直接放行以展示完整判定)
        if allow_action:
            since_action = now - self._last_action_at
            since_start = now - self._started_at
            if since_action < cfg["min_runtime_s"] or since_start < cfg["min_runtime_s"]:
                return f"冷却中 (since_action={int(since_action)}s)"

        if not cfg["adb_path"] or not cfg["adb_address"] or not cfg["game_package"]:
            return "adb/地址/包名缺失 -> 只能做日志停滞检测"

        online = self.device_online()
        if not online:
            if self._first_offline_at is None:
                self._first_offline_at = now
            if now - self._first_offline_at > cfg["device_down_s"] and allow_action:
                self.notify("ERROR", "ADB 长时间离线(设备/模拟器疑似掉线), 等待模拟器恢复; MAA 内建重连会自行处理")
            return f"设备离线 {int(now - self._first_offline_at)}s"

        self._first_offline_at = None
        pid = self.game_pid()
        game_up = bool(pid)

        grace = cfg["log_grace_after_game_restart_s"]
        since_last_game = now - self._last_game_restart_at if self._last_game_restart_at else float("inf")
        waiting_grace = self._last_game_restart_at > 0 and since_last_game < grace

        # 1) 游戏进程消失
        if not game_up:
            if self._first_down_at is None:
                self._first_down_at = now
            down_for = now - self._first_down_at
            desc = f"游戏进程消失 {int(down_for)}s (阈值 {cfg['game_down_s']}s)"
            if down_for > cfg["game_down_s"] and allow_action:
                if waiting_grace:
                    desc += f" -> 距上次重启 {int(since_last_game)}s, 宽限期内等待"
                elif cfg["enable_game_restart"] and self._game_restart_streak < cfg["restart_game_max_streak"]:
                    if self.restart_game():
                        desc += " -> 已拉起游戏, 等待 MAA 续跑"
                        self._first_down_at = None
                else:
                    desc += " -> 游戏重启已达上限/被禁用, 升级重启 MAA"
                    self.restart_maa()
            return desc

        self._first_down_at = None

        # 2) 致命特征词(先于停滞判断, 更快反应)
        if allow_action:
            self.scan_markers(self.asst.read_new())

        # 3) 日志停滞 = 疑似卡死(游戏还活着但 MAA 不再有进展)
        if log_age > cfg["log_stall_s"]:
            desc = f"日志停滞 {int(log_age)}s (阈值 {cfg['log_stall_s']}s) -> "
            if not allow_action:
                return desc + "(dry-run 不动作)"
            if waiting_grace:
                return desc + f"距上次重启游戏 {int(since_last_game)}s, 宽限期内等待恢复"
            if cfg["enable_game_restart"] and self._game_restart_streak < cfg["restart_game_max_streak"]:
                if self.restart_game():
                    desc += f"第 {self._game_restart_streak} 次重启游戏, 等待日志恢复"
                    return desc
            # 重启游戏已达上限/被禁用 仍无进展 -> L3
            desc += f"重启游戏已达上限({self._game_restart_streak})或未启用 -> "
            if self.restart_maa():
                desc += "已重启 MAA"
            else:
                desc += "MAA 重启被拒/失败, 请人工介入"
            return desc

        # 恢复健康: 清零连击, 便于下次故障再次触发
        self._game_restart_streak = 0
        self._last_game_restart_at = 0.0
        return f"正常: MAA运行中, 游戏在线(pid={pid}), 日志活跃(age={int(log_age)}s)"

    def run(self, once: bool = False):
        self.notify("INFO", f"看门狗启动 配置={self.cfg['gui_config'] or '(无gui配置)'} 地址={self.cfg['adb_address'] or '(空)'}", beep=False)
        if self.cfg.get("enable_maa_restart") and self.cfg["_run_directly"]:
            self.log.log("INFO", "RunDirectly=True, L3 重启 MAA 后可自动续跑任务")
        while True:
            try:
                desc = self.cycle(allow_action=True)
                self.log.log("DBG" if desc.startswith(("正常", "冷却", "MAA 运行中但")) else "INFO", desc)
            except Exception as e:  # 兜底: 单轮异常不拖垮整个循环
                self.log.log("ERROR", f"单轮检测异常: {e!r}")
            if once:
                return
            time.sleep(self.cfg["check_interval_s"])


def register_autostart(script: str) -> None:
    py = sys.executable
    pyw = py[:-len("python.exe")] + "pythonw.exe" if py.lower().endswith("python.exe") else py
    if not os.path.isfile(pyw):
        pyw = py
    cmd = f'"{pyw}" "{script}"'
    key = r"HKCU\Software\Microsoft\Windows\CurrentVersion\Run"
    code, out = run_cmd(["reg", "add", key, "/v", "MaaWatchdog", "/t", "REG_SZ", "/d", cmd, "/f"], timeout=15)
    print(out, flush=True)
    if code == 0:
        print(f"[{now_str()}][INFO] 已注册开机自启: {cmd}", flush=True)
    else:
        print(f"[{now_str()}][ERROR] 注册失败(code={code})", flush=True)


def unregister_autostart() -> None:
    key = r"HKCU\Software\Microsoft\Windows\CurrentVersion\Run"
    code, out = run_cmd(["reg", "delete", key, "/v", "MaaWatchdog", "/f"], timeout=15)
    print(out, flush=True)
    if code == 0:
        print(f"[{now_str()}][INFO] 已取消开机自启", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="MAA 外部看门狗(零改动官方文件)")
    ap.add_argument("--config", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), CONFIG_NAME))
    ap.add_argument("--dry-run", action="store_true", help="只做一轮状态检测, 不执行任何动作")
    ap.add_argument("--once", action="store_true", help="只跑一轮(允许动作), 便于调试升级链")
    ap.add_argument("--print-config", action="store_true", help="打印生效配置后退出")
    ap.add_argument("--register-autostart", action="store_true", help="注册 HKCU Run 随登录自启")
    ap.add_argument("--unregister-autostart", action="store_true", help="取消自启注册")
    args = ap.parse_args()

    if args.register_autostart:
        register_autostart(os.path.abspath(__file__))
        return 0
    if args.unregister_autostart:
        unregister_autostart()
        return 0

    cfg = ensure_config(args.config)
    log = Logger(os.path.join(os.path.dirname(os.path.abspath(args.config)), cfg.get("log_file", DEFAULT_LOG_NAME)))

    if args.print_config:
        print(json.dumps(cfg, ensure_ascii=False, indent=2))
        return 0

    validate(cfg, log)
    wd = Watchdog(cfg, log)

    if args.dry_run:
        log.log("INFO", "==== dry-run: 只报告不动作 ====")
        desc = wd.cycle(allow_action=False)
        log.log("INFO", f"检测结论: {desc}")
        # 顺带展示日志/游戏探测细节
        log.log("INFO", f"asst.log 路径: {wd._asst_log_path() or '(无)'} 存在={os.path.isfile(wd._asst_log_path())}")
        log.log("INFO", f"最新日志距今: {int(time.time() - wd._latest_log_mtime())}s")
        return 0

    wd.run(once=args.once)
    return 0


if __name__ == "__main__":
    sys.exit(main())
