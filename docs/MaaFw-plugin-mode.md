# MAA v6.23.5+ 插件模式（MaaFw）安装与原理

适用场景：官方 MAA **≥ v6.23.5**（含 v6.24.0-beta 等后续版本）移除了 `MaaAdbControlUnit.dll` 与 `MaaFwAdb` 触控模式。本模式让 MaaFastcap 通过官方保留的 `MaaFw` 通用控制单元插件槽运行，截图与触控实现零改动。

## 为什么文件名带 Linux

`MaaFwController`（Core 侧）把 `extras.control_unit` 硬编码为白名单枚举：`MaaAndroidNativeControlUnit` 或 `MaaLinuxControlUnit`，并执行 `LoadLibrary(<库名>.dll)`、查找 `<库名>Create / GetVersion / Destroy`。
在不改 `MaaCore.dll` 的前提下，我们的二进制导出同名入口并以 `MaaLinuxControlUnit.dll` 文件名部署即可进入该槽位。**文件名只是加载暗号，文件内部是 Windows x64 原生 DLL，与 Linux 系统无关。**

若官方未来合并「自定义控制单元库名」开放 PR（详见仓库议题/规划），插件即可改用自己专属文件名（如 `MaaFastcapControlUnit.dll`），也不再需要替换 GUI。

## 组成

| 文件 | 作用 | 会被 OTA 覆盖吗 |
|---|---|---|
| `MaaLinuxControlUnit.dll` | 插件本体（与 `MaaAdbControlUnit.dll` 同源双导出；导出 `MaaLinuxControlUnit*` 三件套） | 不会（OTA 只删新旧官方清单的差集，本文件名不在官方清单中） |
| 补丁版 `MAA.dll` | 在 GUI 下拉列表补回 `MaaFw` 项、映射字符串 `"MaaFw"`，并在连接前通过 `AsstSetConnectionExtras` 传入 `control_unit`、`adb` 路径与 `address` 连接地址、`screen_resolution` 1280×720 | **会**（它是官方文件，GUI 更新后会被官方版覆盖） |

## 一键安装 / 更新（推荐）

前置：`scripts/build_local.ps1` 已在 `out/` 生成插件 DLL；补丁版 `MAA.dll` 从仓库 Release 下载对应官方 tag 的 zip 解压得到（或 CI 自编译）。

```powershell
python scripts/install_maafw.py `
  --maa-dir E:\MAA\Arknights `
  --plugin out\MaaLinuxControlUnit.dll `
  --gui path\to\patched\MAA.dll
```

脚本自动完成：
1. 优雅关闭正在运行的 MAA（发送 WM_CLOSE 保存配置，超时兜底强制结束）；
2. 首次运行时把原版 `MAA.dll` 备份为 `MAA.dll.official.bak`（若备份已存在则绝不用已打补丁的文件覆盖备份）；
3. 复制插件 DLL 与补丁版 `MAA.dll` 到安装目录；
4. 在 `gui.new.json` 中把 `TouchMode` 设为 `"MaaFw"`（自动备份 `gui.new.json.maafw.bak`）；
5. 重新启动 MAA。若 MAA 未开启自动连接，手动点一次 Link Start 即可。

常用开关：`--dry-run`（只打印不执行）、`--restore`（恢复备份的原版 `MAA.dll` 并把触控模式退回 `MiniTouch`）、`--no-restart`（只替换不启动）。

## 官方更新后怎么处理

- **`MaaLinuxControlUnit.dll` 无需重拷**：只要接口 ABI（`MaaFwControlUnitAPI`）未发生破坏性变化，插件继续生效。
- **若官方更新覆盖了 `MAA.dll`**：GUI 触控模式会退回 MiniTouch（连接会报权限错误）。
  在仓库 Actions 手动运行 `build-gui-maafw`，`maa_tag` 填新官方版本 tag（如 `v6.24.0`），构建完成后下载 zip 并再跑一次上面的 `install_maafw.py` 即可。
  若新版 GUI 源码改动了补丁锚点，`scripts/apply_gui_patch.py` 会明确报错，按报错文件核对新源码后更新锚点。

## 手动安装（不用脚本时）

1. 完全退出 MAA。
2. `MaaLinuxControlUnit.dll` 复制到安装根目录（确保 `opencv_world4_maa.dll` 也在同目录）。
3. 备份原 `MAA.dll` 为 `MAA.dll.official.bak`（只备份一次），把补丁版 `MAA.dll` 复制进去覆盖。
4. 启动 MAA → 设置 → 连接设置 → 触控模式选 `MaaFw（Fastcap 无线真机高速控制）` → Link Start。

## 内部行为差异说明

- `FastcapLinuxUnit` 继承自 `FastcapUnit`，唯一差异是把 `click_key` 收到的 Linux `KEY_ESC`（`1`）映射为 Android `KEYCODE_ESCAPE`（`111`）（因为 Core 在 `MaaLinuxControlUnit` 模式下将 `press_esc` 硬编码为键码 1）。
- `get_features()` 返回 `0`：MAA 的 `MaaFwController` 将 `click`/`swipe` 原样委派给我们的实现，保留官方防拖飞 L 刹车、root minitouch 事件序列和 letterbox 补偿。
