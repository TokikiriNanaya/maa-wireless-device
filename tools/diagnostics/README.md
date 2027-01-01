# diagnostics 诊断小工具

全部使用 **Python 标准库**（无需 pip 依赖），随时可加 `--help` 查看参数。早期 v1.x/v2.0.x 的一次性探针与只匹配旧控制器日志的重叠脚本已清理（git 历史可查）。

| 脚本 | 用途 | 示例 |
|---|---|---|
| `latency_stats.py` | 解析 `asst.log` 截图/点击/滑动/OCR 耗时与有效 FPS；自动识别新版 `MaaFwController::screencap_impl` 与旧版 `MaaFwAdbController` 日志格式，支持时间窗与每分钟分布 | `python latency_stats.py --from 11:37:00 --to 11:41:00` |
| `droidcast_probe.py` | 测量 DroidCast JPEG 质量/分辨率参数对帧大小与延迟的影响（短连接口径，MAA 空闲时测） | `python droidcast_probe.py --requests 15` |
| `keepalive_probe.py` | 对比新建 TCP vs keep-alive 长连接；支持连续压测与空闲后复用稳定性验证；`--lan-host` 可选直连手机测试 | `python keepalive_probe.py --stability 200 --idle-s 30` |
| `png_tool.py` | 纯标准库 PNG 裁剪与逐像素差异对比（方便对比官方模板与失败帧） | `python png_tool.py crop frame.png 40 250 280 130 out.png` |

## 日志口径速查

- **新版（MAA ≥ v6.23.5，MaaFw 插件模式）**：`asst.log` 里的截图耗时行是 `MaaFwController::screencap_impl | leave, N ms`；GUI 空闲预览几秒抓一帧的冷帧延迟偏高，**连续跑任务时**才是有效吞吐口径。
- **旧版（MAA ≤ v6.23.4）**：日志行是 `MaaFwAdbController::screencap | leave, N ms`；筛选时务必带上 `screencap` 字样，避免混入其他模块的 `leave, N ms`。
- **插件内部分项**：安装目录下 `maa_wireless_device.log` 每 200 帧输出一行 `screencap phases ... http p50=... dec p50=... bytes p50=...`（`dec` 受 Windows `GetTickCount64` 15.6ms 粒度量化影响，`0`/`16` 均代表毫秒级解码）。
- **adb forward 直连探针**：若用 curl 手动请求 `http://127.0.0.1:53516/screenshot?...`，加 `--noproxy '*'` 避免系统代理干扰。
