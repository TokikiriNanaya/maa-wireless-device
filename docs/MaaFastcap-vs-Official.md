# MaaFastcap 对比原版 MaaAdbControlUnit 详细文档

> 版本：MaaFastcap **2.0.0**（2026-09-07；DLL 内置 minitouch 触控后端——官方同款 `-i` 交互管道、免 root，根除 `input swipe` 结构性 fling；CI 已通过，待换装）
> 适用：MAA（MaaAssistantArknights）客户端 + Android 无线真机（Wi-Fi adb）
> 部署位置：替换 MAA 客户端根目录的 `MaaAdbControlUnit.dll`，GUI 触控方式选 **MaaFwAdb（实验功能）**

---

## 目录

1. [一句话概括](#1-一句话概括)
2. [背景：为什么要做这个东西](#2-背景为什么要做这个东西)
3. [原版机制回顾](#3-原版机制回顾)
4. [MaaFastcap 机制总览](#4-maafastcap-机制总览)
5. [逐项对比表](#5-逐项对比表)
6. [相比原版增加的 7 个关键能力](#6-相比原版增加的-7-个关键能力)
7. [版本演进史（1.0.0 → 2.0.0）](#7-版本演进史100--200)
8. [测试方法：如何证明它更快](#8-测试方法如何证明它更快)
9. [使用前提与已知限制](#9-使用前提与已知限制)
10. [部署、回滚与日常维护](#10-部署回滚与日常维护)

---

## 1. 一句话概括

MaaFastcap 是 MAA 官方 `MaaAdbControlUnit.dll`（闭源 ControllerUnit 插件）的**开源自研替代品**：把无线真机的截图链路从「`adb exec-out screencap | gzip` 每帧拉 4MB 无损帧」换成「DroidCast 常驻 HTTP JPEG 流 + 设备端 720p 降采样」；触控在 **v2.0.0 起默认走 DLL 内置的 minitouch 后端**（官方同款 `adb shell <minitouch> -i` 交互管道，免 root，事件序列与官方 minitouch 逐事件一致；agent 启动失败自动降级 `adb shell input swipe`）——实测单帧截图延迟从 **~700ms–1.1s 降到 ~112ms 中位**（高负载识别段 ~100ms），且**不需要改 MAA 本体、不需要手动安装任何 APK**。

---

## 2. 背景：为什么要做这个东西

用户场景：局域网无线真机（小米 / Redmi，arm64，Android 13，5GHz 满格信号）跑 MAA，嫌模拟器占内存，**必须用真机**。

原版在无线真机上的实测痛点：

| 现象 | 实测值 | 根因 |
|---|---|---|
| 连接/操作"卡" | 每帧 **~700ms–1.1s** | 无线通道每帧拉 `exec-out screencap` 全分辨率 PNG→gzip 约 4MB 数据 |
| 可用截图/触控方式少 | 仅有 MiniTouch / 自带方案 | MAA 本体对真机的适配通道有限，且官方方式对**无线**场景无专门优化（`adb lite` 只省了 spawn adb.exe 与 5037 中转的 ~30–80ms，对秒级链路帮助 <8%） |
| 纯链路并不慢 | 同一 5GHz 下文件传输 ~11MB/s | 瓶颈不在带宽而在「每帧 4MB 无损 + 每次 spawn adb + 串行往返」 |

结论：**瓶颈是截图格式与传输方式**，不是网络。方案定型为 DroidCast（设备端 JPEG 编码 + 720p 降采样，单帧百 ms 级）+ 低延迟触控，即本项目。

> PoC 阶段的备选评测：minicap 在 Android 13 无 root 下因 `libandroid::ui::Size` 符号改名无法链接（排除）；DroidCast 走隐藏 API 反射截图、`app_process` 免安装运行，实测 JPEG 全分辨率 150–300ms（通过）。

---

## 3. 原版机制回顾

MAA 通过「ControllerUnit DLL」插件机制接入自定义控制器（详见 MAA 源码
`src/MaaCore/Controller/MaaFwAdbController.{h,cpp}` 与 `MaaFwControlUnitInterface.h`）。
GUI 里触控方式选 **MaaFwAdb** 时，MAA Core 会加载客户端根目录的
`MaaAdbControlUnit.dll`，要求它导出 3 个 C 函数并实现一个约 19 个虚方法的 vtable。

原版（官方闭源 dll）在无线真机上的行为可归纳为：

1. **连接**：内部自行 `adb connect <host:port>`（MAA 上层不会替你预连接）。
2. **截图**：走 adb 官方 screencap 通道（无线下为 `exec-out screencap | gzip`），
   整帧 PNG 压缩后经 adb 回传，**每次往返拉约 4MB**。
3. **触控**：推送官方内置的 minitouch 二进制到 `/data/local/tmp`，通过
   `adb forward` + socket 注入触摸事件。
4. **分辨率**：不做特殊处理——`wm size` override 后输出 logical 帧（16:9），
   非 16:9 设备若不 override 则截图被 MAA 上层 `ControlScaleProxy` 拒绝
   （`Unsupported resolution`，要求严格 16:9）。
5. **部署形态**：官方客户端**自带**这份 dll 与配套 `opencv_world4_maa.dll`，
   用户升级 MAA 即被覆盖回官方版本。

> MAA 上层对 ControllerUnit 输出的截图**不做任何裁剪/缩放**，
> `m_screen_size` 直接等于 dll `screencap()` 返回 Mat 的尺寸——
> 因此「输出什么比例/什么延迟」完全由 dll 截图链路决定，这就是本项目的切入点。

---

## 4. MaaFastcap 机制总览

```
┌─ MAA 客户端（MAA.exe）───────────────────────────────┐
│  MaaFwAdbController ──加载──▶ MaaAdbControlUnit.dll  │   ← 唯一替换文件
│                                  │                    │
│   ┌──────────────────────────────┴───────────────┐   │
│   │  FastcapUnit（实现 MaaFwAdbControlUnitAPI）    │   │
│   │  · connect():                                 │   │
│   │      ensure_attached()   adb devices→adb connect│  │   ← 无线预连接
│   │      parse_wm_size()     读 Override 尺寸，验 16:9│  │
│   │      ensure_droidcast()  tcp 探测→push APK→启动→forward│  ← 常驻 HTTP 服务
│   │  · screencap():  DroidCast JPEG(720p 降采样, q85) → stb 解码 →      │
│   │                  RGB→BGR → 兜底缩放到 1280×720 横屏                 │  ← 每帧归一化
│   │  · click/swipe/touch: input tap/swipe（duration 原样下发，    │
│   │     同 minitouch 语义）/ motionevent 多指；                    │  ← 零真机组件
│   │     横向翻页自动 L 形刹车防拖飞                                │
│   │  · diag(): 全部关键步骤写 maa_fastcap.log             │
│   └──────────────────────────────────────────────┘   │
└──────────────────────────────────┬───────────────────┘
                                   │
                      adb（本地 adb.exe / adb lite）
                                   │
   ┌───────────────────────────────┴───────────────────┐
   │ 手机（/data/local/tmp/）                            │
   │  MaaFastcap-DroidCast.apk ← RCDATA 资源嵌入 DLL，   │
   │     connect 时自动 app_process 免安装启动            │
   │  DroidCast：MediaProjection 截帧 → JPEG →           │
   │     HTTP :53516（adb forward tcp:53516 到达 PC）    │
   └────────────────────────────────────────────────────┘
```

关键点：

- **DLL 内部资源嵌入**：DroidCast APK 以 **Win32 RCDATA** 资源嵌入 DLL
  （`src/resources.rc.in` → rc.exe 编译，资源 ID 101）。分发**只需要一个
  dll 文件**，运行到目标机才自动释放+推送+启动，用户无感知。
- **常驻服务复用**：`ensure_droidcast()` 先探测本地 `tcp:53516` 是否已
  应答，已存活则**跳过全部启动步骤**——MAA 反复连接/断线不会杀掉
  DroidCast 的 MediaProjection 会话，也就不必反复在手机上点"允许录屏"授权。
- **纯 Win32 无框架依赖**：Winsock + CreateProcess 自实现 adb spawn（带
  超时、无窗口、可超时强杀）；JPEG 解码用单头 `stb_image.h`；OpenCV 只
  依赖 `cv::Mat`（core），缩放与 RGB/BGR 通道交换全部手写——彻底绕开
  opencv imgproc 符号链接问题。

---

## 5. 逐项对比表

| 维度 | 原版 MaaAdbControlUnit（官方） | MaaFastcap 2.0.0 | 收益 |
|---|---|---|---|
| 截图链路 | `adb exec-out screencap \| gzip`（每次往返拉全屏 ~4MB 无损帧） | DroidCast 常驻 HTTP `GET /screenshot?format=jpeg&width=720&height=1280&quality=85`（**设备端降采样** JPEG，数百 KB/帧） | 数据量约 1/10，免去每次 spawn adb + 大流量往返 |
| 实测帧延迟（无线真机） | ~700ms–1.1s / 帧 | ~112ms 中位 / 帧（asst.log screencap 计时；高负载段 97–101ms） | **约 7–9× 加速** |
| 截图跟随 `wm size` | 是（screencap 抓 logical 帧） | DroidCast 抓 SurfaceFlinger 物理帧，**不**跟随 wm size；请求时直接要 **720p 降采样**，DLL 再兜底缩放到 1280×720 | 输出恒为 MAA 认可的 1280×720 16:9 横屏帧 |
| 截图输出比例 | 跟随设备/wm size，非 16:9 时被 MAA 拒 | **恒定 1280×720 横屏 16:9**（MAA 基准分辨率），竖屏帧主动拒绝并给提示 | 不依赖设备默认比例 |
| 触控链路 | 推送 minitouch 二进制 + 注入（官方现用 `<minitouch> -i` 交互模式；老式 TCP:1111 监听需 root + 触摸屏 event 匹配） | **DLL 内置 minitouch 后端**（v2.0.0 起）：RCDATA 内嵌官方同款二进制 → `adb shell <path> -i` 子进程（stdin 写命令、stdout 读 banner，免 root、免 forward）→ 逐事件复刻官方序列（click down/up、swipe 三次样条插值 + extra_swipe L 刹车、多指同流）；**agent 启动失败自动降级** `adb shell input tap/swipe` + `motionevent` | 与官方 `-i` 同一条交互链路，快滑不 fling、翻页落位精确；agent 不可用设备行为同 v1.6.4，不倒退 |
| 无线预连接 | 内部闭源实现 `adb connect` | 自实现 `ensure_attached()`：`adb devices` 查不到 `host:port` 时自动 `adb connect`（带 rc/输出日志） | 同一行为但**透明可查**（日志可见 `adb connect rc=0 out=...`） |
| 分辨率/坐标系 | 依赖用户按官方文档手工 `wm size`，且官方截图跟随 override | `connect()` 主动 `adb shell wm size` 解析 `Override size: WxH`，接受横/竖屏书写（`1920x1080`/`1080x1920`），校验宽高比 = 16/9（与 MAA ControlScaleProxy 同容差 1e-7），缺失时直接报错并给出可执行修复命令 | 配置错误在连接期即暴露，而不是卡在截图期 |
| 坐标系一致性 | — | 截图被压回 logical 16:9，`adb input` 坐标也是 logical → **点击坐标与图像坐标同一坐标系**，无偏移 | 消除 wm size override 下「图是物理坐标、点按是 logical 坐标」的错位 |
| 设备端服务管理 | 每次连接 push+启动 minitouch 等服务 | 快路径 tcp 探测存活则复用；需要时才 push/启动/`adb forward` | 重连快、MediaProjection 授权不反复弹 |
| 部署形态 | 官方客户端自带 | **单 DLL 自包含**（RCDATA 嵌入 APK，~4.2MB；官方版 ~760KB） | 拷一个文件即部署；官方升级覆盖后重拷即恢复 |
| 排错手段 | 黑盒 | `E:\MAA\Arknights\maa_fastcap.log`：时间戳 + 步骤化日志（wsa / attach / wm override / push / start / forward / tcp probe / uuid / connect OK），每一步失败有明确文案与修复建议 | 连接失败从"猜"变成"看日志第几行" |
| UUID | 内部实现 | `adb get-serialno`（带 fallback `fastcap-local`） | 与设备序列号一致 |
| 文本输入 | 私有注入 | `adb shell input text`（空格转 `%s`、引号转义） | 免额外组件 |
| 版本自述 | 官方版本号 | 导出 `MaaAdbControlUnitGetVersion()` 返回 `MaaFastcap-2.0.0`，asst.log 可见 | 现场确认装载的是哪一版 |
| 依赖 | 官方自带 | `opencv_world4_maa.dll`（复用 MAA 客户端现有文件，不新增） | 零新增运行时依赖 |
| 构建 | 官方闭源 | CMake + MSVC + GitHub Actions 远程 CI（x64，C++17） | 可复现、可审计、可自行改 |

---

## 6. 相比原版增加的 7 个关键能力

### 6.1 低延迟 JPEG 截图通道（核心收益）

原版无线链路每帧 = spawn adb → `exec-out screencap` → PNG 编码 → gzip →
回传 ~4MB。MaaFastcap 改为设备端 **DroidCast 常驻进程**（HTTP 服务），
PC 侧直接对 `127.0.0.1:53516` 发
`GET /screenshot?format=jpeg&width=720&height=1280&quality=85`，
**降采样在设备端完成**（竖屏书写 720×1280 → 横屏 1280×720 帧），绕开
adb 数据通道：

- 数据量：~4MB 无损 → 设备端 720p JPEG 数百 KB（quality 85 肉眼无可见损伤）
- 路径：每次 spawn adb 的开销消失；常驻 HTTP 连接每次仅一次 TCP 往返
- 实测（asst.log screencap 计时，同一无线真机 A/B）：v1.4.0 med 178ms →
  v1.5.0 起 med **112ms**，高负载连续识别段 97–101ms；p90 199ms、max 258ms
- v2.0.9 起截图改 **keep-alive 长连接**（不再每帧新建 TCP 连接）：探针实测
  forward 通道新连接 p50 93.6ms → 长连接 p50 71.2ms（省 ~22ms，即 adb 为每个
  host 侧新连接新开 device stream 的成本）。**真机已复验达标**（n=2438 帧）：
  screencap p50 105→**84ms**、帧间隔 p50 113→**86ms**、中位帧率 8.8→**11.6 FPS**、
  端到端 p50 ~127→**~100ms**
- v2.0.10 起 host 解码 stb_image → `cv::imdecode`（libjpeg-turbo，直接出 BGR，
  逐像素 R/B 交换循环整个消失）：C++ A/B 实测旧路径（stb+swap）20.1ms →
  新路径 5.4ms，**省 14.6ms/帧**。模板匹配决策等效性已用 191 个真模板验证
  （0 位置错位、0 阈值决策翻转、真实匹配分数差 ≤0.00003；仅解码器舍入差
  ≤3/255 @ 2.2% 采样点）。**真机已复验达标**（战斗阶段）：screencap p50
  83→**76ms**（p90 96→90、p99 110→103）、帧间隔 p50 86→**80ms**、中位帧率
  11.6→**12.3 FPS**；首次复验的 94ms 已由 v2.0.11 诊断版定案为会话级 http
  漂移（约 +25ms、所有阶段同步变慢），非解码回归
- v2.0.11 起截图通道带**分项相位计时**（常驻）：每 200 帧往 maa_fastcap.log
  打一行 `screencap phases n=… http p50/p90 … dec p50/p90 … bytes p50/p90 …`
  （滚动 512 样本窗口）。实测 http p50 63ms / dec p50≈0–5ms / bytes p50≈700KB
  → 700KB÷63ms≈11.1MB/s = adb forward 吞吐上限，**截图已纯传输 bound**。
  注意 dec 计时受 GetTickCount64 的 15.6ms 刻度量化：p50=0/p90=16 表示
  "多数解码 <8ms、少数跨过一个 tick"，勿读成"解码 16ms"

### 6.2 无线设备自动预连接（ensure_attached）

MAA 上层调用 ControllerUnit 时**不会预先 `adb connect`**。原版在闭源内部
处理；MaaFastcap 显式实现：serial 含 `:`（无线 host:port）且不在
`adb devices` 列表时，先执行 `adb connect <serial>` 并校验输出含
`connected`，成功后才继续后续命令——避免「设备不在线导致所有 `-s` 命令
~90ms 秒败」的经典假连接失败。

### 6.3 16:9 分辨率归一化（wm size override 感知）

这是本项目区别于原版最有价值的机制层设计，解决一个隐蔽的不一致：

- MAA 上层 `ControlScaleProxy` **只接受严格 16:9 横屏**截图（容差 1e-7）
- 官方截图链路抓 logical 帧，会跟随 `wm size` → 官方文档要求非 16:9 手机
  先 `wm size 1080x1920`（竖屏书写，游戏横屏后即 16:9）
- **DroidCast 走 MediaProjection 抓 SurfaceFlinger 物理帧，不跟随 wm size**
  （本机实测 override 后仍输出 2400×1080 物理拉伸帧）

MaaFastcap 的处理（v1.5.0 起）：

1. `connect()` 时解析 `adb shell wm size` 的 `Override size:` 行，
   把 `WxH` **归一化为 (wide, tall)**，接受横屏书写 `1920x1080` 与竖屏书写
   `1080x1920` 两种形式（仅校验 `max/min == 16/9`）
2. 截图请求直接向 DroidCast 要 **720p 帧**（`width=720&height=1280` 竖屏书写，
   返回横屏 1280×720）；个别忽略参数的 DroidCast 版本返回原生帧时，
   `screencap()` 再兜底缩放到 1280×720
3. 结果：MAA 收到恒为 **1280×720 16:9 横屏帧**（MAA 基准分辨率，不吃
   上层缩放惩罚）；触控坐标按 `override/1280` 换算 → 点击与图像坐标系一致，
   `adb input` 点按不偏移

> 竖屏帧（h>w）会显式拒绝并写日志提示"请横屏/进入游戏横屏画面"——
> 与官方通道行为一致（官方 screencap 出 9:16 同样会被 ControlScaleProxy 拒），
> 只是提示更友好。

### 6.4 触控：minitouch 后端（v2.0.0 起，主，`-i` 交互模式免 root）+ adb shell input（兜底）

1.1.0–1.6.4 的历史（第 7 节）里触控走系统 `input` 命令：1.1.0 曾试
minitouch 失败（当时该 ROM 输入子系统与老式拉起方式不兼容），代价是
结构性死结——`input swipe` 一条 gesture = 匀速移动 + 到点立刻抬手，**无法在
抬手前表达"按住不动 / 低速收尾"**，快滑必被 Android 判成 fling（真机现象：
选人界面翻页落位不准、右侧干员只露一半，官方 minitouch 不会出现）。

v2.0.0 换用**官方现行的拉起方式**并真机验证通过：官方 MAA 早已不用
TCP:1111 监听（config.json `callMinitouch` 模板是 **`<minitouch> -i`**，经
adb shell 交互管道收发）。真机彩排确认两点关键事实：`-i` 模式稳定且
**无需 root**（该 ROM 的 shell 用户在 uhid 组，可开 `/dev/uinput` 注入），
而 TCP 监听模式首实例能绑、重启后卡死不再绑定。故 DLL 采用 `-i` 交互子
进程方案，事件序列与官方逐事件一致：

| 环节 | v2.0.0 实现 |
|---|---|
| 拉起 | `connect()` 推送 RCDATA 内嵌 minitouch（与官方同尺寸同版本，arm64-v8a）到 `/data/local/tmp` → `chmod 700`（文件属主即 shell 用户，免 root）→ `CreateProcess` 起 `adb shell <path> -i`（stdin 写命令、stdout 读 banner，stderr 合并便于诊断）；**无 su、无 adb forward、无设备端 pkill**——agent 生命周期绑定 DLL 持有的子进程。启动/握手失败**闩锁**（不逐次重推），进程死亡/stdin 写失败自动解闩重启（自愈） |
| `click(x,y)` | `down(w50)` + `up(w50)` + 宿主排空 100ms——官方 click 原样 |
| `swipe(x1,y1,x2,y2,d)` | `down(w50)` → 2ms 步长三次样条插值 move（每步报文自带 `w 2`，设备端真实控速，200ms 就是 200ms）→ 收尾 move 精确落终点 → `up(w50)`；duration 原样下发（≤0 → 200，同官方默认）。**横向翻页**（\|dx\|>2\|dy\|、≥2/5 屏宽、起点在上部 3/4 屏）追加官方 extra_swipe：`wait(150)` 停留 + 沿 `-y` 100 display px/200ms L 刹车再抬手 |
| `touch_down/move/up` | 同流多指（contact 编号），wait=0 由 MAA core 控速 |
| 坐标 | 720p 任务坐标 → ×(override/720p) 到设备逻辑分辨率 → 按官方 `scale()` 公式（banner max 大者作 X + SurfaceOrientation 旋转）映射触控面板 |
| 降级 | agent 启动失败 / 握手失败 → 自动走 `adb shell input`（tap/swipe/motionevent，语义同 v1.6.4，翻页仍用独立 `input swipe` L 刹车兜底） |

换来：**与官方二进制同一条事件流**（抬手前速度已归零 → 判不出 fling，翻页
落位与官方一致），且对设备零要求（免 root、免架构/输入子系统匹配）；agent
不可用时自动退回 1.6.4 行为，不倒退。

### 6.5 单文件自包含分发（RCDATA 资源嵌入）

早期方案是把 APK 以 C 源码 hex 数组形式嵌入（25MB 编译物），后改为
Win32 **RCDATA 资源**（`resources.rc.in` + `FindResourceA` + 临时文件 +
`adb push`），最终分发物只有 `MaaAdbControlUnit.dll`（内含约 4MB APK）。
配套还解决了 DLL 资源查找的经典坑（见 6.7）。

### 6.6 步骤化诊断日志（maa_fastcap.log）

原版是黑盒：连接失败只能看 MAA 侧笼统报错。MaaFastcap 把 connect 全流程
拆成可独立判定的步骤，每步失败写 `maa_fastcap.log`（时间戳 + 文案 +
修复建议）：

```
[1234567] adb connect rc=0 out=connected to 192.168.123.201:41235
[1234999] wm size override: 1080x1920
[1236001] connect OK, serial=192.168.123.201:41235 out=1280x720 scale=1.5 sdk=33
```

### 6.7 踩坑经验内建（防再犯）

最终可用版本前经历 4 个正式版本，每个 bug 都已内建防护：

| 版本 | Bug | 防护 |
|---|---|---|
| 1.1.0 | connect 没先 adb connect | `ensure_attached()` |
| 1.2.0 | 只认横屏书写 override | `parse_wm_size_override()` 归一化 max/min |
| 1.3.0 | 竖屏帧被传给 MAA | screencap 恒输出横屏 16:9，竖屏帧拒绝+提示 |
| 1.4.0 | `FindResourceA(nullptr)` 查的是 **MAA.exe** 资源（经典 DLL 资源坑），RCDATA 永远找不到 | `self_module()`：用本翻译单元自由函数地址 + `GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS` 解析自身 HMODULE，全部资源 API 传 hSelf |
| 1.5.0 | DroidCast 忽略 wm size、物理帧过大会拖慢单帧 | URL 请求设备端 720p 降采样 + 兜底缩放 1280×720 |
| 1.6.0 | 挂机后 DroidCast 被系统回收 → 截图永久失败且静默 | `repair_channel()` 自愈 + 失败原因全路径写日志 |
| 1.6.2 | MAA 任务 `extra_swipe=1` 被 MaaFwAdbController 丢弃 → 翻页拖飞 | 横向翻页自动 0.8 收缩 + L 形刹车 |
| 1.6.3 | motionevent 分步拖拽每步 spawn `input` 进程 → 真机一卡一卡且偏慢 | 弃分步回归 `input swipe` 系统插值；时长 ×10 同源码；横向翻页保留 0.8 收缩 + 独立 `input swipe` 刹车 |
| 1.6.4 | ×10 误套到 MaaFw 全链路 → 部署拖动 5.5~5.9s、偶发部署不上 | 全面对齐 minitouch 基准：duration 原样下发（移除 ×10 与 0.8 收缩）；防拖飞回归 L 形刹车（仅横向翻页），翻页判定加"起点上部 3/4 屏"防误伤部署栏横拖 |
| 2.0.0 | `input swipe` 结构性 fling（快滑到点即抬、两次独立手势唤醒列表惯性）→ 选人翻页露半身/落位不准 | 主触控改为 DLL 内置 **minitouch 后端**（官方 `-i` 交互模式）：官方逐事件序列 + extra_swipe 在抬手前完成；免 root、闩锁/自愈齐全，agent 不可用自动降级不倒退 |

另外构建期绕开的坑（已固化在脚本/代码里）：opencv import lib 缺
`imgproc`（cvtColor/resize）符号 → 手写最近邻缩放 + RGB↔BGR 交换，
仅依赖 `cv::Mat`；`FindResourceW` 与 ANSI `RT_RCDATA` 类型不匹配 →
统一 `FindResourceA`；导出函数必须在匿名 namespace 之外（否则 internal
linkage 无法 GetProcAddress）。

---

## 7. 版本演进史（1.0.0 → 2.0.0）

| 版本 | 内容 | 结果 |
|---|---|---|
| 1.0.0 | 首个 ControllerUnit 雏形：DroidCast JPEG 截图 + minitouch 注入（hex 数组嵌入时代） | 能出帧但连接逻辑不完整 |
| 1.1.0 | + `adb connect` 预连接（根因：无线设备不在线秒败）；触控 minitouch → `adb input`（根因：该 ROM 不认 minitouch）；截图 URL 去掉硬编码 1080×1920 | 连接打通，卡到分辨率 |
| 1.2.0 | + wm override 解析 + 每帧非等比缩放到 logical 16:9；构建期弃 imgproc 改手写缩放 | 引入新 bug：只认横屏书写 override |
| 1.3.0 | 修复 override 书写方向（接受 `1080x1920` 竖屏书写）；screencap 恒输出横屏 16:9、拒竖屏帧 | 进步：校验通过，卡到 push |
| 1.4.0 | **修复 RCDATA 资源查找**（FindResource 传自模块 HMODULE） | **全链路打通，真机实测可用** |
| 1.5.0 | DroidCast **设备端 720p 降采样**（URL width=720&height=1280），screencap 输出固定 1280x720；触控坐标 ×(override/720p) 换算 | 延迟中位数 ~178ms → **~112ms**（高负载段 ~100ms） |
| 1.6.0 | 见下方「1.6.0 变更」 | 修复截图通道坏死不恢复 / 滑动甩飞 / 打开客户端必败 |
| 1.6.2 | 见下方「1.6.2 变更」 | 修复横向翻页过头（分队第二页项半出屏/拖飞） |
| 1.6.3 | 见下方「1.6.3 变更」 | 消除分步拖拽卡顿/过慢，速度对齐源码；分队翻页落地正常（真机复验通过） |
| 1.6.4 | 见下方「1.6.4 变更」 | 部署拖动回归 ~1.3s 正常节奏、成功率恢复 |
| 2.0.0 | 见下方「2.0.0 变更」 | minitouch 后端落地（`-i` 免 root）：选人翻页不再甩头/露半身（待真机复验）；agent 不可用设备行为不变 |

### 1.6.0 变更（2026-09-06，真机三问题修复）

1. **截图通道自愈 + 失败可视化**
   - 根因：手机长时间挂机（熄屏/网络波动）后 DroidCast 进程被系统回收、`adb forward` 失效；
     MAA 任务层只重试任务、从不重建控制单元通道 → 截图永久失败（每帧 6s 超时 ×2 直到手动干预）。
   - 改：`screencap` 失败即触发 `repair_channel()`——`pkill` 残留 DroidCast → 重 push 内置 APK →
     重启 → `adb forward --remove` 后重建 → 再试一次；10s 限流防抖。connect 超时 3s→1s，
     失败不再静默：connect/send/recv/坏包/竖屏全部写 `maa_fastcap.log`。
2. **滑动防甩飞（`adb input swipe` → motionevent 分步拖拽）**
   - 根因：`input swipe` 抬手速度高，可滚动列表惯性甩到尽头，MAA 无法停在列表中间。
   - 改：Android 12+（sdk≥31，connect 时读 `ro.build.version.sdk`）用单条 `adb shell` 内
     `motionevent DOWN → 每步 ≤36px 的 MOVE（设备端 sleep 分拍）→ 抬手前驻留 45ms` 的精确拖拽，
     等效手指慢拖、无惯性；旧系统退回 `input swipe` 并强制时长下限 300ms。
     （⚠️ v1.6.3 起此分步机制已废弃——见下方「1.6.3 变更」。）
3. **打开客户端失败修复（start_app 裸包名）**
   - 根因：MAA 的 `MaaFwAdbController::start_game` 只传**包名**（如
     `com.hypergryph.arknights`），v1.5 直接 `am start -n <包名>` → 设备必抛
     `Bad component name`，**每次 开始唤醒 → 打开客户端 都失败**（0.67s 即报错）。
   - 改：无 `/` 时先用 `cmd package resolve-activity --brief` 解析 launcher Activity
     （实测得 `com.hypergryph.arknights/com.u8.sdk.U8UnityContext`）再 `am start -n`，
     解析失败兜底 `monkey -p <pkg> 1`。

### 1.6.2 变更（2026-09-06，补 extra 刹车）

- 根因：唯一依赖"额外滑动"防拖飞的 MAA 任务正是**肉鸽分队翻页**
  `Roguelike@SquadSlowlySwipeToTheRight`（`specialParams=[200,1,3,0]`，下标 1 即
  `extra_swipe=true`）。官方实现（`AdbController.cpp` + `MaaFwAndroidNativeController.cpp`）：
  主滑动 0.8 倍横向距离 + 结束后沿 `-y` 追加 100px 短程"刹车"滑动（L 形）再抬手，
  抵消列表惯性。而 `MaaFwAdbController::swipe` 把 `extra_swipe` 标记为
  `[[maybe_unused]]` 直接丢弃，GUI 也如实标注"MaaFwAdb 不支持额外滑动"。
- 改：DLL `swipe()` 对**横向翻页型**滑动（|dx|>2|dy| 且 ≥2/5 屏宽——全库唯一
  extra 任务 dx=-1160/dy=0 正是此形）自动复刻官方配方：
  ① 横向距离 ×0.8（同 `adbSwipeXDistanceMultiplier`）；
  ② motionevent 慢拖到终点后，MOVE 沿 `-y` 回拉 100px（按 override 高换算）再 UP。
  纵向滚动与精确拖拽保持 1:1，不受影响（对应官方 Point 版 swipe 不修正的语义）。
  （⚠️ v1.6.3 起刹车改由第二条 `input swipe` 执行，分步慢拖废弃——见下。）

### 1.6.3 变更（2026-09-06，滑动执行回归源码节奏）

- 背景：1.6.0/1.6.2 的 motionevent 分步拖拽虽然能防甩飞，但每一步都是一次
  独立的 `input` 进程 spawn——真机上拖动**一卡一卡**，且整段手势总时长被拉长
  （名义 200ms 的翻页任务实际 ~1.5s+，远慢于源码意图）。
- 既然 1.6.2 已复刻官方 extra_swipe（L 形刹车），防拖飞不再依赖"刻意慢拖"，
  回归与源码一致的执行方式：
  ① 主滑动 = **单条 `input swipe`**（系统插值，顺滑不卡）。时长严格对齐
     `AdbController::swipe`：`duration × adbSwipeDurationMultiplier(10)`——
     200ms 翻页任务即 ~2s 刻意慢拖（抬手速度≈0，天然不甩飞）；duration≤0
     时省略时长参数，用 `input swipe` 内置节奏。
  ② 横向翻页（\|dx\|>2\|dy\| 且 ≥2/5 屏宽）保留 0.8 收缩；刹车改为主滑动后
     **第二条 `input swipe`**（x2,y2 → x2, y2−100·scale，200ms），与上游
     `AdbController::swipe` 的 extra 分支（独立命令）同构。
  ③ 移除 `kSwipeStepPx / kSwipeStepDelayMs / kSwipeDwellMs / kSwipeFallbackMinMs`
     与 Android 版本分支（`input swipe` 全版本可用）。
- 结果：拖动顺滑、速度与经典 ADB 后端一致；分队翻页第二页定位真机复验通过。
  （⚠️ 该版把 ×10 套到全部带时长滑动上——见下方「1.6.4 变更」，此为回归源。）

### 1.6.4 变更（2026-09-06，全面对齐 minitouch 基准：时长恢复原始节奏）

- **回归现场**：真机跑图时"拖角色部署很慢、有时部署不上"。
  asst.log 实证：换 1.6.3 后单次 `BattleHelper::deploy_oper` 耗时 **5.5~5.9s**
  （minitouch 节奏 ~1.3s）。
- **根因（源码对比）**：
  1. 权威基准 = **minitouch**（`src/MaaCore/Controller/MinitouchController.cpp`）：
     `minitouch_move(..., duration ? duration : 200)`——任务 duration **原样执行，
     从不乘倍率**；防拖飞靠"到位后 L 形刹车"而不是慢拖（官方参数
     `minitouchSwipeExtraEndDelay=150` / `minitouchExtraSwipeDist=100` /
     `minitouchExtraSwipeDuration=200`，见 `resource/config.json → options`）。
  2. ×10（`adbSwipeDurationMultiplier=10`）与 0.8 X 收缩只属于**经典
     AdbController**（`AdbController.cpp:500` + `ControlScaleProxy` 对
     `ControllerType::Adb` 的补偿），是 adb-input 旧后端专用，不是本 unit
     链路的参考行为。1.6.3 误把它当基准套到全链路：
     `BattleSwipeOper`（`resource/tasks/tasks.json`）主拖动 300~450ms（最短
     300ms）×10 → **3~4.5s**，朝向滑动 150ms ×10 → 1.5s，加上 sleep 与识别
     即 5.7s±。超慢拖动让游戏端偶发放置失败。
- **改（`MaaFastcap.cpp` `swipe()`）**：
  ① **全链路 duration 原样下发**（移除 ×10 与 0.8 收缩）——部署/朝向/滚动
     恢复 minitouch 语义，一次部署回到 ~1.3s；
  ② 防拖飞回归 **minitouch 式 L 形刹车**：对横向翻页（肉鸽分队翻页这类唯一
     需要防拖飞的页面，|dx|>2|dy|、|dx|≥2/5 屏宽）主滑动后追加一条
     `input swipe` 沿 `-y` 补 100px（200ms），等价官方 `extra_swipe`；
  ③ 翻页判定在原有形态约束外**增加起点须在上部 3/4 屏**
     （`Y1 ≤ dev_h×3/4`）——部署栏（y≈590+，dev y≈885+）横拖干员到远端
     格子不会被误判成翻页。
- 结果：部署拖动恢复 minitouch 节奏与成功率；横向翻页防拖飞行为（L 刹车）
  保留，落位需真机复验（翻页从慢拖变为快速+L 刹车）。

### 2.0.0 变更（2026-09-07，DLL 内置 minitouch 触控后端）

- **回归现场**：v1.6.4 换装后选人界面翻页"右侧干员只露左半、翻页落位甩过头"
  （官方 minitouch 无此问题）。用户强调"只看 minitouch" + "我有 root"。
- **根因（源码对比，`MinitouchController.cpp` 唯一基准）**：
  1. 距离一致：官方 1920×1080 display 上 1160px 翻页 ≈ 我们 dev 空间同距离
     （数值推导验证过），问题不在距离；
  2. 抬手速度：官方 minitouch 全程单流不抬手——快滑到位 → `wait(150)`
     停留（`minitouchSwipeExtraEndDelay`）→ 沿 `-y` 100px/200ms 刹车
     （`minitouchExtraSwipeDist/Duration`）→ 水平速度归零后才 `up()`，
     Android 判不出 fling；
  3. `input swipe` 结构性做不到：一条 gesture 到点即抬（速度不归零），
     1.6.3/1.6.4 即使补第二条"刹车 input swipe"仍是**两次独立抬手手势**，
     列表惯性已被唤醒——这是 v1.6.x 全部翻页瑕疵的共同根源。
- **改（`MaaFastcap.cpp`）**：
  ① 协议层：`mt_send/mt_down/mt_move/mt_up/mt_wait`——每包复刻官方
     `down_cmd/move_cmd/up_cmd`（`d/m/u…\nc\nw <ms>`，click w50 / move w2 /
     up w50），wait 累计宿主侧 `extra_sleep` 排空；
  ② `click` = down+up（官方无中间 wait）；`swipe` = down → 2ms 步三次样条
     move（与 `interpolate_swipe` 同迭代）→ 精确落点 → [横向翻页：wait150 +
     -y 100px/200ms 刹车] → up；多指 touch_down/move/up 走同流（wait=0）；
  ③ 部署（**真机彩排后定稿**）：初版按 TCP:1111 监听实现（su+nohup+adb
     forward），换装前彩排发现该模式首实例能绑、重启后卡死不再绑定；而官方
     现行的 `callMinitouch` 是 **`<minitouch> -i`** stdin 交互模式——彩排验证
     `-i` 稳定且**无需 root**（该 ROM shell 用户在 uhid 组，可开 /dev/uinput
     注入；官方因此早已弃 TCP 走 `-i`）。定稿：push 内嵌二进制 → chmod（属主
     即 shell 用户）→ `CreateProcess` 起 `adb shell <path> -i`，stdin 写命令、
     stdout 读 banner；**无 su / 无 forward / 无 pkill**，agent 生命周期绑定
     DLL 持有的子进程；
  ④ 坐标：720p → override(display) → 官方 `scale()` 公式旋转到触控面板；
     方向 `dumpsys input | grep SurfaceOrientation`（官方同模板；本机该字段
     为空 → 保持 orientation=0 的 identity 映射，与官方读空行为一致）；
  ⑤ 闩锁+自愈：启动/握手硬失败闩锁防重试风暴；进程死亡/stdin 写失败解闩
     自动重启；`adb shell input` 降为 agent 不可用兜底（行为=1.6.4，不倒退）。
- 结果：与官方二进制同事件流（同 `-i` 交互链路），翻页 L 刹车在抬手前完成
  → 落位与官方一致（真机复验待换装后）。CI（MSVC, windows-2022）通过，
  产物 `dist_v200/`。

当前部署现场：`E:\MAA\Arknights\MaaAdbControlUnit.dll`（现场当前为 1.6.4；
**v2.0.0 已入库、CI 通过、`dist_v200/` 就绪，等 MAA 完全退出后换装**）
+ 备份链 `.official.bak` / `.1.0.0.bak` / … / `.1.6.4.bak`，
配 `maa-fastcap-startup.bat` / `maa-fastcap-finish.bat`。

---

## 8. 测试方法：如何证明它更快

在目标无线真机上做 A/B（同一 MAA 客户端、同一任务）：

1. **原版**：还原官方 dll → 连接 → 观察 `debug/asst.log` 相邻两次
   `screencap` 时间戳差（无线真机约 700ms–1.1s）。
2. **MaaFastcap**：装上本项目 dll → 同任务同关卡 → 同法测帧间隔
   （v1.6.x 实测中位 ~112ms；换装前后对比可直接跑
   `scripts/seg_latency.py`，按换装时刻自动切分统计）。
3. 可选细测：对 `tcp:53516` 直接发 HTTP 请求计时
   （`GET /screenshot?format=jpeg&width=720&height=1280&quality=85`，空闲态
   约百 ms 级；注意 Windows curl 可能走系统代理 `127.0.0.1:6657` 造成
   0 字节假象，DLL 内部是自写 socket 不受影响——验证时用 `--noproxy '*'`
   或 Python socket，见 `scripts/probe_720p.py`）。

---

## 9. 使用前提与已知限制

**必须满足（否则 connect 直接拒绝并写日志）：**

1. 设备为 **arm64-v8a** Android（本项目唯一验证过的 ABI；x86 模拟器不需要
   本方案）
2. 已设置 16:9 override：`adb shell wm size 1080x1920`（或任意宽高比 16:9
   的 override；官方文档同款命令）
3. 连接时手机处于**横屏 / 游戏横屏界面**（screencap 拒绝竖屏帧，
   与官方行为一致）
4. 截图服务授权：首次启动 DroidCast 时手机可能弹 MediaProjection
   授权框，需点一次"允许"（之后重连因快路径复用不会反复弹）

**已知限制：**

- 每帧 JPEG 软解（stb_image）+ 手写缩放，占用少量 CPU；已够 MAA 全分辨率
  模板匹配/OCR 使用
- minitouch 后端**免 root**（官方 `-i` 交互模式，shell 用户可注入）；若设备/
  ROM 上 agent 起不来（触摸屏输入子系统不兼容等）自动降级 `adb shell
  input`（行为同 v1.6.4，翻页有 L 刹车兜底，但快滑 fling 是 `input` 固有限制，
  达不到与官方完全一致）；minitouch 后端按单实例设计（固定远端路径
  `/data/local/tmp/maa-fastcap-minitouch`），同设备双 MAA 实例会互抢 agent
- `wm size` override 期间手机 UI 为拉伸状态，**日常使用前应 reset**
  （`adb shell wm size reset`），官方文档同样警告 override 有触控错位/
  锁屏密码无法解锁等风险
- 依赖 DroidCast（rayworks，Apache-2.0）对目标 ROM 的兼容性；个别厂商
  ROM 不可用时可换同名 APK 重编

---

## 10. 部署、回滚与日常维护

```bat
:: 部署（首次自动备份官方版为 .official.bak）
Copy-Item dist\MaaAdbControlUnit.dll E:\MAA\Arknights\MaaAdbControlUnit.dll -Force

:: 使用前后（建议挂 MAA 开始前/结束后脚本）
maa-fastcap-startup.bat   :: adb -s <serial> shell wm size 1080x1920
maa-fastcap-finish.bat    :: adb -s <serial> shell wm size reset

:: 回滚官方
Copy-Item E:\MAA\Arknights\MaaAdbControlUnit.dll.official.bak E:\MAA\Arknights\MaaAdbControlUnit.dll -Force

:: 升级 MAA 后重装（官方 dll 会被覆盖，重拷即可；备份链仍保留）
```

排错入口：`E:\MAA\Arknights\maa_fastcap.log`（连接/服务生命周期）+
`E:\MAA\Arknights\debug\asst.log`（MAA 侧识别/任务）。

---

## 附：源码关键位置速查

| 关注点 | 文件/符号 |
|---|---|
| 版本导出 | `MaaAdbControlUnitGetVersion()` → `MaaFastcap-2.0.0` |
| connect 流程 | `FastcapUnit::connect()`（ensure_attached → parse_wm_size_override → read_sdk → probe_root(仅诊断) → ensure_droidcast → mt_ensure → request_uuid） |
| 无线预连接 | `ensure_attached()` |
| wm override 解析 | `parse_wm_size_override()` |
| 服务生命周期 | `ensure_droidcast()`（tcp 快路径 → push/start/forward → 轮询 53516） |
| JPEG 拉取 | `http_screenshot()`（`GET /screenshot?format=jpeg&width=720&height=1280&quality=85`，FFD8 校验 + 一次重试 + 失败原因日志） |
| 帧归一化 | `screencap()`（拒竖屏帧 → 1280×720 兜底缩放/等大直通 → RGB→BGR）；失败自动 `repair_channel()`（10s 限流） |
| 触控 | `click/swipe/touch_down/move/up/click_key/input_text`：minitouch 后端优先（`mt_ensure` → `mt_click_dev/mt_swipe_dev`，报文内嵌 w 停顿、extra_sleep 排空、官方 scale 坐标），失败降级 `adb shell input …`（swipe 为 `input swipe` + 横向翻页追加 L 刹车 `input swipe`） |
| minitouch 生命周期 | `probe_root()`（仅诊断） / `mt_start_agent()`（push+chmod+CreateProcess `adb shell <path> -i`，stdin/stdout 管道） / `mt_handshake()`（stdout banner，大者作 X） / `mt_read_orientation()`（dumpsys input） / `mt_alive()`+`mt_consume_stdout()`（进程存活/管道防堵） / `mt_ensure()`（闩锁+自愈） / `mt_close()`（关 stdin→EOF→回收进程） |
| 资源嵌入 | `push_resource()`（`self_module()` + `FindResourceA` RCDATA 101=DroidCast APK / 102=minitouch） |
| DLL 自引用 HMODULE | `self_module()`（自由函数地址 + `GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS`） |
| adb spawn | `spawn_capture()`（CreateProcess + pipe + 超时强杀） |
| 诊断 | `diag()` → `maa_fastcap.log` |

*本文档与源码同步维护于 maa-fastcap 仓库（README 已于 v2.0.0 同步）。*
