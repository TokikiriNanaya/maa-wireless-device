# MaaFastcap

面向无线 ADB 真机（非模拟器）的低延迟控制单元（ControllerUnit）DLL：截图走 **DroidCast HTTP keep-alive JPEG + host `cv::imdecode`**，触控走 **root 启动的 minitouch（trusted uinput，官方同款事件序列 + 防拖飞 L 刹车）**。设备端二进制（DroidCast APK 与 minitouch）以 RCDATA 资源内嵌在 DLL 中，拷一个 DLL 即可自举运行。

本项目为无线实机自用维护，不打算把私有实现合入 MAA 官方仓库；长期目标是推动官方开放通用插件槽（见 `docs/MaaFw-plugin-mode.md`）。

## 实测性能（Redmi K40，无线 5 GHz，Android 13，Magisk root）

| 指标 | 官方 `adb shell screencap` | MaaFastcap 当前版本（v2.0.12） |
|---|---|---|
| 截图中位延迟 p50 | ~1000 ms | **~76–78 ms**（战斗连续负载口径） |
| 分项拆解（常驻诊断） | — | HTTP 传输 p50 ≈ 63 ms + host 解码 ≈ 5–10 ms |
| 瓶颈定性 | 每次 fork shell 进程 | **传输 bound**（~680 KB/帧 ÷ ~11 MB/s ≈ adb forward 吞吐上限） |
| 触控后端 | minitouch（shell 身份，本机 SELinux 下 `/dev/input` 拒绝） | `adb shell su -c "<minitouch> -i"`（uid=0，uinput trusted） |

## 两种部署模式（按 MAA 官方版本选择）

| 官方 MAA 版本 | 模式 | 安装方式 |
|---|---|---|
| **≥ v6.23.5**（含 v6.24.0-beta） | **MaaFw 插件模式**：插件部署为 `MaaLinuxControlUnit.dll` + 补丁版 GUI `MAA.dll`（官方删掉了 `MaaAdbControlUnit.dll` 与 GUI 的 `MaaFwAdb` 项） | 见 [`docs/MaaFw-plugin-mode.md`](docs/MaaFw-plugin-mode.md)；一键脚本 `scripts/install_maafw.py` |
| **≤ v6.23.4** | **经典替换模式**：直接替换根目录 `MaaAdbControlUnit.dll`（GUI 触控选 `MaaFwAdb`） | `scripts/legacy/install.ps1` |

核心截图/触控逻辑完全同源：同一个源文件 `src/MaaFastcap.cpp` 同时导出 `MaaAdbControlUnit*` 和 `MaaLinuxControlUnit*` 两组符号，CMake 编译后同时产出同名双文件名的两份 DLL（内容相同，只是部署名不同）。

## 前置条件（真机端一次配置）

1. 手机支持 arm64-v8a 并已解锁 **Magisk root**（uinput 的 trusted 等级取决于创建进程 UID；非 root 的 uinput 会被游戏 Unity 前端静默丢弃）。
2. 无线 ADB 已连接（`adb connect <ip>:<port>`），建议保持充电与不息屏。
3. 设置 16:9 逻辑分辨率（MAA 与插件均要求）：`adb shell wm size 1080x1920`。
   - 本插件内置 letterbox 补偿：物理 2400×1080 面板两侧各 240 px 黑边会被正确扣除（坐标映射见下文）。
4. 手机端不再需要手动 push 任何 APK 或 minitouch 二进制（DLL 内嵌自举推送与守护）。

## 工作原理摘要

### 截图链路
- DroidCast 常驻 HTTP 服务（设备端降采样，JPEG q85，约 680 KB/帧），经 `adb forward tcp:53516` 拉流，**keep-alive 单条长连接复用**（比每帧新建 TCP 连接每帧省 ~22 ms）。
- Host 端用客户端自带的 `opencv_world4_maa.dll` 里的 `cv::imdecode` 直接解码成 BGR（替代旧 stb 解码+逐像素 R/B 交换，解码从 ~20 ms 降到 ~5 ms）。
- 恒输出 **1280×720 横屏 BGR**（满足 MAA `ControlScaleProxy` 16:9 ≥1280×720 要求，避免缩放惩罚）。
- 通道故障自动 `repair_channel()` 自愈（杀残留 → 重推内嵌 APK → 重建 forward，10 s 限流防抖）。
- 常驻分项诊断：每 200 帧往 `maa_fastcap.log` 写一行 `screencap phases ... http p50/p90 ... dec p50/p90 ... bytes p50/p90`。注意 `dec` 使用 `GetTickCount64`（15.6 ms 粒度量化），p50=0/16 代表大部分解码 <8 ms，并非真花 16 ms。

### 触控链路（minitouch-only，严禁静默降级）
- 启动命令：`adb shell su -c "<path> -i"`（必须 `-c`：Magisk 上裸 `su 0 cmd` 不接 stdio 导致无 banner 握手超时；root 身份保证 `/dev/uinput` 为 trusted 且可读 `/dev/input`）。
- 事件序列逐事件复刻官方 `MinitouchController`（down w50 / 插值 move w2 / up w50、官方 `extra_sleep` 排空）；防拖飞在横向翻页时走 `wait(150)` + L 形低速刹车后抬手。
- 坐标映射：`mt_xy` 采用与官方 `Minitoucher::scale()` 一致的基准公式，外加两项本机必要修正：
  - orientation 多级 fallback（MIUI 的 `dumpsys input` 无 `SurfaceOrientation` 字段，改读 `mCurrentRotation` 等）；
  - `wm size` letterbox 补偿（按 `wm size` 中 `Physical size` 收缩水平刻度并加黑边 offset；无 override 时退化为官方式）。
- **铁律**：触控后端起不来就明确报错/返回 false，绝不静默切到 `input tap`/`input swipe`（fling 语义是本项目要避免的，静默兜底会掩盖故障）。

## 仓库结构

```
maa_fastcap/
├── README.md                    ← 本说明
├── AGENTS.md                    ← 仓库维护规范与向官方提 PR 的对齐要求
├── LICENSE                      ← AGPL-3.0（与 MAA 上游一致）
├── CMakeLists.txt               ← CMake 构建（产出 MaaAdbControlUnit.dll + MaaLinuxControlUnit.dll）
├── .clang-format                ← 与 MAA 官方一致的格式基准（23.1.1）
├── src/
│   ├── MaaFastcap.cpp           ← 全部实现（ControllerUnit ABI、DroidCast、minitouch、双导出）
│   └── resources.rc.in          ← 嵌入 DroidCast APK 与 minitouch 的 RCDATA 模板
├── externals/
│   ├── opencv_world4_maa.dll    ← 与客户端一致的 OpenCV 4.12.0 精简版（仅链接用，运行时由 MAA 目录提供）
│   ├── DroidCast-debug-1.3.0.apk← 内嵌进 DLL 的设备端截图服务
│   └── minitouch                ← 内嵌进 DLL 的设备端触控二进制
├── scripts/
│   ├── build_local.ps1          ← 本地一键编译（自动校验 OpenCV 头版本并生成 import lib），输出到 out/
│   ├── install_opencv.ps1       ← 拉取与客户端一致的 OpenCV 4.12.0 头文件（版本不符自动重拉）
│   ├── build_import_lib.ps1     ← 由 opencv_world4_maa.dll 生成 .lib
│   ├── apply_gui_patch.py       ← 给官方 GUI 源码打 MaaFw 枚举与 extras 注入补丁
│   ├── install_maafw.py         ← 新版（≥v6.23.5）一键安装/更新/回滚/重启脚本（仓库与 zip 包通用）
│   ├── BUNDLE-INSTALL.md        ← Release zip 内的独立安装说明
│   └── legacy/                  ← 仅用于 ≤ v6.23.4 的旧版直换脚本
├── tools/
│   └── diagnostics/             ← 4 个标准库诊断小工具 + README（延迟统计 / DroidCast / keep-alive / PNG 对比）
└── docs/
    ├── MaaFw-plugin-mode.md     ← 新版 MaaFw 插件模式原理与安装/更新说明
    └── MaaFastcap-vs-Official.md← 与官方方案对比、现行设计要点与源码函数速查
```

## 构建

本地（需 Visual Studio 2022/2026 含 C++ 桌面工作负载 + Python）：

```powershell
.\scripts\build_local.ps1
# 若官方 OTA 更新了客户端的 opencv_world4_maa.dll，可加参数同步链接库并编译：
# .\scripts\build_local.ps1 -SyncOpenCVFrom E:\MAA\Arknights
```

`out/` 只生成两个插件 DLL（设备端二进制已内嵌，客户端运行目录已自带 `opencv_world4_maa.dll`）。

云端（无需本地 C++ 环境）：
- `build.yml`：push 到 `main` 自动构建并做 Python 脚本语法检查，产出 `maa-fastcap-plugins`（只含两个插件 DLL）。
- `build-gui-maafw.yml`：手动触发，输入官方 `maa_tag`（如 `v6.24.0-beta.1`），一次性构建**插件 DLL + 对应版本补丁 `MAA.dll`**（自动写入 `InformationalVersion` 对齐官方版本），并打包**自带 `install_maafw.py` 和独立 `INSTALL.md` 的可直接部署 zip**。

## 诊断

- **插件日志**：安装目录下的 `maa_fastcap.log`（连接成功行含 `root=1 minitouch=1`，`serial=` 为当前连接地址；每 200 帧输出 `screencap phases` 分项统计）。
- **延迟统计**：`python tools/diagnostics/latency_stats.py`（自动识别新版 `MaaFwController::screencap_impl` 与旧版 `MaaFwAdbController` 日志格式）。全部 4 个诊断工具用法见 [`tools/diagnostics/README.md`](tools/diagnostics/README.md)。

## 分辨率日常维护

本机当前要求 16:9 `wm size` override（插件连接时会校验）：
- 设置：`adb -s <设备地址> shell wm size 1080x1920`
- 还原物理分辨率：`adb -s <设备地址> shell wm size reset`（还原后插件将拒绝连接并提示重设）

## 第三方组件与许可证

本仓库代码以 **AGPL-3.0** 发布（与 MAA 官方仓库兼容）。

- `opencv_world4_maa.dll`：MAA 客户端自带的 OpenCV 构建（OpenCV 许可证）。
- `DroidCast-debug-1.3.0.apk`：上游 [rayworks/DroidCast](https://github.com/rayworks/DroidCast) 截图服务（**Apache-2.0**；作为外部独立进程在设备端运行并通过 HTTP 通信）。
- `minitouch`：[DeviceFarmer/minitouch](https://github.com/DeviceFarmer/minitouch) 二进制（**Apache-2.0**；作为独立设备端进程通过 stdio 管道通信）。

以上第三方组件若随发布包再分发，保留其 Apache-2.0 许可证与版权声明即可（无需向官方主仓合并任何第三方二进制）。

详细维护约定见 [`AGENTS.md`](AGENTS.md)。
