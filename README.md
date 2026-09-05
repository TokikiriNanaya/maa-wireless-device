# MaaFastcap — MAA 低延迟真机 ControllerUnit DLL

把 MAA 在无线真机上的截图从"`adb shell screencap | gzip -1`（每帧 ~1 秒）"换成
**DroidCast 流式 JPEG + minitouch 注入**（实测每帧 ~150 ms，肉眼无可见压缩损伤）。

不是改 MAA 本体，而是替换 MAA 客户端根目录的 `MaaAdbControlUnit.dll`——
MAA 的 Core 会按名加载它。这是最小侵入面的扩展点，升级后被官方 dll
覆盖只需再拷一次即可回滚。

**设备端截图/触控服务（DroidCast APK + minitouch 二进制）以 Win32 RCDATA
资源嵌入到 DLL 内部**（`src/resources.rc.in`，rc.exe 编译），所以你只需要
拷一个 dll 过去，不需要再 push APK / minitouch。

---

## 1. 实测对比（5 GHz 满格，真机 Redmi K40）

| | 当前（gzip 全帧） | MaaFastcap |
|---|---|---|
| 截图链路 | `adb exec-out screencap \| gzip -1` | `GET http://localhost:53516/screenshot?format=jpeg&width=1080&height=1920`（DroidCast 常驻 HTTP） |
| 输入链路 | minitouch socket | minitouch socket（同款） |
| 实测中位 | ~1000 ms / 帧 | **~150 ms / 帧**（约 7× 加速） |
| JPEG 画质 | — | 肉眼无瑕，主界面 + 角色立绘 + UI 按钮清晰可识别 |

DroidCast 走隐藏 API 反射截图，**不需要 root**。minicap 在 Android 13
无 root 下因 `libandroid::ui::Size` 内部符号被改名而无法链接，已实测排除。
你手机有 root 是 bonus，但当前方案不需要。

---

## 2. 仓库结构

```
maa_fastcap/
├── README.md                 ← 你正在看的
├── CMakeLists.txt
├── .gitignore
├── src/
│   ├── MaaFastcap.cpp        ← DLL 源文件
│   └── resources.rc.in       ← RCDATA 模板（configure_file 生成 resources.rc，嵌入 APK/minitouch）
├── scripts/
│   ├── install_opencv.ps1    ← 一次：拉 opencv 4.x 的 core/imgproc/imgcodecs headers（并合成 opencv_modules.hpp）
│   ├── build_import_lib.ps1  ← 从客户端 opencv_world4_maa.dll 生成 .lib
│   ├── build_local.ps1       ← 本地构建（需要 VS + C++ 桌面工作负载）
│   └── install.ps1           ← 部署 DLL 到客户端
├── externals/
│   ├── opencv_world4_maa.dll ← 你从 MAA 客户端根目录拷过来（~13 MB）
│   ├── DroidCast-debug-1.3.0.apk  ← 嵌入（打包后用户不必感知）
│   ├── minitouch (arm64-v8a)     ← 嵌入（打包后用户不必感知）
│   └── stb_image.h                 ← 单头 JPEG 解码器
└── .github/workflows/build.yml
```

---

## 3. 构建

### 3.1 走 GitHub Actions（推荐，本机不需要 VS/C++）

1. 在 GitHub 新建一个空仓库，比如 `maa-fastcap`。
2. 把这个目录的内容推上去：
   ```bash
   cd maa_fastcap
   git init && git add . && git commit -m "init"
   git remote add origin https://github.com/<you>/maa-fastcap.git
   git push -u origin main
   ```
3. 从你 MAA 客户端根目录（例如 `E:\MAA\Arknights\opencv_world4_maa.dll`）
   拷一份 `opencv_world4_maa.dll` 到本仓库 `externals/` 下并提交。
   （文件 ~13 MB，可以直接 git commit，也可以用 Git LFS / Release Asset 二选一。）
4. 推一次（workflow 会自动跑）或在 GitHub Actions 页面手动 `Run workflow`。
5. 在 Actions → 对应 run → Artifacts → 下载 `maa-fastcap-bundle`，里面有：
   - `MaaAdbControlUnit.dll`  ← 这个是唯一要拷贝到客户端的
   - `opencv_world4_maa.dll`  ← 跟随 dll 一起
   - 另外两个 DroidCast APK / minitouch 是中间产物，DLL 内部已经嵌入，不需要这两个。

> 升级 MAA 后官方 dll 会覆盖 `MaaAdbControlUnit.dll`——只需重新跑一次
> workflow，把产物里的同名文件拷回去即可，**MAA 本体、任务、资源、配置
> 一概不动**。

### 3.2 本地构建（需要 Visual Studio 2022 + C++ 桌面工作负载）

```powershell
cd maa_fastcap
Copy-Item 'E:\MAA\Arknights\opencv_world4_maa.dll' externals\
.\scripts\build_local.ps1
```

输出在 `out/`。

---

## 4. 部署到客户端

把产出的 `MaaAdbControlUnit.dll` 和 `opencv_world4_maa.dll` 拿到后：

```powershell
.\scripts\install.ps1 -ClientDir 'E:\MAA\Arknights'
```

脚本会：
1. 首次运行时把官方 `MaaAdbControlUnit.dll` 备份为
   `MaaAdbControlUnit.dll.official.bak`。
2. 用我们的 dll 覆盖客户端的同名文件。
3. 把 `opencv_world4_maa.dll` 复制到客户端根（若缺失）。

DLL 自己负责：
- 把嵌入的 DroidCast APK / minitouch 推送到手机的 `/data/local/tmp/`
- 后台启动 DroidCast（`app_process`）和 minitouch（`-d 0`）
- `adb forward tcp:53516` 和 `adb forward tcp:17173 → localabstract:minitouch`

打开 MAA 客户端，**连接设置 → 触控方式 → MaaFwAdb（实验功能）**，
重新连接即生效。

### 4.1 还原官方 dll

```powershell
Copy-Item 'E:\MAA\Arknights\MaaAdbControlUnit.dll.official.bak' 'E:\MAA\Arknights\MaaAdbControlUnit.dll' -Force
```

---

## 5. 已知限制 / 调参

- 仅支持 **arm64-v8a** Android 设备（你的 Redmi K40 = arm64）。
- 截图分辨率：`1080x1920`（与 MAA 当前对手机的逻辑分辨率一致，由
  `wm size override` 设置）。如果手机用了不同 override，改
  `src/MaaFastcap.cpp` 里的 `kDisplayW / kDisplayH` 后重编。
- `screencap()` 返回 BGR（OpenCV 默认），MAA 模板匹配 / OCR 兼容良好。
- `request_uuid` 用 `adb get-serialno`（设备序列号），不需要 root。
- 若 DroidCast 在某些厂商 ROM 上跑不起来，可以换一个版本（同名 APK），
  重写 `externals/DroidCast-debug-1.3.0.apk` 后重新构建。

---

## 6. 排错

- MAA 启动 `MaaFwAdb` 后立刻报 `ResolutionError`：截图端没起来。
  手动验证：`adb shell ps -A | grep app_process` 应当看到一个
  `app_process ... com.rayworks.droidcast.Main`；`adb forward --list`
  应当列出 `tcp:53516 tcp:53516`。
- `cannot find class 'com.rayworks.droidcast.Main'`：把
  `CLASSPATH` 换成绝对路径，或先 `adb install` 一次拿到 `pm path`。
- OpenCV 链接失败（找不到 `cv::Mat` 等符号）：重新跑
  `scripts/build_import_lib.ps1` 生成 `.lib`，确认 MSVC 版本与客户端
  opencv_world4_maa.dll 的构建版本一致（GitHub Actions runner 是
  VS 2022 17.x）。
- 升级 MAA 后 dll 被覆盖：`scripts/install.ps1` 跑一次就行（备份会
  保留，重复执行不会重新备份）。

---

## License

MIT（你的项目，按你需）。DroidCast / minitouch 各自保留其上游许可证
（Apache-2.0 / MIT），`stb_image.h` 是公共领域。