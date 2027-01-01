# MaaWirelessDevice

面向**无线真机**（Android 实体设备，非模拟器）的低延迟控制单元（ControllerUnit）插件 DLL：

- **截图**：DroidCast HTTP keep-alive JPEG（设备端 q85）+ host `cv::imdecode`，战斗连续负载 **p50 ~78 ms**（http ~63 ms + 解码 ~5–10 ms，瓶颈是 adb forward 传输 ~11 MB/s）。
- **触控**：root（`su -c`）启动 minitouch，trusted uinput + 官方同款事件序列 + 防拖飞 L 刹车；**绝不静默降级到 `input`**（`input` 仅用于 keyevent/text）。
- **自包含**：DroidCast APK 与 minitouch 内嵌在 DLL 里，运行后自举推送到设备；日志写 `<MAA安装目录>/maa_wireless_device.log`。

独立维护，不合入 MAA 官方仓库。插件走官方 `MaaFw` 控制单元槽加载，配套的通用源码级加载入口维护在公开分支 `TokikiriNanaya/MaaAssistantArknights` 的 **`feat/wireless-device-unit`** 上。

## 安装与使用

前置条件（真机一次配置）：
1. arm64-v8a + **Magisk root**（非 root uinput 会被游戏丢弃，SELinux 下官方 shell minitouch 也读不到 `/dev/input`）；无线 ADB 可 `adb connect`。
2. 16:9 逻辑分辨率：`adb shell wm size 1080x1920`（还原用 `wm size reset`，还原后插件拒绝连接）。横屏运行游戏（首次录屏授权弹框需允许）。

配套分支在官方 MAA 基础上加了两个不含插件私有代码的通用机制：
- **Core**：`extras.control_unit` 不限白名单，按 `<库名>Create / GetVersion / Destroy` 加载库并原样透传 `extras`；
- **GUI**：自动扫描 `<MAA安装目录>` 根目录下的 `*.dll`（识别 `<文件名>Create/GetVersion/Destroy` 导出、排除官方自带控制单元库）并列入下拉列表；Core 用裸文件名 `LoadLibrary` 也从根目录加载。

部署步骤：
1. 从该 `feat/wireless-device-unit` 分支 CI（`ci-windows-wireless-device.yml`，在 Fork 上仅编 Windows x64）取完整包装到 `<MAA安装目录>`；覆盖已有官方安装时跳过 `config/`、`data/`、`cache/`、`achievement/`、`Res/`、`Python/` 等个人目录，并关闭「启动时检查更新 / 自动下载更新包」（防止官方 OTA 覆盖自定义 `MAA.dll`/`MaaCore.dll`）。
2. 把本仓库编出的 **`MaaWirelessDevice.dll`** 安装到 `<MAA安装目录>` 根目录（与 `MAA.exe` 同级）：
   ```powershell
   python scripts/install_plugin.py --maa-dir <MAA安装目录>              # 关闭 MAA、拷入 DLL、写配置并重启
   python scripts/install_plugin.py --maa-dir <MAA安装目录> --dry-run     # 只预演
   # 加 --no-restart 可装完不启动；不跑脚本也可手动拷入 DLL 后在 GUI 里选
   ```
3. 启动后确认 **设置 → 连接设置**：触控模式为 **`MaaFw 插件模式（实验功能）`**，下方 **「自定义控制单元（实验）」** 下拉选中 `MaaWirelessDevice-... (MaaWirelessDevice.dll)`，填好无线地址点 **Link Start**。

往安装根目录再放其它符合 `<文件名>Create/GetVersion/Destroy` 约定的 DLL（不要与官方文件名重名），重启后列表自动多出对应项（同一时刻只用一个插件）。这些自定义命名文件不在官方 OTA 清单差集里，不会被清理。

升级：官方只改资源时直接同步 `resource/`；改 C++/C# 时在分支合并 `upstream/dev-v2` 后 push 触发 `ci-windows-wireless-device.yml` 重出完整包覆盖（保留个人目录）。插件自身升级只需重跑 `install_plugin.py`（或手动替换根目录的 `MaaWirelessDevice.dll`）。

## 实现要点

- **keep-alive + `imdecode`**：单条 `adb forward tcp:53516` HTTP 长连接复用（省每帧建连 ~22 ms）；`cv::imdecode` 直出 BGR，恒交 1280×720 横屏帧（竖屏拒绝并提示横屏）；断流自动 `repair_channel()` 自愈。
- **root minitouch-only**：`adb shell su -c "<远端路径> -i"`（`-c` 贯通 stdio；root 使 uinput 为 trusted）；远端路径 `/data/local/tmp/maa-wireless-device-minitouch`。起不来即明确失败，绝不退回 `input`。
- **letterbox 与旋转补偿**：`mt_xy` 按 `Physical size` 扣除 `wm size` 两侧黑边，并对 MIUI 缺失的 `SurfaceOrientation` 做多级方向读取；坐标不重复乘 override 避免超出面板量程。
- **坐标直接走本插件手势**：`get_features() = 0`，Core 原样调本插件 `click`/`swipe` 以保留防拖飞刹车；ESC 直接走 Android `KEYCODE_ESCAPE (111)`。
- **分项计时**：每 200 帧输出一行 `screencap phases`（`dec` 用 `GetTickCount64` 有 15.6 ms 刻度量化，`0`/`16` 代表解码多在 ~10 ms 内）。

## 构建

本地（VS 2022/2026 含 C++ 工作负载 + Python）：
```powershell
.\scripts\build_local.ps1    # 输出 out/MaaWirelessDevice.dll
# 若客户端 OpenCV DLL 更新过可加 -SyncOpenCVFrom <MAA安装目录>
```
`build_local.ps1` 会自动拉取/校验 OpenCV 4.12.0 头、生成 import lib，并在移动仓库目录后自动丢弃过期 CMake 缓存。CI `build.yml` 在 push `main` 时构建并上传单文件 `MaaWirelessDevice.dll`。

目录结构：`src/MaaWirelessDevice.cpp`（唯一实现与 `MaaWirelessDevice*` 导出）、`scripts/`（`build_local.ps1` 构建、`install_plugin.py` 安装到 MAA 根目录、`install_opencv.ps1` 与 `build_import_lib.ps1`）、`tools/diagnostics/`（标准库 Python 工具）、`externals/`（内嵌 APK/minitouch 与链接用 `opencv_world4_maa.dll`）。

## 诊断

| 工具 / 日志 | 用法 |
|---|---|
| `maa_wireless_device.log` | 连接成功标志 `connect OK, serial=... root=1 minitouch=1`；`screencap phases` 分项耗时 |
| `debug/asst.log` / `debug/gui.log` | 搜 `Loading library`、`MaaFw control unit library version` 确认加载插件；搜 `Discovered custom control unit` 确认 GUI 发现插件 |
| `tools/diagnostics/latency_stats.py` | `python latency_stats.py --from HH:MM:SS --to HH:MM:SS --by-minute` 统计 `asst.log` 截图/手势耗时 |
| `tools/diagnostics/droidcast_probe.py` | `--requests N` 测 DroidCast 帧大小与延迟（MAA 空闲时测） |
| `tools/diagnostics/keepalive_probe.py` | `--stability 200 --idle-s 30` 对比 keep-alive 与短连接 |
| `tools/diagnostics/png_tool.py` | `crop in.png x y w h out.png` 或 `diff a.png b.png` |

手动 curl 测 `http://127.0.0.1:53516` 加 `--noproxy '*'` 防系统代理干扰；延迟以连续跑任务口径为准（GUI 空闲冷帧偏高）。

## 许可证

代码以 **AGPL-3.0** 发布（与 MAA 上游一致）。内嵌/链接第三方组件：`opencv_world4_maa.dll`（OpenCV 许可证）、[rayworks/DroidCast](https://github.com/rayworks/DroidCast)（Apache-2.0）、[DeviceFarmer/minitouch](https://github.com/DeviceFarmer/minitouch)（Apache-2.0）。维护规范见 [`AGENTS.md`](AGENTS.md)。
