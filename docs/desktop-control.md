# 原生桌面控制端（`mine-teleop-desktop`）

`mine-teleop-desktop` 是跨平台（macOS / Windows）的统一原生桌面控制端，移除了旧版 Electron 壳与浏览器侧 WebRTC 媒体/控制负担：

- **视频收流与解码（100% C++ GStreamer 原生）**：由 `DesktopClientHost` 内嵌的 `bench::Receiver`（GStreamer `webrtcbin`）直接完成 SDP/ICE 建链、SRTP 解包、硬件解码（macOS `vtdec_hw` / Windows `d3d11h264dec`，自动回退 `avdec_h264`），并通过 `GstVideoOverlay`（`glimagesink`）直接渲染到原生子视图（macOS `NSView` / Windows 子 `HWND`）。
- **20 Hz 控制与遥测闭环（100% C++ 原生）**：由 `NativeControlChannel`（直接绑定 `GstWebRTCDataChannel`）+ `NativeControlCourier` + `DriverConsoleRuntime` 在 C++ 进程内完成 20 Hz 控制发包、HMAC 签名验签、VCU 平行驾驶握手、会话限幅参数确认、紧急制动与断连云端 WSS 自动回退。
- **纯 HUD / 3D 界面层（0 浏览器 WebRTC）**：在 `video_backend=native`（默认）模式下，界面层自动禁用 `window.RTCPeerConnection`、`<video>` 解码与 JS DataChannel Worker，仅承载登录、车辆选择、参数配置弹窗、仪表盘、8 轮 CAN 状态卡片与 Three.js 3D 矿卡姿态展示。

---

## 〇、一键生成双击图标应用（macOS `.app` / Windows `.exe`）

### 1. macOS 独立应用包（`MineTeleop.app`）

```bash
./scripts/build/build_macos_desktop_app.sh
# 生成产物：dist/MineTeleop.app（内嵌图标、GStreamer 动态库与硬解插件、3D 矿卡模型与默认配置）
# 可直接在 Finder 双击 dist/MineTeleop.app，或拖入 /Applications（应用程序）与程序坞（Dock）
open -R dist/MineTeleop.app
```

### 2. Windows 独立绿色包与桌面快捷方式（`MineTeleop.exe`）

```powershell
.\scripts\build\build_windows_desktop_app.ps1 `
  -GStreamerRoot 'C:\gstreamer\1.0\msvc_x86_64' `
  -VcpkgRoot 'C:\path\to\vcpkg' `
  -CreateDesktopShortcut
# 生成产物：dist\MineTeleop-Windows-x64\MineTeleop.exe（及压缩包 dist\MineTeleop-Windows-x64.zip）
# 直接双击桌面上的「MineTeleop 控制台」图标或目录内的 MineTeleop.exe 即可运行（无命令行黑框）
```

**双击图标运行特性**：
- 自动加载包内 GStreamer 插件与 3D 资产，无需配置环境变量或执行启动脚本。
- 顶部登录栏自带 **信令地址** 输入框（默认 `ws://127.0.0.1:8765/signaling`），修改后自动保存到系统用户目录（macOS `~/Library/Application Support/MineTeleop/desktop-settings.json`，Windows `%LOCALAPPDATA%\MineTeleop\desktop-settings.json`）。
- 运行日志自动写入系统用户日志目录（macOS `~/Library/Logs/MineTeleop/`，Windows `%LOCALAPPDATA%\MineTeleop\logs\`）。

---

### 可选的 NX 无线节能联动

在指定 NX 上安装本机服务后，驾驶员登录并连接这台车，车端会暂时关闭该无线网卡的 Wi-Fi 节能。仅打开客户端、仅登录、连接其他车辆或车端已禁用控制时不触发。触发条件是该车收到已授权且未过期的控制会话。以相同协议申请控制令牌的客户端也会触发，包括以只看模式运行的旧版查看器。整机功耗模式、控制安全门限和无线连接配置保持原样。

先将包含该功能的车端程序装到 NX。以下命令使用本仓库双摄台架的车辆 ID、无线接口和车端进程账号。其他设备请先替换这三个参数。

```sh
sudo ./deployments/nx-wifi/install.sh test_bench_orin_nx wlP1p1s0 nvidia
systemctl is-active mine-teleop-nx-wifi.socket
iw dev wlP1p1s0 get power_save
```

安装依赖 systemd、Bash、iw、flock 和 GNU coreutils。服务通过权限为 0600 的本机 Unix 套接字接收固定心跳。只有配置的车端账号与管理员可访问。Windows 无需保存 NX 凭据。车端程序无需管理员权限。缺少服务或系统不支持节能切换时，驾驶流程仍按原有安全逻辑运行。管理员可用 `journalctl -u 'mine-teleop-nx-wifi@*'` 排查失败。

连接前、驾驶会话建立后和注销后各执行一次上面的 `iw` 命令。原值为 on 时应依次读到 on、off、on。原值为 off 时始终保持 off。车端发现会话结束、令牌过期或车端进程退出时，会关闭套接字。若车端进程卡住，服务在最后一次本机心跳后约 35 秒恢复原值。这个超时从本机心跳中断算起。若仅控制数据链路中断但会话和令牌仍有效，车端可能继续发送心跳。停用联动可运行 `sudo systemctl disable --now mine-teleop-nx-wifi.socket` 并复查网卡状态。若服务被强制杀死或驱动拒绝恢复，请人工核实原状态。

## 一、macOS 命令行构建与实机测试步骤

### 1. 准备 GStreamer 开发与运行依赖（>= 1.22，推荐 1.28+）

- 若本机已安装官方 GStreamer Framework（`/Library/Frameworks/GStreamer.framework`）或 Homebrew `gstreamer` + `libnice-gstreamer`，设置对应的 `PKG_CONFIG_PATH`。
- 若使用本地可重定位依赖包（如 `/Volumes/SystemDisk/Workspace/mine-teleop-artifacts/mac-receiver-ab-20261027/deps`）：

```bash
DEPS=/Volumes/SystemDisk/Workspace/mine-teleop-artifacts/mac-receiver-ab-20261027/deps
export PKG_CONFIG_PATH="$(find -L "$DEPS/prefix/opt" -type d -name pkgconfig | paste -sd: -):/opt/homebrew/lib/pkgconfig"
```

### 2. 编译原生桌面端并执行冒烟自检

```bash
cmake -S . -B build-native-desktop \
  -DCMAKE_BUILD_TYPE=Release \
  -DMINE_TELEOP_DESKTOP_NATIVE_RECEIVER=ON \
  -DMINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER=ON \
  -DMINE_TELEOP_FETCH_MISSING_DEPS=ON

cmake --build build-native-desktop --target mine-teleop-desktop -j8

# 验证原生 GStreamer 编译开关、3D 矿卡资源与浏览器 WebRTC 禁用状态
MINE_TELEOP_DESKTOP_BIN=$PWD/build-native-desktop/mine-teleop-desktop \
  ./packaging/macos/run-desktop-native.sh --smoke-test
```

期望输出 JSON 中包含：
- `"event": "desktop_smoke_passed"`
- `"video_backend": "native"`
- `"native_receiver_compiled": true`
- `"browser_webrtc_disabled": true`

### 3. 连接实车 / Orin NX 台架进行驾驶验证

```bash
# 若信令在远端 Orin NX（127.0.0.1:8765），先建立仅信令转发隧道（媒体与控制 DataChannel 仍走局域网/5G 直连 UDP）：
ssh -N -L 8765:127.0.0.1:8765 nx

# 启动 macOS 原生桌面控制端（configs/driver-console.dev.yaml 默认指向 127.0.0.1:8765）
MINE_TELEOP_DESKTOP_BIN=$PWD/build-native-desktop/mine-teleop-desktop \
  ./packaging/macos/run-desktop-native.sh \
  --config configs/driver-console.dev.yaml \
  --vehicle-id vehicle-001
```

**实机核验要点**：
1. 登录（如 `driver-console-001`）→ 选择 `vehicle-001` → 点击 **连接所选车辆**。
2. 状态栏显示 **`原生控制链路已连接`**，运行监控面板中媒体后端显示 **`h264 / gstreamer-vtdec_hw`**，多路摄像头画面直接在原生子图层硬解渲染。
3. 连接后客户端会自动使用车端安全默认上限完成首次会话限幅同步（无需手动点弹窗即可直接控车）；如需自定义目标车速、扭矩、制动压力或 PID，可点击右上角 **限幅参数** 修改应用（弹窗打开期间原生视频图层自动让位，关闭弹窗后立即恢复显示）。实车 VCU 模式下再点击 **开始握手** 进入平行驾驶就绪。
4. 依次测试：`W`（前进）、`S`（倒车）、`A`/`D`（左右转向）、`W+A`/`W+D`/`S+A`/`S+D`（斜向组合）、`Space`（缓刹）、`B`（急刹）、`E`（锁定急停），以及点击退出验证 EPB 驻车闭环。
5. 也可在终端随时查看 C++ 原生引擎实时状态（解码帧数 `decoded`、GL 上屏帧数 `drawn`、直连 `direct_udp`、通道路径）：
   ```bash
   # 将 <PORT> 替换为启动日志输出的本地端口
   curl -s http://127.0.0.1:<PORT>/api/desktop/native-state | jq '{decoder,peer_connection_state,data_channel_ready_state,direct_udp,transport:.transport.active_path,dc_send_stats,cameras:.video_health.cameras}'
   ```

---

## 二、Windows 构建与实机测试步骤

### 1. 安装依赖（Visual Studio 2022 + vcpkg + GStreamer MSVC SDK）

1. 安装 **Visual Studio 2022**（勾选 *使用 C++ 的桌面开发*）与 **CMake**。
2. 安装官方 **GStreamer 1.28+ MSVC 64-bit Runtime & Development** 安装包（例如 `gstreamer-1.0-msvc-x86_64-1.28.1.exe`，安装时选择 `Complete` 或 `/TYPE=devel`，假设安装目录为 `C:\gstreamer\1.0\msvc_x86_64`）。
3. 准备仓库锁定的 `vcpkg`（见 `packaging/windows/dependencies.lock.json`）。

### 2. 编译 Windows 原生 `mine-teleop-desktop.exe`

在 PowerShell 中执行：

```powershell
$GstRoot = 'C:\gstreamer\1.0\msvc_x86_64'
$env:PATH = "$GstRoot\bin;$env:PATH"
$env:PKG_CONFIG_PATH = "$GstRoot\lib\pkgconfig"
$PkgConfig = Join-Path $GstRoot 'bin\pkg-config.exe'

# 1) 先用仓库脚本完成 vcpkg 依赖与控制端基础配置（如已构建过可跳过）
.\scripts\build\build_windows_control_bundle.ps1 -Architecture x64 -VcpkgRoot C:\path\to\vcpkg

# 2) 启用桌面端原生 GStreamer 收流与 DataChannel 控制并编译 mine-teleop-desktop
cmake -S . -B build\windows-control-x64 `
  -DMINE_TELEOP_DESKTOP_NATIVE_RECEIVER=ON `
  -DMINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER=ON `
  "-DPKG_CONFIG_EXECUTABLE=$PkgConfig"

cmake --build build\windows-control-x64 --config Release --target mine-teleop-desktop --parallel 4
```

### 3. 执行 Windows 原生插件检查与冒烟自检

```powershell
.\packaging\windows\run-desktop-native.ps1 `
  -GStreamerRoot 'C:\gstreamer\1.0\msvc_x86_64' `
  -DesktopPath '.\build\windows-control-x64\Release\mine-teleop-desktop.exe' `
  -CheckOnly
```

该脚本会自动校验 `webrtcbin`、`nicesrc`、`dtlsenc`、`srtpdec`、`sctpdec`、`rtph264depay`、`h264parse`、`glimagesink` 及硬解插件（优先 `d3d11h264dec` / `d3d12h264dec`，回退 `avdec_h264`），并运行 `--smoke-test`。

### 4. 启动 Windows 实机控制与长稳测试

```powershell
# 可选：先开启高性能电源配置检查，避免笔记本节能节流
.\packaging\windows\run-high-performance.ps1 -Inspect

# 方式 A：通过 SSH 信令隧道连接车端（媒体与 DataChannel 仍走局域网/5G UDP 直连，configs/driver-console.dev.yaml 无需改动）
# 在另一终端保持：ssh -N -L 8765:127.0.0.1:8765 nvidia@192.168.1.231
.\packaging\windows\run-desktop-native.ps1 `
  -GStreamerRoot 'C:\gstreamer\1.0\msvc_x86_64' `
  -DesktopPath '.\build\windows-control-x64\Release\mine-teleop-desktop.exe' `
  -ConfigPath '.\configs\driver-console.dev.yaml' `
  -VehicleId 'vehicle-001'

# 方式 B：直连远端/云端信令服务（先在 YAML 的 cloud 段配置对应的 auth_url: https://<host>/auth 与 signaling_url: wss://<host>/signaling）
.\packaging\windows\run-desktop-native.ps1 `
  -GStreamerRoot 'C:\gstreamer\1.0\msvc_x86_64' `
  -DesktopPath '.\build\windows-control-x64\Release\mine-teleop-desktop.exe' `
  -ConfigPath '.\configs\driver-console.yaml' `
  -VehicleId 'vehicle-001'
```

**Windows 运行说明**：
- 启动后打开单窗口 **MineTeleop 遥控驾驶台**（底层内嵌 Microsoft Edge WebView2 渲染登录、自动默认限幅同步与右上角 **限幅参数** 调整、仪表盘、CAN 状态与 3D 矿卡模型，上层叠加 GStreamer 子 `HWND` 硬件解码画面并按 `#cameras` 视口像素级自动对齐，点击视频画面自动保持键盘驾驶焦点，浏览器侧 `RTCPeerConnection` 已彻底禁用）。
- 支持键盘（`W`/`A`/`S`/`D`/方向键/`Space`/`B`/`E`）及方向盘/手柄输入，20 Hz 控制命令直接由 C++ `DriverConsoleRuntime` 经原生 `GstWebRTCDataChannel` 发送至车端。

---

## 三、实机原生客户端长稳验收基线（Mac ↔ Orin NX）

实机闭环（macOS `mine-teleop-desktop` `--video-backend=native` ↔ Jetson Orin NX 双路 ISX031 `nvv4l2h264enc` 硬编 WebRTC + 20 Hz 原生 C++ `GstWebRTCDataChannel` 直连控制）连续驾驶 **616.96 s（10m17s）** 指标基线：

- **视频收流与渲染**：0 浏览器 WebRTC，`vtdec_hw` 硬件解码 + `glimagesink` `NSView` 子图层直出；`isx031_0` / `isx031_1` 平均 **29.65 fps**（各解码 18,510 帧，GL 上屏 18,507 / 18,508 帧，连续异常计数 `0`）。
- **原生 DataChannel 控制**：`direct_udp=true`，全程锁定 `active_path="dc"`（发送尝试 11,911 包 / 入队 11,911 包 / 积压 `0` / 错误 `0`），控制闭环 RTT **min 4 ms / p50 8 ms / p95 12 ms / p99 14 ms / max 23 ms**。
- **全动作与安全状态机**：完成 21 轮 394 步全部 10 种驾驶动作（前、后、左、右、左前、右前、左后、右后、`Space` 缓刹、`B` 急刹）且非零执行量 100% 校验通过；2,397 次采样 **100% `CONTROL_ACTIVE`**（`HOLD=0`、`TIMEOUT_BRAKE=0`、`ESTOP=0`、`FAULT=0`）。
