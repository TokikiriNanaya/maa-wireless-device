# maa_watchdog — MAA 外部看门狗(零改动官方文件)

针对 MAA(MaaAssistantArknights)挂机场景的**外部守护进程**。它独立于 MAA
运行,只做三件事:**读日志、查 ADB、管进程**——官方安装目录一个字节都不会改。

## 它能干什么

| 场景 | 行为 |
|---|---|
| 游戏进程闪退/被杀 | 自动 `am start` 重新拉起游戏,MAA 内建重连续跑 |
| ADB 掉线(模拟器假死/重启) | 自动 `adb connect` 重连并持续监测 |
| MAA 日志长时间停滞(疑似卡死,如黑流策略盲区僵死) | 先重启游戏进程,仍无进展则优雅重启 `MAA.exe` 兜底 |
| 日志出现致命特征词(`map_recovery_exhausted` 等) | 快速触发一次游戏重启,不等停滞超时 |

恢复链:`L1 拉起游戏 → L2 重启游戏 → L3 重启 MAA`,逐级升级,每级有次数上限
与冷却/宽限,不会抖机灵式反复重启。

> 依赖说明:L3 重启 MAA 后能**自动续跑任务**,靠的是 MAA 自身"启动后自动运行"
> 机制(GUI 设置→启动设置→RunDirectly,你的配置里已是 `true`,脚本会自动校验)。
> 若关掉 RunDirectly,L3 只会重启 MAA 并提醒你手动点开始。

## 要求

- Windows + Python 3.9+(仅标准库,无需 pip 安装任何东西)
- 已安装官方 MAA(脚本默认探测 `E:\MAA\Arknights`,可在 config.json 改)

## 快速开始

```bat
cd /d D:\WorkSpace\MaaAssistantArknights\maa_fastcap\tools\maa_watchdog
python maa_watchdog.py --dry-run        :: 1. 先做一轮只读自检
python maa_watchdog.py                  :: 2. 前台跑起来(Ctrl+C 退出)
python maa_watchdog.py --register-autostart   :: 3.(可选)注册开机自启,用 pythonw 无黑窗
python maa_watchdog.py --unregister-autostart :: 卸载自启
```

首次运行会自动读取 MAA 的 `config/gui.new.json`,把连接地址、ADB 路径、客户端
包名(官服 `com.hypergryph.arknights`)等参数填好,生成 `config.json`。

## 检测规则(秒,均可在 config.json 调)

| 键 | 默认 | 含义 |
|---|---|---|
| `armed_log_fresh_s` | 300 | 日志距今超此值 → 判定"任务空闲",进入被动不动作 |
| `log_stall_s` | 600 | 空闲判定之外,日志停滞超此值 → 疑似卡死,升级 |
| `game_down_s` | 120 | 游戏进程消失持续此值 → L1 拉起 |
| `device_down_s` | 180 | adb 离线持续此值 → 报告等待(模拟器恢复靠 MAA/人工) |
| `log_grace_after_game_restart_s` | 120 | 每次重启游戏后的观察宽限,防连打 |
| `restart_game_max_streak` | 2 | 同一次故障中重启游戏上限,超限升级 L3 |
| `maa_restart_max_per_hour` | 2 | 每小时重启 MAA 上限 |
| `min_runtime_s` | 60 | 看门狗启动或每次动作后 N 秒内不动作 |
| `enable_game_restart` / `enable_maa_restart` | true | 各级动作总开关 |
| `fatal_markers` | … | 命中即触发一次游戏重启的特征词(600s 冷却) |

判断"空闲 vs 卡死"的关键:MAA 跑任务时 `asst.log` 会持续刷日志;空闲/等待定时
任务时日志静止。**日志静止 + MAA 在跑 = 空闲,不动;日志该动没动 = 卡死,升级。**

## 与 MAA 自带机制的分工(不需要你改官方文件)

- MAA 连接设置已勾 `AllowAdbRestart`/`AllowAdbHardRestart`(你配置里已是 true):
  ADB 层面小故障 MAA 自己先救,看门狗只在它救不动时介入。
- MAA 运行设置 `EnableStallTimeout=25min`:GUI 侧有停滞提醒(通知你),看门狗则
  负责**无人值守时自动处置**,两者互补。
- MAA 检测到游戏崩溃也有"崩溃重启"路径;看门狗是它没触发/没救回时的最后保险。

## 行为边界(有意为之)

- **用户手动关闭 MAA → 看门狗绝不把它拉起来**(只进入被动等待)。
- 仅当「MAA 在跑且任务进行中」发生故障才动作;空闲期一律袖手旁观。
- 看门狗自己的事件写在脚本同目录 `watchdog.log`,动作会响提示音。
- 配置解析失败、adb 缺失、参数不全时只告警降级,不会乱动作。

## 常见问题

1. **怕误判?** 把 `log_stall_s` 调大(如 900/1200),`armed_log_fresh_s` 同理;
   或先 `--dry-run` 观察几轮日志再上真跑。
2. **重启游戏后 MAA 还在原任务里卡着?** 对肉鸽/黑流,游戏回主页后 MAA 会识别并
   自动开新局;对其他任务若停在错误态,`log_stall_s` 之后会升级 L3 重启 MAA。
3. **为什么 L3 后任务没自动跑?** 检查 MAA 设置→启动设置→RunDirectly(需勾选),
   或看 watchdog.log 里 L3 前的校验警告。
4. **想彻底不重启 MAA?** `enable_maa_restart: false`,只保留游戏级自愈。
