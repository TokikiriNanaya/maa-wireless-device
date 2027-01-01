# MAA v6.23.5+ 插件模式（MaaFw）安装与原理

适用场景：官方 MAA **≥ v6.23.5**（含 v6.24.0-beta 及后续版本）移除了 `MaaAdbControlUnit.dll` 与 `MaaFwAdb` 触控模式。本模式让 MaaWirelessDevice 通过官方保留的 `MaaFw` 通用控制单元插件槽运行，截图与触控实现与旧版完全同源。

## 为什么文件名带 Linux

`MaaFwController`（Core 侧）把 `extras.control_unit` 限制为两个枚举名之一：`MaaAndroidNativeControlUnit` 或 `MaaLinuxControlUnit`，随后执行 `LoadLibrary(<库名>.dll)` 并查找 `<库名>Create / GetVersion / Destroy`。

在不改 `MaaCore.dll` 的前提下，我们的二进制额外导出 `MaaLinuxControlUnit*` 三件套、并以 `MaaLinuxControlUnit.dll` 文件名放进 MAA 根目录即可进入该槽位。**文件名只是给加载器看的名字，文件本身是 Windows x64 原生 DLL，与 Linux 系统无关。** 若将来官方放开自定义控制单元库名白名单，我们即可改用自己专属文件名并免去补丁 GUI。

## 组成与更新覆盖规律

| 文件 | 作用 | 会被官方 OTA 覆盖/删除吗 |
|---|---|---|
| `MaaLinuxControlUnit.dll` | 插件本体（与旧 `MaaAdbControlUnit.dll` 同一份源码双导出；导出 `MaaLinuxControlUnit*`） | 不会。官方 OTA 只删除“旧版官方清单有、新版清单没有”的差集文件，本文件名不在官方清单中 |
| 补丁版 `MAA.dll` | 在 GUI 触控模式下拉框补回 `MaaFw` 项，并在连接前通过官方 `AsstSetConnectionExtras` 传入 `control_unit`、`adb` 路径与 `address` 地址（均取自你 GUI 当前连接配置） | **会**。它是官方文件，官方 GUI 更新会覆盖它，需要重新部署补丁版 |

## 一键安装 / 更新（推荐）

### 方式 A：使用 Release 包（无需本地 C++ 环境）
从仓库 [Releases](https://github.com/TokikiriNanaya/maa-wireless-device/releases) 下载与你当前官方版本 tag 匹配的 `MaaWirelessDevice-maafw-<tag>.zip`（例如 MAA 为 `v6.24.0-beta.1` 就下对应它的包）。完整解压后，包内自带插件 DLL、补丁 `MAA.dll` 和部署脚本 `install_maafw.py`：

```powershell
cd <解压目录>
python install_maafw.py --maa-dir E:\MAA\Arknights
```

（`install_maafw.py` 会自动在同目录或仓库 `out/` 下寻找 `MaaLinuxControlUnit.dll` 与补丁 `MAA.dll`，也可显式传 `--plugin` / `--gui`。）

### 方式 B：本地编译插件
```powershell
.\scripts\build_local.ps1
python scripts\install_maafw.py --maa-dir E:\MAA\Arknights --plugin out\MaaLinuxControlUnit.dll
```
注意：本地 `out/` 默认只生成插件 DLL；若脚本在 `out/` 或脚本旁找不到补丁 `MAA.dll`，会**只更新插件、保留你现有的补丁 GUI 不动**。需要换 GUI 时用 Release 包或显式传 `--gui`。

### 脚本行为细节与开关
1. 发 WM_CLOSE 优雅退出 MAA（让 GUI 把最新配置写盘，超时再强制结束）。
2. 首次运行才备份原版 `MAA.dll` 为 `MAA.dll.official.bak`，且只在缺失时创建——绝不会拿已打补丁的文件覆盖备份。
3. 部署前校验插件含 `MaaLinuxControlUnitCreate` 导出、`--gui` 文件确实带 `MaaFw` 补丁标记（防止误拿官方原版 `MAA.dll` 覆盖）。
4. 在 GUI 配置文件（自动识别 `gui.new.json` 或 `gui.json`）中写入 `"TouchMode": "MaaFw"`；原配置只首次备份为 `<配置文件>.maafw.bak`，重复安装不会把备份里的原触控模式覆盖掉。

常用参数：`--dry-run`（只预演，不停止/不修改任何文件）、`--no-restart`（装完不自动拉起）、`--restore`（恢复备份的原版 `MAA.dll`，并把 `TouchMode` 恢复为首次安装前备份的原值；若原值是 `MiniTouch`，在本机 SELinux Enforcing 下官方 shell minitouch 仍会权限拒绝，需在 GUI 另选可用触控模式）。

## 官方 OTA 更新后怎么处理

- **`MaaLinuxControlUnit.dll` 通常无需重拷**：只要 `MaaFwControlUnitAPI` ABI 未发生破坏性变化，插件继续生效。若官方更新了 `opencv_world4_maa.dll`，本地构建可加 `-SyncOpenCVFrom` 同步链接库，但现有已编译插件一般照常加载。
- **官方更新覆盖了 `MAA.dll`**：补丁标记被冲掉，触控模式退回 `MiniTouch`（本机连接会报触控不可用）。在仓库 Actions 手动运行 `build-gui-maafw`，`maa_tag` 填**新的官方版本 tag**，跑完后下载新 zip 再执行一次上面的 `install_maafw.py` 即可。
  - 若新版 GUI 改动了补丁位置，`apply_gui_patch.py` 会报具体哪个文件锚点未命中；核对新源码后更新脚本锚点再跑 CI（切勿放宽成模糊替换）。

## 手动安装（不用脚本时）

1. 完全退出 MAA。
2. 把 `MaaLinuxControlUnit.dll` 复制到 MAA 安装根目录（客户端同目录已自带 `opencv_world4_maa.dll`）。
3. 备份根目录原 `MAA.dll`（只备份一次），用包内补丁版 `MAA.dll` 覆盖。
4. 启动 MAA → 设置 → 连接设置 → 触控模式选 `MaaFw（Fastcap 无线真机高速控制）` → Link Start。

## 插件侧的内部适配点

- `FastcapLinuxUnit` 继承 `FastcapUnit`，唯一差异是在 `click_key` 把 Linux `KEY_ESC`（`1`）映射为 Android `KEYCODE_ESCAPE`（`111`）（Core 在 `MaaLinuxControlUnit` 模式下把 `press_esc` 固定传 1）。
- `get_features()` 返回 `0`：让 `MaaFwController` 把 `click`/`swipe` 直接委派给我们自己的实现，完整保留防拖飞 L 刹车、root minitouch 事件序列与 letterbox 补偿。
