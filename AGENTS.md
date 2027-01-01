# MaaWirelessDevice 维护规范

本仓库对齐 MAA 官方（MaaAssistantArknights）工程与提交规范，方便长期自维护，也保证以后若向官方提交 PR 时无需重写代码。

## 仓库定位与目录职责

单一仓库、单一实现（`src/MaaWirelessDevice.cpp`）、单一插件产物 **`MaaWirelessDevice.dll`**（仅导出 `MaaWirelessDeviceCreate / GetVersion / Destroy`），只支持「我们的 MAA Fork 分支 `feat/wireless-device-unit` + `control_units/MaaWirelessDevice.dll` 自动发现」这一种部署方式；旧直换与热补丁方案已彻底删除（git 历史可查，不留死代码）：

- `scripts/`：构建与安装脚本（`build_local.ps1` 编译到 `out/`，`install_plugin.py` 安装到 `<MAA安装目录>/control_units/`）。
- `tools/diagnostics/`：测量与排障用的标准库 Python 小工具（控制在少量、无功能重叠、不写死设备 IP/端口；一次性实验脚本用完即删，历史进 git）。
- **文档精简原则**：仓库只保留 `README.md`（面向使用者）与 `AGENTS.md`（维护规范）。不建 `docs/` 或按脚本拆小 README。
- `externals/`：随 DLL 嵌入或链接的第三方二进制/依赖（DroidCast APK、minitouch、`opencv_world4_maa.dll`）。**废弃的第三方文件立即删除，不留占位；`opencv_world4_maa.dll` 与 `install_opencv.ps1` 默认头文件版本须保持一致（当前均为客户端 4.12.0 精简版）**。

## 代码整洁与行为铁律

1. **拒绝死代码与僵尸接口**：弃用的函数、宏、依赖、测试脚手架在当次提交里删干净；需要历史时查 git，不留在工作树里“备用”。
2. **禁止静默降级兜底（尤其触控）**：触控只允许走 root 启动的 minitouch（trusted uinput）；minitouch 不可用就让 `connect`/`swipe` 明确失败返回，绝不允许悄悄退回 `input tap`/`input swipe`（fling 语义会掩盖真实问题）。
3. **坐标映射一致性**：改动坐标映射必须同时核对官方 `MinitouchController` / `Minitoucher::scale()` 与本机 `wm size` letterbox 补偿（`mt_xy`），并做同页同点 A/B 验证。
4. **提交前验证构建**：改 C++ 必须本地 `scripts/build_local.ps1` 编译通过，并确认 `out/` 下生成 `MaaWirelessDevice.dll`。

## 代码风格（对齐 MAA 官方 `AGENTS.md`）

- **C++**：C++17/20、MSVC 编译；`.clang-format` 直接采用 MAA 官方配置（锁定版本 **23.1.1**，避免用其他版本产生格式漂移）。只对本次修改的文件/范围格式化，不全仓无差别重排。
- **日志**：正文一律英文、简短可检索（`maa_wireless_device.log`）；新增诊断优先复用现有的分项计时（`screencap phases ...`）而非到处插桩。
- **错误处理**：返回 `bool` 并写日志，常规路径不抛异常跨模块边界（跨 `extern "C"` 导出必须无异常逃逸）。
- **字符串与路径**：源码文件 UTF-8（无 BOM）；Windows 命令/路径含空格时用现有 `quote_arg` 包裹。
- **注释与文档**：源码注释用简洁英文；中文文档正文 UTF-8。

## Git 提交与 PR 规范

- **Commit message**：遵循 Conventional Commits（`feat:` / `fix:` / `refactor:` / `perf:` / `docs:` / `ci:` / `chore:`），英文简洁描述；不滥用 `--amend` 改写已推送历史。
- **本仓库 CI**：仅 `build.yml`（编译单文件 `MaaWirelessDevice.dll` 并做 Python 语法检查）。完整 MAA 包构建在我们的 MAA Fork 分支 `feat/wireless-device-unit` 上的 `ci-windows-wireless-device.yml`。
- **若向 MAA 官方提 PR（未来计划）**：
  - 目标分支 `dev-v2`（非 `master`/`master-v2`）；PR 标题符合 Commitizen（`feat(core): ...` 等，否则触发 `ambiguous` 标签）。
  - 本地启用 pre-commit（clang-format 23.1.1、Prettier、markdownlint、ruff、去 BOM）；XAML 只用 XAML Styler 默认参数。
  - 新 C# 文件带官方版权头；编译期 XML 文档注释与 StyleCop 告警即错误必须通过；C++ 改动需本地 Debug 构建验证（`ASST_DEBUG` 校验）且跨平台 CI 全过（非 Windows 代码加 `#ifdef`）。
  - GUI 新增文案同步五语言 `Res/Localizations/*.xaml`；协议/参数文档同步五语言 `docs/*/protocol/integration.md`。
  - **官方明文禁止**在 PR cover letter 和 commit message 中出现 AI 生成特征文本（「不是……而是……」句式、堆砌无意义数字、连续极短句、过度口语化、`Co-Authored-By` 标记等），违者可能被直接关闭。提交前必须由人工改写正文。

## 许可证

本仓库代码采用 **AGPL-3.0**（见 `LICENSE`），与 MAA 上游一致。`externals/` 内嵌的第三方组件各有其许可证（见 `README.md` 第三方组件一节），不得把不兼容许可证代码直接拷贝进源码文件。
