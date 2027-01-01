# MaaWirelessDevice 与官方方案对比

一句话概括：**在无线真机上，用“手机常驻服务按需出 JPEG + 长连接拉流”替代“每次 fork shell 跑 screencap”，用“root 启动的 minitouch 直发事件”替代“非 root shell 触控/慢速 input”，把截图中位延迟压到 ~78 ms，触控部署不拖飞。**

本文只描述**当前版本（v2.0.12）**的事实。早期 v1.x～v2.0.0 的实验迭代与试错记录已过时，可在 git 历史中查看，不在正文堆放。

## 1. 与官方几条路线的对比

| 维度 | 官方自研 `AdbController`（现行默认） | 旧 `MaaAdbControlUnit`（≤ v6.23.4 自带，现已删） | 官方新截图 **ARPS**（连接配置 ARPS） | **MaaWirelessDevice（本插件）** |
|---|---|---|---|---|
| 接入方式 | MaaCore 内建类，不走外部 DLL | 外部 DLL（已被官方从包内移除） | `AdbController` 内建截图后端之一 | 外部 DLL：旧版直换 `MaaAdbControlUnit.dll`；新版挂 `MaaFw` 槽（`MaaLinuxControlUnit.dll`） |
| 截图来源与压缩 | `screencap` 经 gzip / JPEG 编码 | MaaFramework ADB 控制单元（Encode/RawWithGzip 等） | 设备端常驻 `app_process` 抓屏，**lz4 无损压缩原始 RGBA** | 手机常驻 **DroidCast** 服务，**JPEG q85（有损）+ 设备端 720p 降采样** |
| 传输通道 | adb 通道（`EnableAdbLite` 可减少起 adb 进程开销） | adb / MaaFramework 封装 | `adb reverse` socket，设备端回连 | `adb forward` 上的 **keep-alive HTTP 长连接**（复用单 socket） |
| 解码 | 解压或图像解码 | 解码 + 缩放 | 无 JPEG 解码，仅 RGBA→BGR 转换 | host 端 **`cv::imdecode`** 直接出 BGR（~5 ms） |
| 实测截图延迟（无线真机连续负载） | 每次 fork shell 时可达 ~700–1000 ms | 视测速方式而定 | 依赖官方触控先连得上，本机未测到有效截图数据 | **p50 ≈ 76–78 ms**（http ~63 ms + 解码 ~5–10 ms，纯传输 bound） |
| 触控实现 | minitouch / maatouch / `input`（本机 SELinux 下 shell 身份 minitouch 读 `/dev/input` 报拒绝） | MaaFramework 触控封装 | **不负责触控**，仍配 `AdbController` | **root（`su -c`）启动 minitouch `-i` 交互管道**，uinput 为 trusted，事件序列与官方一致 |
| 升级与维护影响 | 无 | 官方升级会删掉自换的同名 DLL | 无（但仍卡触控） | 插件文件名不在官方清单中，**不会被 OTA 清理**；仅补丁版 `MAA.dll` 需随官方 GUI 更新重出 |

关于 ARPS 的补充：ARPS 和我们的 DroidCast 架构思路相近（都是设备端常驻服务 + socket 按需供帧），区别在于它用无损 lz4 raw 换取零画质损失，但单帧字节数更大；在同样受 adb 通道 ~11 MB/s 吞吐限制时未必比 JPEG 快，需实测验证。且 ARPS 本身不解决 root 触控问题。

## 2. 我们比官方多做的关键设计

### 2.1 截图：keep-alive + 设备端降采样 + `imdecode`
- 设备端直接输出 720p JPEG（约 680 KB/帧），比无损原始帧（数 MB）小一个量级；JPEG q85 有损，但实测模板匹配分数普遍 0.99+，OCR 正常。插件向 DroidCast 请求 720×1280（竖屏书写方向参数）JPEG，解码后恒归一为 **1280×720 横屏 BGR**（满足 MAA 16:9 要求；非 1280×720 横屏帧在 host 兜底缩放到 1280×720，竖屏帧直接拒绝并提示旋转）。
- **keep-alive 长连接（v2.0.9）**：复用单 socket，省掉每帧 adb 新开 device stream 的 ~22 ms，截图 p50 从 105 ms 降到 84 ms。
- **`cv::imdecode`（v2.0.10）**：用客户端自带 `opencv_world4_maa.dll` 直接解码出 BGR，替代旧 stb 解码 + 手写像素交换，解码开销降到 ~5 ms。到这一步截图已纯受 adb forward 吞吐（~11 MB/s）限制。

### 2.2 触控：root minitouch-only，绝不静默退回 `input`
- **为什么必须 root**：本机 SELinux Enforcing 下 shell 用户跑官方 minitouch 会在 `/dev/input` 报 Permission denied；而且 `/dev/uinput` 设备的 trust 等级取决于创建进程 UID——shell 创建的是 untrusted，会被游戏 Unity 静默丢弃。
- **启动方式**：`adb shell su -c "<远端路径> -i"`（`-c` 保证 stdio 正常贯通），远端路径固定为 `/data/local/tmp/maa-wireless-device-minitouch`。
- **手势细节**：事件序列（down w50 / 插值 move w2 / up w50、`extra_sleep` 排空）对齐官方 `MinitouchController`；横向翻页追加 `wait(150)` + L 形低速刹车后抬手防 fling；部署出干员栏拖动减速收尾（`slope(2,0)` 等价曲线）。
- **明确失败原则**：minitouch 起不来就报错返回 false，**绝不静默切到 `input tap`/`input swipe`**（`input` 仅保留给 `keyevent`/`text` 键盘输入）。

### 2.3 坐标映射：补上官方在两处场景下的偏差
- `mt_xy` 直接吃 1280×720 任务坐标，按面板量程比例映射并旋转，**不多乘一次 wm override**（避免超出面板轴上限被系统丢弃）。
- **letterbox 补偿（v2.0.6）**：`wm size 1080x1920` 在物理 2400×1080 屏上居中留两侧各 240 px 黑边，官方公式按满幅铺开会横向外扩（中心准、两边偏，最大偏约 ±240 px）。`mt_xy` 解析 `wm size` 的 `Physical size` 收缩水平刻度并加黑边偏移；无 override 时与官方公式一致。
- **方向读取 fallback（v2.0.2）**：MIUI 的 `dumpsys input` 没有 `SurfaceOrientation` 字段，改读 `mCurrentRotation` 等多级来源保证旋转映射正确。

### 2.4 自包含与自愈
- DroidCast APK（远端 `/data/local/tmp/MaaWirelessDevice-DroidCast.apk`）与 minitouch 二进制内嵌在 DLL 的 RCDATA 资源里（用 `self_module()` 定位本模块句柄，避免查错成 `MAA.exe` 的资源），自动推送、拉起、守护，不反复弹录屏授权。
- 无线掉线自动 `ensure_attached()` 预连接；截图通道坏死自动 `repair_channel()`（杀残留 → 重推 → 重建 forward，10 s 限流）。
- `start_app` 先解析真实启动 Activity 再拉起，避免裸包名导致 `am start` 失败。
- 连接前校验 16:9 `wm size` override（接受 1080x1920 / 1920x1080 两种书写），不符直接报错并写明修复命令。

### 2.5 常驻分项诊断
每 200 帧往 `maa_wireless_device.log` 写一行 `screencap phases`（滚动 512 样本，含 http / dec / bytes 的 p50/p90）。
注意 `dec` 用 `GetTickCount64`（15.6 ms 粒度），读数为 `0` 或 `16` 只是量化刻度，代表实际解码大多在 ~10 ms 内，不要误读成解码固定花 16 ms。

## 3. 使用前提与已知限制

**硬前提（不满足则连接失败并写日志）：**
1. **arm64-v8a** 真机 + **Magisk root**（`su -c id` 为 uid=0）。
2. 已设置 16:9 逻辑分辨率：`adb shell wm size 1080x1920`。
3. 无线 ADB 可连，手机横屏运行游戏；首次拉起 DroidCast 若弹 MediaProjection 授权框需点允许。

**已知限制：**
- **单实例**：远端 minitouch 路径固定，同一台手机不能同时跑两个 MAA 实例使用本插件。
- `wm size` override 期间手机其它界面显示会拉伸，日常不用时执行 `adb shell wm size reset` 还原。
- 深度熄屏导致无线 ADB 断开时无法自动唤醒（建议挂机插电并保持亮屏）。
- 只适配 arm64 真机；模拟器请直接用官方模拟器增强方案。

## 4. 测延迟与排障

- **MAA 侧 `asst.log`**：
  - 新版 MaaFw 模式：`MaaFwController::screencap_impl | leave, N ms`（空闲 GUI 预览间隔几秒抓一帧时数值偏高，以连续跑任务时段为准）。
  - 旧版模式：grep `screencap | leave`（务必带 `screencap` 前缀，避免混入其它组件的 `leave`）。
  - 用 `python tools/diagnostics/latency_stats.py` 统一统计（自动识别新旧两种控制器日志格式，支持 `--from/--to` 时间窗与 `--by-minute`；更多探针见 `tools/diagnostics/README.md`）。
- **插件侧**：`E:\MAA\Arknights\maa_wireless_device.log`，连接成功标志为 `connect OK, serial=... root=1 minitouch=1`。
- **独立探针**：curl 直连本地 `tcp:53516` 测 DroidCast 时加 `--noproxy '*'`，防止系统代理造成空响应假象。

## 附：当前源码函数速查（`src/MaaWirelessDevice.cpp`）

| 模块 | 函数 / 常量 |
|---|---|
| 连接装配 | `FastcapUnit::connect()`（`ensure_attached` → `parse_wm_size_override` → `probe_root` → `ensure_droidcast` → `mt_ensure`） |
| 截图通道 | `http_screenshot()`、`decode_screenshot()`、`repair_channel()`、`diag_track_frame()`、`screencap()` |
| minitouch 生命周期 | `mt_start_agent()` / `mt_handshake()` / `mt_read_orientation()` / `mt_ensure()` / `mt_alive()` / `mt_close()` |
| 手势与坐标 | `mt_down` / `mt_move` / `mt_up` / `mt_click_dev` / `mt_swipe_dev` / `mt_xy` |
| 双导出 | 旧接口 `MaaAdbControlUnitGetVersion/Create/Destroy`；新槽位 `MaaLinuxControlUnitGetVersion/Create/Destroy`（返回 `FastcapLinuxUnit`，仅把 `click_key` 的键码 1 映射为 Android 111） |
