# MaaFastcap v2.0.12 for MAA v6.23.5+（MaaFw 插件槽适配版）

适用场景：官方 MAA ≥ v6.23.5 移除了 `MaaAdbControlUnit.dll` 与 `MaaFwAdb` 触控模式。
本包让 MaaFastcap（DroidCast HTTP 截图 + root minitouch 触控）通过官方新留的 `MaaFw` 控制单元插件槽运行，核心截图/触控代码零改动。

## 安装（先完全退出 MAA！）

1. 把 `MaaLinuxControlUnit.dll` 复制到 MAA 安装根目录（`MAA.exe` 所在目录，与 `opencv_world4_maa.dll` 同级；若已有 `opencv_world4_maa.dll` 则无需再拷）。
2. 备份原 `MAA.dll`（例如改名为 `MAA.dll.bak`），把本包的 `MAA.dll` 复制到同一目录覆盖。
   本补丁针对打包 zip 名标注的官方版本编译；官方更新 GUI 后需重新下载对应版本的包重拷 `MAA.dll`。
3. 启动 MAA → **设置 → 连接设置**：
   - 触控模式选择 **`MaaFw（Fastcap 无线真机高速控制）`**
   - 连接地址填手机无线调试地址（`adb` 路径与连接地址会由补丁自动通过 `AsstSetConnectionExtras` 传给插件）
   - 点击连接。

## 原理

- GUI 触控模式选中 MaaFw 时，`AsstProxy` 调 `AsstSetInstanceOption(TouchMode, "MaaFw")` 并注入 extras：`control_unit="MaaLinuxControlUnit"`、`adb`、`address`、`screen_resolution={1280,720}`。
- Core 的 `MaaFwController` 加载 `MaaLinuxControlUnit.dll` 并调用 `MaaLinuxControlUnitCreate(extras_json)`。
- 插件内部就是原 `FastcapUnit`（root 启动 minitouch、DroidCast keep-alive、`cv::imdecode` 解码、letterbox 补偿、防拖飞 L 刹车全部保留），仅 `press_esc` 的 Linux 键码 1 映射回 Android 111。
