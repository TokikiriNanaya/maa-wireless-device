# MaaWirelessDevice MaaFw 插件包安装说明（MAA ≥ v6.23.5）

本压缩包内包含：
- `MaaLinuxControlUnit.dll`：MaaWirelessDevice 插件本体（DroidCast 截图 + root minitouch 触控均已内嵌，无需另拷 OpenCV 或 APK）。
- `MAA.dll`：对应官方版本的补丁版 GUI（版本号已对齐，避免出现 DEBUG_VERSION 弹窗）。
- `install_maafw.py`：一键部署/回滚脚本（仅 Python 标准库）。

## 一键安装 / 更新

把 zip 完整解压到任意目录（保持包内文件在同一文件夹、不要拆开），用命令行进入解压目录后执行（把路径换成你的 MAA 安装目录）：

```powershell
python install_maafw.py --maa-dir E:\MAA\Arknights
```

脚本会自动：优雅关闭运行中的 MAA（确保配置保存）→ 首次备份原版 `MAA.dll` 为 `MAA.dll.official.bak` 并备份原 TouchMode → 拷入两个 DLL → 把触控模式设为 `MaaFw` → 重新启动 MAA。之后点 **Link Start**（或开启自动连接）即可。

## 回滚到官方原版

```powershell
python install_maafw.py --maa-dir E:\MAA\Arknights --restore
```

恢复备份的原版 `MAA.dll` 并把触控模式恢复为安装前的原值。注意：官方 GUI 已移除 `MaaFwAdb`；若恢复后的触控模式在你的手机上不可用（例如 SELinux Enforcing 下 MiniTouch 无权限），请在设置里另选可用触控模式。

## 手动安装（不跑脚本）

1. 完全退出 MAA。
2. `MaaLinuxControlUnit.dll` 拷到 MAA 安装根目录（客户端自带 `opencv_world4_maa.dll` 已在该目录）。
3. 首次备份根目录 `MAA.dll` 后，用包内补丁版 `MAA.dll` 覆盖。
4. 启动 MAA → 设置 → 连接设置 → 触控模式选 **`MaaFw（Fastcap 无线真机高速控制）`** → Link Start。
