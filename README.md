# MaaWirelessDevice

面向**无线真机**（Android 实体设备，非模拟器）的低延迟控制单元（ControllerUnit）DLL：

- **截图**：DroidCast HTTP keep-alive JPEG（设备端 q85）+ host `cv::imdecode`，战斗连续负载 **p50 ~78 ms**（http ~63 ms + 解码实际 ~5–10 ms，纯 adb forward 传输 bound，~11 MB/s 上限）。
- **触控**：root（`su -c`）启动 minitouch，trusted uinput + 官方同款事件序列 + 防拖飞 L 刹车；**绝不静默降级到 `input`**（`input` 仅用于 keyevent/text）。
- **自包含**：DroidCast APK 与 minitouch 以 RCDATA 内嵌在 DLL 中，拷一个 DLL 自举运行，日志写入 `<MAA安装目录>/maa_wireless_device.log`。

独立维护，不计划将私有实现合入官方仓库。源码级加载入口维护在公开分支 `TokikiriNanaya/MaaAssistantArknights` 的 **`feat/wireless-device-unit`** 上（`Wireless` 无线 + `Device` 实体真机；`MaaFw` 为官方 MaaFramework 插件槽缩写）。

## 方式一：配合 `feat/wireless-device-unit` 分支 + `control_units/` 插件目录（推荐）

该分支在官方 MAA 基础上加了两个通用机制（本身不含本插件代码）：
- **Core**：放开 `extras.control_unit` 白名单，按 `<库名>Create / GetVersion / Destroy` 加载自定义库，`extras` JSON 原样透传；
- **GUI**：自动扫描 `<MAA安装目录>/control_units/*.dll`，调用 `GetVersion()` 获取显示名并列入下拉列表。

使用步骤：
1. 下载该分支的 CI 完整包（`.github/workflows/ci-windows-wireless-device.yml`，在 Fork 上，仅编 Windows x64）解压安装到 `<MAA安装目录>`；覆盖已有官方安装时请跳过 `config/`、`data/`、`cache/`、`achievement/`、`Res/`、`Python/` 等个人目录，并关闭「启动时检查更新 / 自动下载更新包」以免官方 OTA 覆盖自定义 `MAA.dll` / `MaaCore.dll`。
2. 把本仓库编译出的 **`MaaWirelessDevice.dll`** 放到 `<MAA安装目录>/control_units/`（更新前完全退出 MAA）。
3. 启动 MAA → **设置 → 连接设置 → 触控模式** 选 **`MaaFw 插件模式（实验）`**，下方一行 **「自定义控制单元（实验）」** 下拉选中 `MaaWirelessDevice-... (MaaWirelessDevice.dll)`（自动保存）。选其它触控模式时该下拉隐藏。
4. 填好无线 ADB 地址点 **Link Start**。再往 `control_units/` 放其它符合导出约定的 DLL，重启后列表自动多出对应项（同一时刻只用一个插件）。

升级该分支：官方只改游戏资源时直接同步 `resource/`；改 C++/C# 时合并 `upstream/dev-v2` 后 push 触发 `ci-windows-wireless-device.yml`，按第 1 步重新覆盖完整包。

## 方式二：官方原版 MAA 热补丁兼容部署（备用）

不想换 `feat/wireless-device-unit` 分支完整包时，用同一源码导出的其它符号兼容官方原版：

| 文件名 | 导出符号 | 适用场景 |
|---|---|---|
| `MaaLinuxControlUnit.dll` | `MaaLinuxControlUnit*` | 官方 **≥ v6.23.5**（未放开白名单）：官方 `MaaFwController` 只认这个库名（名字带 Linux 但内容 100% 是 Windows x64 DLL），放在根目录并配合补丁版 `MAA.dll` |
| `MaaAdbControlUnit.dll` | `MaaAdbControlUnit*` | 官方 **≤ v6.23.4**：替换根目录同名 DLL，GUI 触控选 `MaaFwAdb`；脚本在 `scripts/legacy/` |

### ≥ v6.23.5 热补丁一键操作

1. 在仓库 Actions 运行 `build-gui-maafw.yml`（`maa_tag` 填官方版本 tag），下载 Release / artifact 里的 `MaaWirelessDevice-maafw-<tag>.zip`（含 `MaaLinuxControlUnit.dll`、补丁 `MAA.dll`、`install_maafw.py` 和 `INSTALL.md`）。或用本地编译的 `out/MaaLinuxControlUnit.dll` 搭配已有补丁 GUI。
2. 完整解压后运行（或手动拷文件，见下）：
   ```powershell
   python install_maafw.py --maa-dir <MAA安装目录>            # 安装/更新
   python install_maafw.py --maa-dir <MAA安装目录> --dry-run  # 只预演
   python install_maafw.py --maa-dir <MAA安装目录> --restore  # 回滚官方原版
   ```
   脚本行为：优雅退出 MAA → 仅首次备份官方 `MAA.dll` 为 `MAA.dll.official.bak` 与原触控模式 → 校验补丁标记后覆盖 → 写入 `"TouchMode": "MaaFw"` 并重启。找不到补丁 GUI 时只更新插件。`--no-restart` 表示装完不自动启动。
3. 手动安装则：退出 MAA → 拷 `MaaLinuxControlUnit.dll` 到根目录（OpenCV 用客户端自带）→ 备份并覆盖补丁 `MAA.dll` → 启动后触控模式选 **`MaaFw（MaaWirelessDevice 无线真机）`**。
4. 官方更新后：插件 DLL 不在官方 OTA 清单差集里通常不受影响，但补丁 `MAA.dll` 会被覆盖退回 `MiniTouch`（SELinux Enforcing 下会权限拒绝）——按新 tag 重跑 `build-gui-maafw.yml` 再执行 `install_maafw.py` 即可；若补丁锚点失效，`scripts/apply_gui_patch.py` 会明确指出哪个文件失配。插件源码里用 `WirelessDeviceMaaFwUnit` 把 Linux 键码 `1`（ESC）映射为 Android `111`；`get_features()` 保持 `0` 使 `click`/`swipe` 直接走本插件实现。

## 真机前置条件（一次配置）

1. arm64-v8a 设备 + **Magisk root**（非 root 的 uinput 是 untrusted，会被游戏 Unity 丢弃；SELinux 下官方 shell minitouch 也读不到 `/dev/input`）。
2. 无线 ADB 可 `adb connect`；手机无需手动 push 文件。
3. 16:9 逻辑分辨率 `adb shell wm size 1080x1920`（还原用 `wm size reset`，还原后插件拒绝连接并提示）。`wm size` override 期间其它应用画面会变形；横屏运行游戏（首次拉起 DroidCast 若弹录屏授权需允许）。

## 实现要点（为什么这样设计）

- **keep-alive + `imdecode`**：单条 `adb forward tcp:53516` HTTP 长连接复用（比每帧建连省 ~22 ms）；`cv::imdecode` 替代 stb 解码直接出 BGR，恒交 1280×720 横屏帧给 MAA（竖屏帧拒绝并提示横屏）；通道坏死自动 `repair_channel()` 自愈。
- **letterbox 与旋转补偿**：`mt_xy` 以官方 `Minitoucher::scale()` 为基准，额外按 `Physical size` 补偿两侧黑边（官方公式在 letterbox 下边缘偏差可达 ±240 px），并对 MIUI `dumpsys input` 缺失 `SurfaceOrientation` 做多级 fallback；坐标不重复乘 wm override 防止超出面板轴量程被丢弃。
- **自包含与 `get_features() = 0`**：内嵌二进制自动推送守护，避免多实例抢同一固定路径/端口；`get_features() = 0` 让 Core 直接调本插件手势，保住防拖飞 L 刹车。
- **分项计时**：每 200 帧写一行 `screencap phases`（滚动 512 样本）；其中 `dec` 用 `GetTickCount64`（15.6 ms 刻度量化），显示 `0`/`16` 代表实际解码多在 ~10 ms 内。

## 实测性能（Redmi K40，无线 5 GHz，Android 13）

| 指标 | 官方 `adb shell screencap` | MaaWirelessDevice |
|---|---|---|
| 截图中位延迟 p50 | ~1000 ms | **~76–78 ms**（连续负载） |
| 分项 | — | HTTP 传输 ~63 ms + host 解码 ~5–10 ms |

## 构建与产物

本地（VS 2022/2026 含 C++ 工作负载 + Python）：
```powershell
.\scripts\build_local.ps1
# 若客户端 OpenCV DLL 更新过可加 -SyncOpenCVFrom <MAA安装目录>；脚本会自动处理移动目录后的 CMake 缓存
```
`out/` 产出**内容相同、仅部署名不同**的三个文件（`src/MaaWirelessDevice.cpp` 同时导出三组符号）：`MaaAdbControlUnit.dll`、`MaaLinuxControlUnit.dll`、`MaaWirelessDevice.dll`。

云端工作流（本仓库 `.github/workflows/`）：
- `build.yml`：push `main` 自动构建并检查 Python 语法，上传三个插件 DLL。
- `build-gui-maafw.yml`（备用热补丁）：输入官方 `maa_tag` 编译插件 + 补丁 `MAA.dll`（写入 `InformationalVersion` 避免版本弹窗）并生成自包含 zip。
- 完整 MAA 包的 `ci-windows-wireless-device.yml` 在 **MAA Fork 分支 `feat/wireless-device-unit`** 上，不在本仓库。

目录职责：`src/MaaWirelessDevice.cpp`（唯一实现）、`scripts/`（构建、部署与 `legacy/` 旧直换脚本）、`tools/diagnostics/`（纯标准库 Python 诊断工具）、`externals/`（内嵌/链接用第三方二进制）。

## 诊断

| 工具 / 日志 | 说明与用法 |
|---|---|
| `maa_wireless_device.log` | 插件日志：成功标志 `connect OK, serial=... root=1 minitouch=1`；`screencap phases` 分项耗时 |
| `debug/asst.log` / `debug/gui.log` | 搜 `Loading library`、`MaaFw control unit library version` 看 Core 加载了哪个插件；搜 `Discovered custom control unit` 看 GUI 发现了哪些插件 |
| `tools/diagnostics/latency_stats.py` | 解析 `asst.log` 延迟/有效帧率，兼容 `MaaFwController::screencap_impl`（新）与旧日志格式；`--from HH:MM:SS --to HH:MM:SS --by-minute` |
| `tools/diagnostics/droidcast_probe.py` | 测 DroidCast 分辨率/质量参数对帧大小与延迟的影响（`--requests N`，MAA 空闲时测） |
| `tools/diagnostics/keepalive_probe.py` | 对比短连接与 keep-alive 长连接及复用稳定性（`--stability 200 --idle-s 30`） |
| `tools/diagnostics/png_tool.py` | PNG 裁剪与像素对比：`crop in.png x y w h out.png`、`diff a.png b.png` |

提示：手动用 curl 测 `http://127.0.0.1:53516` 时加 `--noproxy '*'` 防止系统代理干扰；统计截图耗时以连续跑任务时段为准（GUI 空闲预览冷帧偏高）。

## 第三方组件与许可证

代码以 **AGPL-3.0** 发布（与 MAA 上游一致）。内嵌/链接的第三方组件：`opencv_world4_maa.dll`（OpenCV 许可证，运行期用客户端自带）、[rayworks/DroidCast](https://github.com/rayworks/DroidCast)（Apache-2.0，独立设备端进程 HTTP 通信）、[DeviceFarmer/minitouch](https://github.com/DeviceFarmer/minitouch)（Apache-2.0，独立设备端进程 stdio 通信）。

维护规范见 [`AGENTS.md`](AGENTS.md)。
