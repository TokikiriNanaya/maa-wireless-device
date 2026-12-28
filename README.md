# MaaFastcap — MAA 低延迟真机 ControllerUnit DLL

把 MAA 在无线真机上的截图从"`adb shell screencap`（每帧 ~1 秒）"换成
**DroidCast HTTP JPEG + 设备端 720p 降采样**，实测单帧截图中位 ~110 ms；
触控默认走 **DLL 内置的 minitouch 后端**（官方同款 `adb shell <minitouch> -i`
交互管道，免 root、事件序列与 MAA 权威 minitouch 逐事件一致），agent 启动
失败时自动降级 `adb shell input`。防拖飞用官方同款 extra_swipe L 形刹车。

不是改 MAA 本体，而是替换 MAA 客户端根目录的 `MaaAdbControlUnit.dll`——
MAA 的 Core 会按名加载它（GUI 里选 **MaaFwAdb（实验功能）**）。这是最小侵入
面的扩展点：升级 MAA 被官方 dll 覆盖后，重新拷一次即可，备份链完整可回滚。

**设备端服务（DroidCast APK + minitouch 二进制）以 Win32 RCDATA 资源嵌入
DLL 内部**，只拷一个 dll 过去即可，DLL 负责推送、启动、维护通道，不需要
手动 push。

---

## 1. 实测对比（5 GHz 满格，无线真机 Redmi K40，Android 13）

| | MAA 官方默认 | MaaFastcap（v2.x） |
|---|---|---|
| 截图链路 | `adb shell screencap` 全帧 | DroidCast 常驻 HTTP，`width=720&height=1280&quality=85` 设备端降采样 |
| 输出给 MAA | 物理分辨率原帧 | **恒 1280×720 横屏 BGR**（与 MAA 基准分辨率一致，不触发缩放惩罚） |
| 触控链路 | minitouch（`-i` 交互） | **DLL 内置 minitouch 后端**（官方同款 `-i` 交互管道，免 root，事件序列逐事件复刻）；agent 启动失败自动降级 `adb shell input swipe` |
| 实测中位 | ~1000 ms / 帧 | **~112 ms / 帧**（高负载连续识别段 97–101 ms） |
| 断线恢复 | 无（永久卡死） | 截图失败自动重建 DroidCast + forward（10 s 限流自愈）；minitouch 进程掉线自动重启 agent |

延迟数据来源：MAA `asst.log` 内 `MaaFwAdbController::screencap` 计时，同设备
同任务对比 v1.4.0（med 178）→ v1.5.0 起（med 112，-37%）。详细方法论见
`scripts/seg_latency.py`。

---

## 2. 实现要点

### 2.1 截图链路（低延迟的关键）

1. **设备端降采样**：请求 `width=720&height=1280`（竖屏书写），DroidCast 在
   设备上直接降采样并 JPEG 编码，传输字节少、单帧短。
2. **分辨率归一**：无论手机物理分辨率（如 2400×1080）与 `wm size override`
   如何，DLL 恒输出 **1280×720 横屏**——MAA 的 `ControlScaleProxy` 只收
   16:9 横屏帧，竖屏帧直接拒绝并写诊断日志。
3. **失败路径全记录**：connect/无响应/坏包/竖屏各有标记，写
   `MaaAdbControlUnit.dll` 同目录的 `maa_fastcap.log`（旧版静默失败是排查
   大坑，已修）。
4. **自愈**：截图失败 → `repair_channel()`（杀残留 DroidCast → 重推内置
   APK → 重启 → 重建 `adb forward` → 重试），10 s 限流防抖；connect 超时
   1 s，让 MAA 快速感知而非傻等 6 s。

### 2.2 触控链路（v2.0.0 起：minitouch 后端为主）

v2.0.0 起触控默认走 **DLL 内置的 minitouch 后端**——`adb shell input`
有结构性死结：一条 gesture = 匀速移动 + 到点立刻抬手，无法在抬手前表达
"按住不动 / 低速收尾"，快滑必然被判成 fling（选人界面翻页落位甩过头、右侧
干员只露一半，正是此问题）。minitouch 协议则能在一条不抬手的流里编排完整
官方事件序列。

- **后端选择与拉起**：`connect()` 时把 DLL 内嵌的 minitouch 二进制（RCDATA，
  与官方同尺寸同版本）push 到 `/data/local/tmp`，然后以**官方同款交互方式**
  拉起——`adb shell <minitouch> -i`，命令写其 stdin、`^` banner 从其 stdout
  读（官方 `config.json` 的 callMinitouch 模板就是 `-i`，非 TCP:1111 监听）。
  真机验证：`-i` 模式稳定且**无需 root**（shell 用户在 uhid 组，可开
  `/dev/uinput` 注入），而 TCP 监听模式首实例能绑、重启后卡死——故不用。
  启动/握手硬失败会在本会话内闩锁（不逐次重推）；stdin 写入失败/进程死亡则
  解闩自动重启 agent（自愈）。agent 生命周期绑定 DLL 持有的子进程，无需
  pkill / forward / 设备端清理。
- **事件序列逐事件复刻官方 MinitouchController**：click = `down(w50) +
  up(w50)`；swipe = `down` → 按 2 ms 步长三次样条插值 move（每步报文自带
  `w 2`，由设备端 agent 真实控速，200 ms 滑动就是 200 ms）→ 收尾 move 到
  精确终点 → `up`；宿主侧结束时按累计 wait `Sleep`（官方 extra_sleep 语义），
  下次手势/截图不会追上前一次。
- **防拖飞 = 官方 extra_swipe**：横向翻页（|dx| > 2|dy|、≥ 2/5 屏宽、起点在
  画面上部 3/4 区域，如肉鸽分队翻页）在主滑动到位后追加 `wait(150ms)` 停留
  + 沿 `-y` 100 display px/200 ms 的 L 形刹车再抬手，水平速度归零后才 up，
  Android 判定不出 fling。判定用"起点限高"防止把底部部署栏里横拖干员误判成
  翻页；纵向滚动与精确拖拽 1:1 不套刹车。
- **坐标换算**：MAA 任务坐标（1280×720 帧空间）→ ×(override/720p) 到设备
  逻辑分辨率（如 1920×1080）→ 按 banner max 与 `dumpsys input`
  SurfaceOrientation 旋转映射触控面板原生坐标——与官方 `scale()` 同一套公式
  （banner 两尺寸大者作 X 小者作 Y 也与官方一致）。
- **降级**：agent 起不来或握手失败 → 自动退回 `adb shell input` 路径
  （duration 原样下发同官方语义；翻页仍用独立第二条 `input swipe` 做 L 形
  刹车兜底）。GUI 触控方式仍选 MaaFwAdb，无需任何设置改动。
- 早期版本（1.6.0–1.6.2）曾用 `motionevent` 分步慢拖防甩飞——已弃用（分步
  要逐条 spawn `input` 进程，真机一卡一卡且总时长被拉长）；1.6.3/1.6.4 的
  纯 `input swipe` 方案快滑必 fling，选人翻页问题即由此而来，v2.0.0 用
  minitouch 后端根除。

### 2.3 启动客户端

MAA 只传包名（如 `com.hypergryph.arknights`），直接 `am start -n 包名` 必抛
`Bad component name`。DLL 先 `cmd package resolve-activity` 解析真实启动
Activity 再启动，解析失败兜底 `monkey`——「开始唤醒」不再秒败。

---

## 3. 仓库结构

```
maa_fastcap/
├── README.md                 ← 你正在看的
├── CMakeLists.txt
├── .gitignore
├── src/
│   ├── MaaFastcap.cpp        ← DLL 源文件（ControllerUnit 实现，全部逻辑）
│   └── resources.rc.in       ← RCDATA 模板（嵌入 DroidCast APK + minitouch）
├── externals/
│   ├── opencv_world4_maa.dll ← 从 MAA 客户端根目录拷入（~13 MB，CI 链接用）
│   ├── DroidCast-debug-1.3.0.apk  ← 嵌入（打包后用户不必感知）
│   └── minitouch (arm64-v8a)      ← 嵌入；v2.0.0 起真正使用（-i 交互后端）
├── scripts/
│   ├── install_opencv.ps1    ← 一次：拉 opencv 4.x headers（并合成 opencv_modules.hpp）
│   ├── build_import_lib.ps1  ← 从客户端 opencv_world4_maa.dll 生成 .lib
│   ├── build_local.ps1       ← 本地构建（需要 VS + C++ 桌面工作负载）
│   ├── install.ps1           ← 部署 DLL 到客户端（同时放置恢复套件）
│   ├── fastcap-restore.ps1   ← 官方更新覆盖后，一键把自编译 DLL 换回来
│   ├── fastcap-restore.bat   ← 同上，双击入口
│   ├── seg_latency.py        ← 按 DLL 换装时刻切分 asst.log，对比换前后延迟
│   ├── latency_stats.py      ← 解析 asst.log 中 screencap 计时统计
│   ├── probe_720p.py         ← 独立基准：走与 DLL 相同的 forward 通道测 720p 请求
│   ├── measure_droidcast.py  ← DroidCast 直连测量
│   └── probe_resize_semantics.py ← 探测 DroidCast 缩放参数语义
├── docs/
│   └── MaaFastcap-vs-Official.md ← 与官方实现的详细对比 + 完整版本演进史
└── .github/workflows/build.yml    ← push main 自动 MSVC 构建（无本地 VS 也行）
```

---

## 4. 构建

### 4.1 走 GitHub Actions（推荐，本机不需要 VS/C++）

```bash
cd maa_fastcap
git add . && git commit -m "..." && git push origin main
```

workflow 会自动构建，产物 `maa-fastcap-bundle` 含：
- `MaaAdbControlUnit.dll` ← 唯一要拷到客户端的文件
- `opencv_world4_maa.dll` ← 跟随 dll 一起
- DroidCast APK / minitouch 是中间产物，已嵌入 DLL，不需要这两个

> 构建依赖 `externals/opencv_world4_maa.dll`（CI 链接时按符号生成 import
> lib）。**注意：仓库用 LFS 或直接提交均可，但该文件 ~13 MB，改动时留意。**

### 4.2 本地构建（需要 Visual Studio 2022 + C++ 桌面工作负载）

```powershell
cd maa_fastcap
Copy-Item 'E:\MAA\Arknights\opencv_world4_maa.dll' externals\
.\scripts\build_local.ps1
```

输出在 `out/`。

---

## 5. 部署到客户端

> **版本分水岭（重要）**：MAA **v6.23.5**（2026-12-28 发布的 PR #19455）从官方包中移除了
> `MaaAdbControlUnit.dll` 与 `MaaFwAdb` 触控模式，GUI 会把旧存档 `MaaFwAdb` 自动改写成
> `MiniTouch`（官方 shell minitouch 无 root 在实机上会因 `/dev/input` Permission denied 失败）。
> - **MAA ≥ v6.23.5（含 v6.24.0-beta）**：用下方的「5.-1 新模式：MaaFw 插件槽 + 微补丁 GUI」。
> - **MAA ≤ v6.23.4**：沿用下文 5.0 的 `MaaAdbControlUnit.dll` 替换法。

### 5.-1 新模式：MaaFw 插件槽 + 微补丁 GUI（MAA ≥ v6.23.5，v2.0.12 起）

原理：官方保留的通用 `MaaFwController`（`TouchMode = "MaaFw"`）支持通过
`extras.control_unit` 按名加载外部 ControlUnit DLL（接口 ABI 与 `MaaFwControlUnitAPI` 一致）。
本仓库 v2.0.12 起同一 DLL 额外导出 `MaaLinuxControlUnitGetVersion/Create/Destroy`，
以 `MaaLinuxControlUnit.dll` 文件名部署（避开 OTA 清理名单）；
官方 WPF GUI 的 C# 枚举中已无 `MaaFw`，因此需要配套使用由
`.github/workflows/build-gui-maafw.yml` 编译的**补丁版 `MAA.dll`**
（仅给 GUI 枚举/下拉列表补回 `MaaFw` 项，并在连接前通过官方 `AsstSetConnectionExtras`
把 `control_unit`/`adb`/`address` 传入 Core，`MaaCore.dll` 与资源文件完全不动）。

前置条件与旧版相同（手机无线调试已连、`adb shell wm size 1080x1920` 已设置、Magisk root 可用）。

安装（**先完全退出 MAA**）：
1. 从本仓库 Release（`MaaFastcap v2.0.12 (...)`）下载 `MaaFastcap-maafw-<官方tag>.zip` 解压：
   - `MaaLinuxControlUnit.dll` → 复制到 `E:\MAA\Arknights\`（与 `opencv_world4_maa.dll` 同目录）。
   - `MAA.dll` → 先把安装目录原 `MAA.dll` 备份为 `MAA.dll.bak`，再复制覆盖。
2. 启动 MAA → 设置 → 连接设置 → 触控模式选择 **`MaaFw（Fastcap 无线真机高速控制）`** → 连接。
3. 后续若官方 OTA 更新了 GUI（`MAA.dll` 被官方版覆盖），触控模式会退回 MiniTouch；
   在 MAA 关闭后用对应官方版本的补丁包重拷一次 `MAA.dll` 即可，`MaaLinuxControlUnit.dll` 不受影响。
   新官方 tag 可在 Actions 手动运行 `build-gui-maafw` 指定 `maa_tag` 重出包。

---

以下 5.0 内容**仅适用于 MAA ≤ v6.23.4**。

前置条件（一次）：
1. 手机开无线调试（`adb pair`/`adb connect`），保持亮屏解锁。
2. **设置逻辑分辨率**（MAA 官方文档同款）：`adb shell wm size 1080x1920`。
   可配 `maa-fastcap-startup.bat` / `maa-fastcap-finish.bat` 一键设置/还原
   （在客户端目录自建，见下方）。
3. MAA 连接设置 → 触控方式选 **MaaFwAdb（实验功能）**。

安装：

```powershell
Copy-Item 'D:\path\MaaAdbControlUnit.dll' 'E:\MAA\Arknights\MaaAdbControlUnit.dll'
```

安装前先**完全退出 MAA**（DLL 被加载时无法覆盖，会报"文件被占用"）。
DLL 会自备份的现场示例（已部署机器上）：

```
MaaAdbControlUnit.dll            ← v2.0.11（minitouch 后端，root 启动）
MaaAdbControlUnit.dll.official.bak   ← 官方原版
MaaAdbControlUnit.dll.1.5.0.bak  ← 各历史版本备份链（1.0.0~1.6.4）
```

回滚：改回对应 `.bak` 文件名即可。

### 5.0 官方更新覆盖后的恢复（重要）

**背景**：MAA 客户端更新是**整目录覆盖**（`MaaUpdater` 解开官方包后覆盖根目录全部文件，
含 `MaaAdbControlUnit.dll`）。所以**每次官方程序更新都会把自编译 DLL 冲掉**，这是设计使然，
与 DLL 内容无关；而且"更新检测"只看**版本号**（本地 < 远程最新），替换 DLL 不会影响它——
所以"换回去后官方还提示更新"是正常现象，不是替换操作引入的。

现场判定（3 秒）：

```powershell
(Get-Item 'E:\MAA\Arknights\MaaAdbControlUnit.dll').Length      # 4,144,640 = 我们的 v2.0.11
# 792,064（约 0.79 MB）= 官方原版 → 已被覆盖
```

另可看同目录 `.official.bak` / `MaaAdbControlUnit.dll.official-<时间戳>.bak` 的**修改时间**，
那就是官方更新落地的时间点。

**一键恢复**（客户端目录自带，依赖同目录的 `MaaAdbControlUnit.dll.fastcap-*` 源副本）：

```powershell
# 直接双击（推荐）
fastcap-restore.bat

# 或手动
powershell -ExecutionPolicy Bypass -File E:\MAA\Arknights\fastcap-restore.ps1
```

脚本行为：① 若 MAA.exe 在运行则拒绝（DLL 被锁）；② 当前已是我们的则跳过；
③ 否则先把官方版备份成 `MaaAdbControlUnit.dll.official-<时间戳>.bak`，再拷回源副本并校验 md5。
源副本按版本命名（`...dll.fastcap-2.0.11`），脚本自动探测，升级版本后无需改脚本。

**部署时自动放置**：`scripts/install.ps1` 在拷入 DLL 的同时，会写出
`MaaAdbControlUnit.dll.fastcap-<ver>` 源副本并把 `fastcap-restore.ps1/.bat` 放到客户端目录。

> **彻底不被覆盖**：MAA 里把「设置 → 更新设置」的**启动时检查更新**关掉、
> **自动下载更新包**关掉（配置项 `Update.CheckOnStartup` / `Update.AutoDownloadUpdatePackage`），
> 就不会再提示/下载/覆盖。代价是需手动升级，升级完再跑一次 `fastcap-restore.bat`。

> **v2.0.10（2026-10-09）**：host 解码从 stb_image 换成 `cv::imdecode`
> （libjpeg-turbo，即 MAA 客户端自带 `opencv_world4_maa.dll` 里的同一实现）。
> >
> > v2.0.9 真机复验**完全达标**（n=2438 帧）：截图 p50 105→**84ms**、帧间隔 p50
> > 113→**86ms**、中位帧率 8.8→**11.6 FPS**、端到端 p50 ~127→**~100ms**（识别+
> > 决策派发 p50 22→16ms）——21ms/帧与探针预测的 22ms 吻合。
> >
> > 剩下 host 侧 ~20ms 的拆解（C++ A/B 实测，200 帧/轮）：stb 解码 9.6ms +
> > 逐像素 R/B 交换循环 ~10ms。`cv::imdecode` 直接出 BGR，**解码 5.4ms 且交换
> > 循环整个消失** → 省 **14.6ms/帧**。DLL 同时小了 76KB（stb_image 移除）。
> >
> > 正确性验证（`tools/match_ab_test.cpp`，真机实时帧 + 191 个 MAA 真模板，
> > TM_CCOEFF_NORMED）：两条解码路径**模板匹配决策完全等效**——0 个位置错位、
> > 0 个阈值决策翻转（0.7/0.8/0.9 三档）、真实匹配（score 0.91/0.97/0.99）分数差
> > ≤0.00003。唯一差异是解码器舍入：2.2% 采样点相差 ≤3/255（stb 与 libjpeg-turbo
> > 的 IDCT/上采样精度不同，两者都是"正确"解码），对匹配分数影响 <0.001。
> > squash 兜底路径（DroidCast 万一返回原生 2400×1080）同样 A/B 验证通过。
> >
> > 预期：截图 p50 84→~70ms、端到端 ~100→~85ms、中位帧率 11.6→~13.9 FPS。
> >
> > **真机复验（2026-10-09，经 v2.0.11 诊断版分项计时定案）**：首次复验截图
> > p50 94ms 未达标；免换装取证排除内容混淆（两次同为 MultiCopilot 战斗、同结构
> > 子任务）、连接故障（运行窗口零 repair/重试/hung）、静态链路差异（两边战斗
> > 第一分钟都是 ~83ms）——该次是会话级 http 漂移（约 +25ms，战前/战斗/战后所有
> > 阶段同步变慢，识别也 16→22ms），不是解码回归。环境正常后复跑：**截图 p50
> > 76ms（p90 90 / p99 103）、帧间隔 p50 80ms、12.3 FPS**；诊断版打出 dec
> > p50≈0–5ms / http p50 63ms / bytes p50≈700KB → 700KB÷63ms≈11.1MB/s，正是
> > adb forward 吞吐上限——**截图已纯传输 bound，host 解码优化确认生效**
> > （decode 20→~5ms，且已小到中位耗时里看不见）。
>
> **v2.0.11（2026-10-09）**：截图通道加**分项相位计时**（原为诊断，转常驻）——
> `http_screenshot()` 与 `decode_screenshot()` 各自计时（`m_last_http_ms` /
> `m_last_dec_ms`），滚动 512 样本窗口，每 200 帧往 `maa_fastcap.log` 打一行：
> `screencap phases n=… http p50=… p90=… dec p50=… p90=… bytes p50=… p90=…`。
> 零依赖（GetTickCount64 + vector，每帧仅几次 push_back），就是它刚把
> "v2.0.10 延迟回归"一案拆穿：dec 与 http 分家、传输 bound 一眼可辨。
> 读表注意：dec 计时受 GetTickCount64 的 **15.6ms 刻度量化**——p50=0/p90=16
> 表示"多数解码 <8ms、少数跨过一个 tick"，别读成"解码要 16ms"。

> **v2.0.9（2026-10-09）**：截图通道改**长连接（keep-alive）**，消掉每次截图新建 TCP
> 连接的开销。起因是延迟实测（`asst.log` n=47253 帧）：端到端 p50 ≈ 127 ms，其中截图
> 105 ms，循环被截图卡死（帧间隔 p50 113 ms，中位 8.8 FPS）。
> >
> > 拆解 80 ms 的 DroidCast HTTP 往返：TCP connect 0.7 ms + 固定开销 ~20 ms（连 64px
> > 小图也要 20 ms）+ ~45 ms 传 490 KB（adb forward 吞吐 ~11 MB/s，设备 5G/866Mbps
> > 不是射频瓶颈）+ ~12 ms 设备端缩放/JPEG。实测**新建连接比 keep-alive 多花 ~22 ms**
> （forward+新连接 p50 93.6 ms vs forward+keep-alive p50 71.2 ms，p90 106→80）——
> 这 22 ms 是 adb 为每个 host 侧新连接新开一条到设备的 stream 的成本。
> >
> > 实现：`http_screenshot()` 改为复用单条 socket（`Connection: close` 去掉，按
> > `Content-Length` 精确读完即返回，不再等对端关包），失败自动换新 socket 重试一次；
> > `repair_channel()`（重建 forward）与 `teardown()` 会同步关掉旧 socket。稳定性：
> > 200 连发 0 失败，空闲 20 s 后仍存活（仅长空闲后首帧 138–193 ms，任务间无所谓）。
> >
> > 预期：截图 p50 105→~83 ms、端到端 p50 ~127→~105 ms、中位帧率 8.8→~11 FPS。
> > 已测量但**未采用**的选项：降 JPEG 质量（DroidCast 完全忽略 quality 参数，
> > q85/q50 都是 ~499 KB）、关 WiFi power_save（+0.1 ms，无变化）、直连设备 LAN
> > （每次新连接 296 ms，比 forward 慢 3.5×）。因尾插损坏无法使用 USB 有线。

> **v2.0.8（2026-09-07）**：热修 v2.0.7 的 bounds_check 轴序错误——它把部署拖动
> 的插值 move **全部拦掉**了（真机 Copilot 表现：干员/障碍物"连拖都拖不出来"）。
>
> v2.0.7 加的 raw bounds_check 比较基准写反：第一分量比 `m_mt_max_x`（横屏**长边**）、
> 第二分量比 `m_mt_max_y`（**短边**）；而 orientation-1/3 的 `mt_xy` 输出是
> (短轴, 长轴)——检查实际变成了"task x ≤ ~560 才放行"，右侧干员栏（x 到 1224）拖出的
> 每次部署全部 continue 跳过，swipe 塌缩成原地 down+up（同一拖动实测 401ms→100ms，
> 100ms = down w50 + up w50）。干员从未被拿起 → "没拖出来"。
>
> 修复：按短/长边归一后检查"两分量都在 [0,长边] 且至少一个在 [0,短边]"——这才是
> 短×长面板真实域，四个 orientation 全部正确；本机 orientation-1 恢复 v2.0.6 行为
> （move 全发），越界点跳过语义保留。
>
> 换装 v2.0.8 即可（v2.0.7 已保留为 `MaaAdbControlUnit.dll.2.0.7.bak` 可回滚）。

> **v2.0.7（2026-09-07）**：全面源码一致性审计后的两处对齐（用户铁律：与官方源码严格
> 一致，源码里速度这么设计就一定有它的道理）——部署拖动的**速度曲线**此前没跟源码走。
>
> **1. 部署拖动曲线 = 官方 `BattleSwipeOper` slope(2,0)**：官方 `deploy_oper` 拖干员/障碍物
> 出干员栏时传 `specialParams[2]=2 / [3]=0`（`cubic_spline` 减速到 0 再松手），其余滑动走
> 默认 slope(1,1) 线性。DLL 之前整条 swipe 硬编码线性匀速 → 每次部署松手都带残余速度，
> 游戏偶发判为 fling/不落地（真机 Copilot 每局 1–2 次"拖了但放不出"，MAA 无部署后校验
> 所以无感知）。ControlUnit ABI 只有 5 参（slope 传不进来，官方原版 DLL 同样），故按官方
> 选参逻辑的几何复刻：起点在干员栏（y≥580 = 官方 `BattleAvatarReMatch` roi 顶）且终点在
> 场上（y<580）→ slope(2,0)；与翻页刹车 gate（y≤540）构造互斥。
>
> **2. 越界语义对齐 `MinitouchController`**：起点越界 clamp 回屏内（终点允许出屏）；
> 插值循环逐点 raw bounds_check（越界点跳过、终点越界不 move）；click 越界仅记日志照发。
>
> 换装 v2.0.7 即可（v2.0.6 已保留为 `MaaAdbControlUnit.dll.2.0.6.bak` 可回滚）。

> **v2.0.6（2026-09-07）**：修复"点击坐标外扩"——不是截图问题，是坐标换算把黑边算进去了。
> 开发者选项"显示点按操作反馈"实测：横屏点击向屏幕两侧外扩、正中准、竖向不偏。
>
> **根因**：`wm size 1080x1920`（MAA 16:9 要求）把逻辑内容缩成 1920×1080，居中放在
> 物理 2400×1080 面板上（两侧各 240px 黑边）。minitouch raw 空间覆盖**整个物理面板**
> （banner max=19199×8639 ≈ 2400×1080 @8 刻度/px，`getevent -p` 确认 fts_ts 全幅），而
> 截图/任务坐标系是干净的 1920×1080 内容（实测 DroidCast 帧 1280×720 无黑边）。旧 `mt_xy`
> 把 1920 宽的内容按 raw 满幅 19199 分摊，等于铺满 2400 宽的物理屏 → 每个点击被推向两侧，
> 误差 = 0.25·content_x − 240px（中心 0、内容左/右边缘 ±240px）。官方 MAA 不做这个补偿，
> 是因为它从不在 wm override 下运行（截图物理范围 = 触控面板范围，天然无 letterbox）。
>
> **修复（~15 行，DLL 内部）**：`parse_wm_size_override()` 顺带解析同一份 `wm size` 输出里
> 的 `Physical size` 行（零额外 adb 调用）并缓存 `m_phys_w/h`；`mt_xy()` 按
> content/physical 比例收缩屏幕水平刻度、再加半边黑边宽度作 offset，把任务坐标映射进
> **居中内容窗口**（例：xs 15.0→12.0、xoff≈1920 raw）。四个 SurfaceOrientation case 套用
> 同一几何；解析不到 Physical size 时 xoff=0、xs 全幅，与官方 `Minitoucher::scale()` 逐位
> 一致，无回归。竖向本来就不需要补偿（内容高 = 面板高，无上下黑边）。
>
> 换装 v2.0.6 即可（v2.0.5 已保留为 `MaaAdbControlUnit.dll.2.0.5.bak` 可回滚）。
> 日志判据：connect OK 行出现 `physical: 2400x1080`（说明补偿已生效）；补偿参数
> content_window≈15359 raw、xoff≈1920 raw。验证：反馈圈应精确落在按钮上，部署拖放精确落位。

> **v2.0.5（2026-09-07）**：两件事，同一根线：v2.0.4 的 root 方向对了但语法错了，
> 且它的静默 input 兜底把失败藏了起来。
>
> **1. 启动命令修对**：v2.0.4 用的 `adb shell su 0 <path> -i` 在 Magisk 上起不来——
> 裸 `su 0 cmd` 形式不会把子进程 stdio 接过来，minitouch 永远不打印 banner，
> handshake 超时（现场日志 `minitouch handshake timeout`）后 DLL 静默掉到 input 兜底，
> 部署拖动的 fling 问题（拖了没放下）正是兜底路径的 `input swipe` 造成的。
> 改为 `adb shell su -c "<path> -i"`（经 shell exec，stdio 正常贯通，真机验证 banner
> 照常返回）。
>
> **2. 移除全部 adb-input 兜底，minitouch 成为唯一触控后端**（与官方
> MinitouchController 一致：click=down+up、swipe=插值+L 刹车，全走同一条 agent
> 管道）：`connect()` 里 mt_ensure 失败现在**直接连接失败**（root 探测改为硬门槛）；
> click/零长 swipe/swipe/touch_down/move/up 的 `input tap`/`input swipe`/
> `input motionevent` 兜底分支全部删除，agent 不可用时操作返回 false，由 MAA 上层
> 重试/报错——**不再有静默降级，任何后端问题都会直接暴露**。同时删掉了只为
> input 命令服务的 dev_x()/dev_y()（display 坐标换算）和 m_contact_pos（只为
> 合成 motionevent UP 而跟踪触点）。`input keyevent`/`input text` 保留（键盘不走
> 触控后端，官方亦然）。
>
> 换装 v2.0.5 即可（v2.0.4 已保留为 `MaaAdbControlUnit.dll.2.0.4.bak` 可回滚）。
> 日志判据：`connect OK ... root=1 minitouch=1`；若看到 `minitouch=0` 或
> `connect failed: minitouch agent unavailable`，说明 agent 起不来，把
> `maa_fastcap.log` 发回排查——这次不会再无声切到 input 了。

> **v2.0.4（2026-09-07）**：v2.0.3 把 click 切到 `input tap` 的根因诊断错了。真正的根因更
> 深一层、影响整个 uinput 通道：**minitouch 二进制用 `adb shell <path> -i` 启动，进程身份
> 是 shell 用户（uid=2000），uinput 设备的 trust 等级 = 创建进程 UID，所以
> `/dev/uinput` 被标记为 untrusted；方舟 Unity 前端静默丢弃所有 untrusted uinput 触摸**
> （顶部 Terminal click 没踩到只是因为游戏 z-order 高于 NavigationBar 拦截区；中部/
> 底部按钮、横向 swipe 全都中招）。`input tap` 之所以一直能用，是因为它走系统 server
> 的 InputManager 派发，不经过任何 uinput 设备，跟 trust 无关。**修复一行**：
> `mt_start_agent()` 启动命令从 `adb shell <path> -i` 改为 `adb shell su 0 <path> -i`，
> 让 minitouch 以 root 身份跑、uinput 设备变 trusted，**所有触摸（click + swipe）继续
> 走 minitouch 管道、与官方 MinitouchController 逐事件一致，不需要分通道、不需要逐
> 区域改**。v2.0.3 那个 click 走 input tap 的改动撤销回 mt_click_dev。真机同页同任务同设备 A/B：minitouch-as-shell swipe 0% 画面
> 变化、minitouch-as-root swipe 列表从第一页翻到第二页完整换页。换装 v2.0.4 即可
> （v2.0.3 已保留为 `MaaAdbControlUnit.dll.2.0.3.bak` 可回滚）。**首次运行会弹一次
> Magisk "Shell 已被授予超级用户权限" toast**，勾选"始终允许"后不再弹。

> **v2.0.3（2026-09-07，根因诊断错误，已被 v2.0.4 替换）**：v2.0.2 orientation 修对（日志 `orient=1`）后跑主线仍卡
> "开始突袭"页——按钮点了但战斗没开。真机同页同点 A/B 对照：minitouch uinput 注入
> panel(744,17654)=dev(1765,987) 画面 delta **0.16%**（getevent 确认 X/Y 都写进内核但被吞）；
> `input tap` 同一点 delta **76.7%**（直接进助战选人页）。而顶部区域（终端按钮 dev 1455,241）
> uinput 注入一直有效——被吞的是**旋转后贴 display 底边的手势区**（这台设备三键导航但
> NavigationBar0 窗口隐藏时仍活着、带 BLOCK_UNTRUSTED）。uinput 事件被系统当真实手指流
> 处理，绕不开边缘/导航区域拦截；`input tap` 是 InputManager 软件注入直接派发，不受影响。
> **click() 与零长 swipe 改走 `input tap`**（display dev_x/dev_y，官方 Adb 模式同款），
> 真实 swipe 仍走 minitouch（插值+L 刹车，防翻页飞，最初痛点）；`mt_click_dev` 删除。
> 换装 v2.0.3 即可（v2.0.2 已保留为 `MaaAdbControlUnit.dll.2.0.2.bak` 可回滚）。真机验证：
> `input tap` 同点 76.7% 画面推进进助战页 ✓。

> **v2.0.2（2026-09-07，热修复）**：v2.0.1 只修了 `mt_xy` 的 scale 分母（kOutW/kOutH），但
> `mt_read_orientation()` 还是官方那条老命令 `dumpsys input | grep SurfaceOrientation`——
> 在 Android 13 / MIUI 这台设备的 dumpsys input 里**根本没有 `SurfaceOrientation` 字符串**，
> 所以 `m_mt_orientation` 恒为 0，`mt_xy` 走默认分支 `(x*xs, y*ys)`，把任务坐标 (970,161)
> 映射成 (14549,1932)，X=14549 又一次超出 fts_ts X max=8639，InputReader 静默 drop——和
> v2.0.0 同型事故，只是更深一层（scale 对了，rotation 错了）。`mt_read_orientation()` 改成
> 多级 fallback：1) `dumpsys window mCurrentRotation=ROTATION_<deg>` → SurfaceOrientation
> （最稳，跨版本都有）；2) `dumpsys input "Viewport INTERNAL: displayId=0" 行内 orientation=N`；
> 3) 旧 `SurfaceOrientation` 兼容；4) `dumpsys input` 里任意 `Orientation: [0-3]`。换装
> v2.0.2 即可（v2.0.1 已保留为 `MaaAdbControlUnit.dll.2.0.1.bak` 可回滚）。现场验证：手动
> 注入 case1 坐标 (6707,14549) → 进终端页 ✓。

> **v2.0.1（2026-09-07，热修复，未完整）**：修坐标链。v2.0.0 的 mt_xy 把 vtable 任务
> 坐标先 × wm override 再用 banner max_x 缩放，导致 panel X 值超出 fts_ts 原生
> X 轴 max=8639，InputReader 直接 drop 所有注入事件——MAA 日志可见反复点
> Terminal 按钮（exec_times 1→10）游戏纹丝不动。**改回 `Minitoucher::scale()`
> 同款公式**：mt_xy 直接吃 1280x720 任务坐标，xs=max_x/kOutW、ys=max_y/kOutH，
> orientation 由 InputDispatcher 自动旋转处理。**换装 v2.0.1 即可恢复触控**
> （v2.0.0 DLL 现场已存在 `MaaAdbControlUnit.dll.2.0.0.bak` 备份可回滚）。

> **v2.0.0（2026-09-07，已被 v2.0.1 热修复替换）**：首次在 DLL 内置 minitouch
> 后端（官方同款 `adb shell <minitouch> -i` 交互管道，免 root），事件序列与官方
> 逐事件一致，但坐标映射公式用错了 wm override 二次缩放，导致该设备所有点击
> 被 InputReader drop——见 v2.0.1 修复。**换装需先完全退出 MAA（DLL 被加载中
> 会锁定）。**

### 5.1 配套 wm size 脚本（现场自建，未入库）

`maa-fastcap-startup.bat`（开始挂机前跑一次）：
```bat
@echo off
adb connect 192.168.123.201:41235
adb -s 192.168.123.201:41235 shell wm size 1080x1920
```

`maa-fastcap-finish.bat`（结束还原物理分辨率）：
```bat
@echo off
adb -s 192.168.123.201:41235 shell wm size reset
```

---

## 6. 诊断

- **DLL 诊断日志**：`maa_fastcap.log`（与 dll 同目录）。connect 成功/失败、
  每次截图失败原因（connect 超时 / 无响应 / 坏包 / 竖屏帧）、通道自愈
  （`repairing screenshot channel`）都会写这里。
- **延迟统计**：MAA `debug/asst.log` 里有 `MaaFwAdbController::screencap |
  leave, N ms` 计时，跑 `python scripts/latency_stats.py` 出统计，换 DLL
  前后对比用 `seg_latency.py`。
- **通道健康检查**：
  ```
  adb -s <serial> shell pidof com.rayworks.droidcast.Main   # 应有 pid
  adb -s <serial> forward --list                            # 应有 tcp:53516
  ```

---

## 7. 版本演进（1.0.0 → 2.0.0）

| 版本 | 内容 | 结果 |
|---|---|---|
| 1.0.0 | DroidCast JPEG 截图 + minitouch 注入雏形 | 能出帧但连接逻辑不完整 |
| 1.1.0 | + adb connect 预连接；minitouch → adb input | 连接打通，卡到分辨率 |
| 1.2.0 | + wm override 解析 + 手写缩放 | 引入新 bug：只认横屏书写 override |
| 1.3.0 | 接受竖屏书写 override（1080x1920）；恒出 16:9 | 校验通过，卡到 push 资源 |
| 1.4.0 | **修复 RCDATA 资源查找**（FindResource 传自模块 HMODULE） | **全链路打通，真机可用** |
| 1.5.0 | **设备端 720p 降采样 + 恒输出 1280×720**；坐标按 override 换算 | 截图 med 178→112 ms（-37%） |
| 1.6.0 | 截图失败自动自愈（repair_channel）；防甩飞 motionevent 拖拽；start_app 解析 Activity | 修 3 个真机问题 |
| 1.6.2 | 横向翻页 0.8 收缩 + L 形刹车（复刻官方 extra_swipe） | 分队翻页第二页首项可识别 |
| 1.6.3 | 滑动弃 motionevent 分步拖拽 → `input swipe` 系统插值（时长 ×10 同 AdbController）；横向翻页保留 0.8 收缩 + 独立 `input swipe` 刹车 | 消除分步卡顿/过慢；分队翻页落地正常 |
| 1.6.4 | **对齐 minitouch 基准**：全链路 duration 原样下发（移除经典 ×10 与 0.8 收缩）；精确拖动恢复原始毫秒；防拖飞回归 minitouch 式 L 形刹车（仅横向翻页），翻页判定增加"起点在上部 3/4 区域"防误伤底部部署栏横拖 | 部署一次从 5.5~5.9 s 回到 ~1.3 s 正常节奏；部署成功率恢复 |
| 2.0.0 | **DLL 内置 minitouch 后端**（官方同款 `-i` 交互管道，免 root）：connect 推送内嵌 minitouch → `adb shell <path> -i` 子进程（stdin 写命令、stdout 读 banner，无 forward/无 su/无 pkill）；click/swipe/多指全部走官方逐事件序列（down w50 / 每步 move w2 / up w50、三次样条插值、extra_swipe wait150+100px 刹车、extra_sleep 排空）；坐标按官方 `scale()` 公式含方向旋转；启动/握手失败闩锁防重试风暴、进程掉线自愈；`adb shell input` 降为 agent 启动失败兜底 | 根除 `input swipe` 结构性 fling：选人界面翻页落位精确、不再露半身（待真机复验）；agent 不可用时行为与 1.6.4 一致 |

| 2.0.12 | **适配 MAA v6.23.5+ 新 `MaaFw` 插件槽**：同一 DLL 双导出（保留 `MaaAdbControlUnit*` 兼容旧版，新增 `MaaLinuxControlUnitGetVersion/Create/Destroy` 供新版 `MaaLinuxControlUnit.dll` 部署），`Create` 从 extras JSON 读取 `adb`/`address`，`press_esc` 的 Linux 键码 1 映射回 Android 111；`click/swipe/get_features` 原样沿用原实现（root minitouch + DroidCast 不变）。配套 `scripts/apply_gui_patch.py` + `build-gui-maafw.yml` 构建补丁版 GUI `MAA.dll` | 官方 v6.23.5 移除 `MaaAdbControlUnit.dll` 与 GUI 的 MaaFwAdb 项后仍可用原高速链路 |

每版的详细动机、根因证据链与改动说明见
`docs/MaaFastcap-vs-Official.md` 第 7 节。

---

## 8. 已知限制

- 仅支持 **arm64-v8a** Android 设备；截图通道依赖 DroidCast 能在该 ROM 上
  跑（小米/红米实测正常）。
- 需要 `wm size override` 保持 16:9（`1080x1920` 等）；纯竖屏书写方向也可，
  DLL 按 max/min 判 16:9。
- 触控 minitouch 后端**免 root**（`-i` 交互模式，shell 用户即可注入）；若
  设备/ROM 上 agent 起不来（如触摸屏输入子系统不兼容）会自动退回
  `adb shell input`（与 v1.6.4 行为一致，翻页仍有 L 形刹车兜底，但快滑
  fling 是 `input` 的固有限制，无法做到与官方 minitouch 完全一致）。
- 深度熄屏 + 无线 adb 断连后 MAA 无法唤醒设备（真机固有限制，建议插电 +
  开「充电时不休眠」）。
- 分辨率契约：若 MAA 上层要求的基准分辨率改变，需同步改 `kOutW/kOutH`
  （当前 1280×720）。
- minitouch 后端按单实例设计（固定远端路径 `/data/local/tmp/
  maa-fastcap-minitouch`）；同一设备同时跑两个 MAA 实例会互相抢 agent。

---

## License

MIT。DroidCast / minitouch 各自保留其上游许可证（Apache-2.0 / MIT），
`stb_image.h` 是公共领域。
