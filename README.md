# MaaFastcap — MAA 低延迟真机 ControllerUnit DLL

把 MAA 在无线真机上的截图从"`adb shell screencap`（每帧 ~1 秒）"换成
**DroidCast HTTP JPEG + 设备端 720p 降采样**，实测单帧截图中位 ~110 ms；
触控走 **`adb shell input swipe`**，滑动时长严格对齐 MAA 权威触控基准
**minitouch**（duration 原样下发、不乘倍率），防拖飞用 L 形刹车。

不是改 MAA 本体，而是替换 MAA 客户端根目录的 `MaaAdbControlUnit.dll`——
MAA 的 Core 会按名加载它（GUI 里选 **MaaFwAdb（实验功能）**）。这是最小侵入
面的扩展点：升级 MAA 被官方 dll 覆盖后，重新拷一次即可，备份链完整可回滚。

**设备端服务（DroidCast APK）以 Win32 RCDATA 资源嵌入 DLL 内部**，只拷一个
dll 过去即可，DLL 负责推送、启动、维护通道，不需要手动 push APK。

---

## 1. 实测对比（5 GHz 满格，无线真机 Redmi K40，Android 13）

| | MAA 官方默认 | MaaFastcap（v1.6.x） |
|---|---|---|
| 截图链路 | `adb shell screencap` 全帧 | DroidCast 常驻 HTTP，`width=720&height=1280&quality=85` 设备端降采样 |
| 输出给 MAA | 物理分辨率原帧 | **恒 1280×720 横屏 BGR**（与 MAA 基准分辨率一致，不触发缩放惩罚） |
| 触控链路 | minitouch socket | `adb shell input swipe`（duration 原样下发，同 minitouch 语义）；横向翻页 +L 形刹车防拖飞 |
| 实测中位 | ~1000 ms / 帧 | **~112 ms / 帧**（高负载连续识别段 97–101 ms） |
| 断线恢复 | 无（永久卡死） | 截图失败自动重建 DroidCast + forward（10 s 限流自愈） |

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

### 2.2 触控链路

- 主滑动 = **单条 `adb shell input swipe`**（系统插值，天然顺滑不卡顿）。
  时长语义对齐 MAA 权威触控基准 **minitouch**（`MinitouchController.cpp`）：
  duration **原样下发**（不乘任何倍率；≤0 省略时长参数用 `input swipe`
  内置节奏）。精确拖动（战斗部署干员 300–450 ms、调整朝向 150 ms、各类
  滚动）保持作者设定的毫秒节奏——v1.6.3 曾把经典 AdbController 的 ×10
  误套到 unit 链路，导致部署一次被拖到 5.5 s+ 且偶发放不上去，1.6.4 修正。
- **防拖飞 = minitouch 式 L 形刹车**（复刻官方 extra_swipe）：minitouch 的
  防惯性机制不是慢拖，而是快速到位后沿 `-y` 补一段短程刹车（官方参数
  `minitouchExtraSwipeDist=100` / `minitouchExtraSwipeDuration=200`）。
  `MaaFwAdbController` 官方实现把 extra_swipe 字段直接丢弃，所以由 DLL 对
  **横向翻页型**滑动（|dx| > 2|dy|、≥ 2/5 屏宽、且起点在画面上部 3/4 区域，
  如肉鸽分队翻页）在主滑动后追加一条 `input swipe` 沿 `-y` 补 100 px 刹车。
  起点限高是为了让底部部署栏里横拖干员的动作不被误判成翻页。纵向滚动与
  精确拖拽保持 1:1、不套刹车。
- 早期版本（1.6.0–1.6.2）曾用 `motionevent` 分步慢拖防甩飞——已弃用：
  分步要逐条 spawn `input` 进程，真机上拖动一卡一卡且总时长被拉长；L 形
  刹车就位后回归 `input swipe` 顺滑执行即可。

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
│   └── resources.rc.in       ← RCDATA 模板（嵌入 DroidCast APK）
├── externals/
│   ├── opencv_world4_maa.dll ← 从 MAA 客户端根目录拷入（~13 MB，CI 链接用）
│   ├── DroidCast-debug-1.3.0.apk  ← 嵌入（打包后用户不必感知）
│   └── minitouch (arm64-v8a)      ← 仍嵌入但代码已不使用（该 ROM 不识别）
├── scripts/
│   ├── install_opencv.ps1    ← 一次：拉 opencv 4.x headers（并合成 opencv_modules.hpp）
│   ├── build_import_lib.ps1  ← 从客户端 opencv_world4_maa.dll 生成 .lib
│   ├── build_local.ps1       ← 本地构建（需要 VS + C++ 桌面工作负载）
│   ├── install.ps1           ← 部署 DLL 到客户端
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
MaaAdbControlUnit.dll            ← v1.6.3（当前，已装）
MaaAdbControlUnit.dll.official.bak   ← 官方原版
MaaAdbControlUnit.dll.1.5.0.bak  ← 各历史版本备份链（1.0.0~1.6.0）
```

回滚：改回对应 `.bak` 文件名即可。

> 现场主 DLL 现为 **v1.6.3**（22:33 已换装），但其部署滑动时长被 ×10 拉满，
> 实战出现"拖角色部署慢、偶发部署不上"（asst.log 中单次 deploy_oper 5.5~5.9 s）。
> **v1.6.4** 已修复（全面对齐 minitouch 基准：duration 原样下发，翻页改 L 形
> 刹车防拖飞）：等 MAA 完全退出后用 CI 产物覆盖安装即可。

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

## 7. 版本演进（1.0.0 → 1.6.4）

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

每版的详细动机、根因证据链与改动说明见
`docs/MaaFastcap-vs-Official.md` 第 7 节。

---

## 8. 已知限制

- 仅支持 **arm64-v8a** Android 设备；截图通道依赖 DroidCast 能在该 ROM 上
  跑（小米/红米实测正常）。
- 需要 `wm size override` 保持 16:9（`1080x1920` 等）；纯竖屏书写方向也可，
  DLL 按 max/min 判 16:9。
- 触控依赖 `adb shell input`（无需 root）；深度熄屏 + 无线 adb 断连后 MAA
  无法唤醒设备（真机固有限制，建议插电 + 开「充电时不休眠」）。
- 分辨率契约：若 MAA 上层要求的基准分辨率改变，需同步改 `kOutW/kOutH`
  （当前 1280×720）。

---

## License

MIT。DroidCast / minitouch 各自保留其上游许可证（Apache-2.0 / MIT），
`stb_image.h` 是公共领域。
