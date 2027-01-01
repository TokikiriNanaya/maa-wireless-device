# MaaFastcap

面向无线 ADB 真机（非模拟器）的低延迟控制单元（ControllerUnit）DLL：

- **截图**：DroidCast HTTP keep-alive JPEG（设备端 q85 压缩）+ host 端 `cv::imdecode`，实测战斗负载 **p50 ~78 ms**（瓶颈在 adb forward 传输而非解码）。
- **触控**：root（`su -c`）启动 minitouch，trusted uinput + 官方同款事件序列 + 防拖飞 L 刹车；**严禁静默降级到 `input`**。
- **自包含**：DroidCast APK 与 minitouch 以 RCDATA 内嵌在 DLL 里，拷一个 DLL 即可自举运行。

本插件由自己维护自用，不把私有实现合入 MAA 官方仓库；源码级入口开放在我们自维护的 MAA Fork 分支上（见下文部署方式）。

## 当前自用部署方式（唯一在用的一套）

运行环境只有一份源码、一份安装：

| 角色 | 位置 | 说明 |
|---|---|---|
| 维护版源码 | `D:\WorkSpace\MaaAssistantArknights`（分支 `maintenance`） | 你的 GitHub Fork `TokikiriNanaya/MaaAssistantArknights` 的 `maintenance` 分支（`origin` = Fork，`upstream` = 官方）。包含 **Core 插件化**（放开 `extras.control_unit` 白名单，按 `<库名>Create/GetVersion/Destroy` 加载）和 **GUI 自动发现**（扫描 `control_units/*.dll` 并加入下拉列表） |
| 运行客户端 | `E:\MAA\Arknights` | 由上述分支 CI 编出的完整 Windows 包原位安装（个人配置/作业保留）；**应用内官方 OTA 保持关闭**，避免覆盖我们自己的 `MAA.dll`/`MaaCore.dll` |

使用流程：
1. 把本仓库编译出的 **`MaaFastcapPlugin.dll`** 放到 `E:\MAA\Arknights\control_units\`（该目录不受官方 OTA 清单差集清理影响；更新 DLL 前需先关闭 MAA 释放文件锁）。
2. 打开 MAA → **设置 → 连接设置 → 触控模式**：选 **`MaaFw 插件模式（实验）`**（选其他触控模式时插件下拉不会显示），下方独立一行 **「自定义控制单元（实验）」** 下拉会自动列出 `MaaFastcapPlugin.dll` 自报的名字（`GetVersion()` 返回字符串 + 文件名），选中即自动持久化。
3. 点 **Link Start** 连接无线地址即可。列表名称来自每个插件自己的 `GetVersion()`；往 `control_units\` 再放入其它符合 `<文件名>Create/GetVersion/Destroy` 约定的 DLL，重启后列表会自动多出对应项（同一时刻一个连接只用一个插件，切换需重连/重启）。

### 官方有更新时怎么升级（维持一份）

- **只更新资源 / 任务 JSON**：不需要编译，直接同步 `resource/` 到 `E:\MAA\Arknights`。
- **改了 Core 或 GUI 代码**：
  1. 在源码目录执行 `git fetch upstream` + `git merge upstream/dev-v2`（合并进 `maintenance` 分支，冲突人工解决，保留我们的 18 个文件改动）；
  2. push 到 `origin/maintenance` 自动触发我们 MAA Fork 上的 `.github/workflows/ci-windows-maintenance.yml`（**只编 Windows x64 单 job**，约 15–20 分钟，不跑官方 9 平台全套）；
  3. 下载产出的完整 zip，原位覆盖 `E:\MAA\Arknights`（**跳过 `config/`、`data/`、`cache/`、`achievement/`、`control_units/`、`Res/`、`Python/` 等个人目录**），重启 MAA 即可。

## 其它兼容部署方式（备用，非当前自用）

同一份 `src/MaaFastcap.cpp` 同时导出三组符号，编译后产出内容相同、文件名不同的三份 DLL：

| 文件名 | 导出符号前缀 | 适用场景 |
|---|---|---|
| `MaaFastcapPlugin.dll` | `MaaFastcapPlugin*` | **当前自用**：放进 `control_units/`，配合本 Fork `maintenance` 分支（或任何放开白名单的 Core）自动发现 |
| `MaaLinuxControlUnit.dll` | `MaaLinuxControlUnit*` | **未改 Core 的官方 MAA ≥ v6.23.5 热补丁备用**：放在安装根目录对应白名单库名，配合我们给官方 GUI 打的补丁 `MAA.dll`。一键脚本 `scripts/install_maafw.py`，对应构建工作流 `build-gui-maafw.yml`（Release zip 自带该脚本），详见 `docs/MaaFw-plugin-mode.md` |
| `MaaAdbControlUnit.dll` | `MaaAdbControlUnit*` | **MAA ≤ v6.23.4 经典直换**：替换根目录同名 DLL，GUI 选 `MaaFwAdb`。脚本在 `scripts/legacy/` |

> 名词区分：`MaaFw` 是官方 MaaFramework 插件槽的缩写（Core `TouchMode` 枚举值），`Fastcap`（MaaFastcap）是我们插件项目的名字。

## 实测性能（Redmi K40，无线 5 GHz，Android 13，Magisk root）

| 指标 | 官方 `adb shell screencap` | MaaFastcap（v2.0.12） |
|---|---|---|
| 截图中位延迟 p50 | ~1000 ms | **~76–78 ms**（战斗连续负载口径） |
| 分项拆解 | — | HTTP 传输 p50 ≈ 63 ms + host 解码实际 ~5–10 ms |
| 瓶颈 | 每次 fork shell 进程 | **传输 bound**（~680 KB/帧 ÷ ~11 MB/s ≈ adb forward 吞吐上限） |
| 触控后端 | 官方 minitouch（shell 身份，本机 SELinux `/dev/input` 权限拒绝） | `adb shell su -c "<minitouch> -i"`（uid=0，uinput trusted） |

## 真机前置条件（一次配置）

1. arm64-v8a 设备 + **Magisk root**（非 root 创建的 uinput 是 untrusted，会被方舟 Unity 前端静默丢弃触摸）。
2. 无线 ADB 可 `adb connect`；手机端无需手动 push APK/minitouch（DLL 内嵌自举推送与守护）。
3. 16:9 逻辑分辨率：`adb shell wm size 1080x1920`（还原物理分辨率用 `wm size reset`，还原后插件拒绝连接并提示）。插件内置 `wm size` letterbox 补偿，正确处理物理面板两侧黑边。

## 实现要点摘要

- **截图**：`adb forward tcp:53516` 单条 keep-alive 长连接拉流（比每帧建连省 ~22 ms）；用客户端自带的 `opencv_world4_maa.dll` 做 `cv::imdecode`；恒输出 **1280×720 BGR**（满足 `ControlScaleProxy` 16:9 要求）；断流走 `repair_channel()` 自愈（10 s 限流）；每 200 帧写一行 `screencap phases` 分项统计（`dec` 用 `GetTickCount64` 有 15.6 ms 量化，p50=0/16 代表大多 <8 ms）。
- **触控**：`su -c "<minitouch> -i"`（Magisk 上必须用 `-c` 才贯通 stdio）；坐标映射在官方 `Minitoucher::scale()` 基准上加 MIUI orientation 多级 fallback 与 letterbox 补偿；`get_features()` 为 0，MAA 原样调用我们的 `click`/`swipe`（防拖飞 L 刹车不丢）；`press_esc` 键码 `1 → Android KEYCODE_ESCAPE(111)` 映射已在插件内处理。

## 仓库结构与构建

```
src/MaaFastcap.cpp           唯一实现（截图 + root minitouch + 三组导出）
externals/                   DroidCast APK、minitouch、链接用 opencv_world4_maa.dll（OpenCV 4.12.0 精简版）
scripts/
  build_local.ps1            本地一键编译，输出到 out/ 三个 DLL
  install_opencv.ps1         拉取 OpenCV 4.12.0 头文件（版本不符自动重拉）
  build_import_lib.ps1       由 opencv DLL 生成 .lib
  apply_gui_patch.py         备用热补丁 GUI 源码补丁脚本（支持 --control-unit 参数）
  install_maafw.py           备用热补丁方案一键安装/回滚（支持 --dry-run）
  BUNDLE-INSTALL.md          备用热补丁 Release zip 的独立说明
  legacy/                    ≤ v6.23.4 旧直换脚本
tools/diagnostics/           4 个标准库 Python 诊断工具 + README
docs/                        MaaFw-plugin-mode.md（备用热补丁模式说明）、MaaFastcap-vs-Official.md（设计对比）
```

本地构建（Visual Studio 2022/2026 含 C++ 工作负载 + Python）：

```powershell
.\scripts\build_local.ps1
# 若客户端 OpenCV DLL 被官方更新过，可加 -SyncOpenCVFrom E:\MAA\Arknights
```

云端工作流（本仓库 `.github/workflows/`）：
- `build.yml`：push `main` 自动构建并检查 Python 语法，产出 `maa-fastcap-plugins`（含全部三个 DLL 文件名）。
- `build-gui-maafw.yml`（备用热补丁）：手动指定官方 `maa_tag`，编译**插件 DLL + 对应版本补丁 GUI `MAA.dll`**（写入 `InformationalVersion` 避免版本弹窗）并打自包含 zip。
- 注意：编译完整 MAA 包的 `ci-windows-maintenance.yml` 在我们的 **MAA Fork 分支 `maintenance`** 上，不在本仓库里。

## 诊断

- 插件日志：安装目录 `maa_fastcap.log`（`connect OK ... root=1 minitouch=1` 与 `screencap phases`）。
- Core/GUI 日志：安装目录 `debug/asst.log`（搜索 `Loading library`、`MaaFw control unit library version`）与 `debug/gui.log`（搜索 `Discovered custom control unit`）。
- 统计脚本：`python tools/diagnostics/latency_stats.py`（兼容 `MaaFwController::screencap_impl` 新日志与旧格式），其余用法见 [`tools/diagnostics/README.md`](tools/diagnostics/README.md)。

## 第三方组件与许可证

本仓库代码以 **AGPL-3.0** 发布（与 MAA 上游一致）：

- `opencv_world4_maa.dll`：MAA 客户端自带的 OpenCV 构建（OpenCV 许可证，运行期由客户端目录提供）。
- `DroidCast-debug-1.3.0.apk`：[rayworks/DroidCast](https://github.com/rayworks/DroidCast)（**Apache-2.0**，独立设备端进程，HTTP 通信）。
- `minitouch`：[DeviceFarmer/minitouch](https://github.com/DeviceFarmer/minitouch)（**Apache-2.0**，独立设备端进程，stdio 通信）。

维护约定见 [`AGENTS.md`](AGENTS.md)。
