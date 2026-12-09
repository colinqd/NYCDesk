# Linux 主控端（Flutter 桌面壳）

- 状态：**`flutter build linux --release` 已在 WSL2 实测通过（2026-12-09, NYCD-195）**；
  壳能起、能连 Windows 被控端（TLS 1.3 + SRP），FFI 侧拿到的是**正确画面**（解码帧
  平均 RGB 与 stimulus 一致）。**窗口里"肉眼看得到"这一步仍 `DEFERRED`**，原因与手工三步见 §5。
- 壳：`apps/desktop_ui`（与 Windows 同一份 Dart 代码，平台门禁在
  `lib/native/desktop_native.dart`）
- 运行器：`apps/desktop_ui/linux/`（Flutter 3.29.3 模板 + `libnycdesk_ffi.so` 打包）
- 视频：**CPU 帧**（`lib/native/frame_pull.dart` → `nycdesk_frame_copy` → `RawImage`）

---

## 1. 为什么 Linux 上视频走 CPU 而不是纹理

Flutter 的 Linux embedder **不对外暴露外部纹理**：没有 `TextureRegistrar` 的像素纹理接口，
`Texture(textureId:)` 在 Linux 上拿不到远端画面。所以 Linux 只能：

```
被控端 H.264 → 主控端 OpenH264 解码（NV12）→ Nv12ToRgba（common）→ FFI 拷出 RGBA
             → Dart decodeImageFromPixels → RawImage
```

这是对「帧不得经过 Flutter 图像管线」纪律的**已知偏离**：没有外部纹理就没有第二条路。
Dart 侧刻意绕开 Widget 层的图片缓存（`FramePull` 自己 dispose 旧 `ui.Image`），
并用 `sequence` 判断有没有新帧，避免重复上屏。

**2026-12-09 修掉的白屏**：`session_shell_page.dart` 的 `_buildVideo` 原来先判
`textureId`、再判 `cpuFrames`。Linux 的 `nycdesk_texture_create` **其实会成功**
（`CpuVideoRenderer::Init` 不看句柄），gateway 于是把一个 token 当 `textureId` 带回来，
页面走 `Texture(token)` 分支——引擎里没有这份纹理，画出来是一块纯色。
现在 `cpuFrames` 非空时优先走 `RawImage`；Windows 的 `cpuFrames` 恒为 `null`，行为不变。

## 2. 依赖

```bash
sudo apt-get install -y clang cmake ninja-build pkg-config libgtk-3-dev liblzma-dev \
    libx11-dev libxrandr-dev libxext-dev libxtst-dev libssl-dev libva-dev
```

| 依赖 | 用途 | 说明 |
|---|---|---|
| `libgtk-3-dev` | Flutter Linux 运行器 | 缺它 `flutter build linux` 在 configure 期就停 |
| `liblzma-dev` | Flutter runner 的解压依赖 | 缺它链接失败 |
| `libx11-dev/libxrandr-dev/libxext-dev/libxtst-dev` | 平台层（抓屏/屏表/注入） | 与 `docs/linux-host.md` 表同源 |
| `libva-dev` | `platform_caps` 探测 | `native/linux_media` 的 configure 期 REQUIRED |
| `libssl-dev` | 会话通道 TLS 1.3 | |
| Xvfb + `xdotool` + ImageMagick(`import`/`xwd`) | **验证用**（不参与构建） | 视觉验证在 Xvfb 里跑，不碰 WSLg |

另外需要：

- Flutter SDK（3.29.x，`flutter config --enable-linux-desktop`）。**所有 flutter 命令都要带
  `--no-version-check`**：否则它会在 WSL 里 `git fetch` GitHub，网络受限时直接失败。
- 已构建好的 `libnycdesk_ffi.so`（同一次 `cmake --build build/linux_host` 就产出它）。

## 3. 构建（实测命令与产物）

```bash
# 1) 先出 FFI 库（放 bundle 期望的位置）
cmake -S native/host -B build/linux_host -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DNYCDESK_OPENH264_ROOT="$HOME/oh264/usr" \
  && cmake --build build/linux_host -j"$(nproc)"

# 2) 再出桌面壳（换宿主后必须先 pub get：Windows 留下的 package_config 里是 C:/ 路径）
cd apps/desktop_ui
flutter --no-version-check pub get
flutter --no-version-check build linux --release
```

2026-12-09 实测（WSL2 Ubuntu 22.04，16 核，Release）：

| 产物 | sha256（前 16 位） |
|---|---|
| `apps/desktop_ui/build/linux/x64/release/bundle/nycdesk_desktop_ui` | `fbd1b9472398932c` |
| 同目录 `libnycdesk_ffi.so` | `72cd11a0aa5919b0` |

`apps/desktop_ui/linux/CMakeLists.txt` 会把 `build/linux_host/libnycdesk_ffi.so` 拷进 bundle 根；
库不在那儿时用 `-DNYCDESK_FFI_SO=<路径>` 指过去。

## 4. 启动

```bash
# 被控端（另一台机器或本机，见 docs/linux-host.md §3）——自动化只能用 --echo-only
./build/linux_host/nycdesk_host --listen 0.0.0.0:7812 --serve --video --fps 30 --echo-only \
    --require-code 310002

# 主控端
./apps/desktop_ui/build/linux/x64/release/bundle/nycdesk_desktop_ui
```

在界面上填被控端地址与配对码；`spki_pin` 可以留空（空 pin = 身份交给配对码，见 §5）。
进程里自动连接：`NYCDESK_AUTOCONNECT=<host>:<port>:<code>`（信令方式写
`<code>@<server>:<port>`），只用于交互式目测，缺省时行为完全不变。

- 库缺失或 ABI 不匹配时，界面**如实回落**成「后端未接入」的占位，不伪造成功。
- 找不到 `libnycdesk_ffi.so` 时按顺序找：`NYCDESK_FFI_PATH` 环境变量 →
  可执行文件同目录 → 系统库名（`libnycdesk_ffi.so`）。

### 4.1 WSL 里跑的两个坑（2026-12-09 实测）

1. **`WAYLAND_DISPLAY=wayland-0` 会让窗口开到用户的真实桌面**。WSL 默认注入 WSLg 的
   Wayland socket，GTK 会选 Wayland 后端——只设 `DISPLAY=:98` 没用，窗口不在 Xvfb 里。
   跑验证必须同时 `unset WAYLAND_DISPLAY` 且 `export GDK_BACKEND=x11`。
2. **`.dart_tool/package_config.json` 里是 Windows 路径**（`file:///C:/...`）：直接把
   Windows 工作区 rsync 进 WSL 后，`flutter analyze/build` 会满屏 `Target of URI doesn't exist`。
   换宿主先 `flutter --no-version-check pub get`。

## 5. 验证记录（2026-12-09，NYCD-195）

| 项 | 状态 | 数字 / 证据 |
|---|---|---|
| `flutter build linux --release` | **已验** | 见 §3 的产物与 sha；WSL2 Ubuntu 22.04 |
| WSL 里 `flutter test -j 1` | 见报告 | 命令：`cd apps/desktop_ui && flutter --no-version-check test -j 1` |
| 壳起得来、连得上 Windows 被控端 | **已验** | Xvfb `:98` 里启动 bundle，日志出现 `session_tls=1.3`、`srp_ok`、`session.start`；被控端是 `--echo-only` |
| FFI 真的拿到画面（不是空帧） | **已验** | 壳内解码帧 `1280x720`、`stride=5120`，首帧平均 RGB **69,123,125**，与 stimulus BMP 的平均值 **69.7,123.6,125.7** 对得上 |
| 窗口里肉眼看到远端画面 | **DEFERRED** | Xvfb 里 `import -window` / `xwd` 抓到的窗口是应用 UI（侧栏 + 浅底 + 画面占位），**抓不到那块黑背板与视频**；连续 20 次每秒抓图，窗口内容逐像素几乎不变（3 秒内只有 94 个像素变化），说明这条 Xvfb 通道上的抓图不能证明"上屏"。真机桌面（有 WM/合成器）待手工确认 |
| 主控端 UI 走查（连接卡/设置/被控端页） | **DEFERRED** | 同上：壳的窗口在 Xvfb 里能渲染首帧，但后续重绘抓不到，UI 走查无法给出可信证据 |

**三步手工验法（真 Linux 桌面，10 分钟）**

1. 在被控端（Windows）跑：`nycdesk_host.exe --listen 0.0.0.0:7812 --serve --echo-only --video --fps 30 --require-code 310002`，
   记下日志里 `spki_pin=`。
2. 在真 Linux 桌面（有 Xorg/Wayland 会话）跑 `flutter --no-version-check build linux --release`，
   然后直接双击/命令行启动 bundle 里的 `nycdesk_desktop_ui`，在连接卡里填 `<被控端IP>:7812`、
   码 `310002`、pin 留空，点连接。
3. 期望：会话页中央出现一块黑背板，里面是 Windows 端的全屏画面（当前是 stimulus/桌面），
   30 fps 左右不卡顿；用 `import -window $(xdotool search --name '^NYCDesk$') /tmp/shot.png` 抓图，
   `/tmp/shot.png` 里背板区域的平均 RGB 应接近被控端画面，而不是一片单色。

**已知未修**：常驻会话的接收预算是 `NYCDESK_RECEIVE_SEC`，缺省等于 `--timeout`（15 s），
所以壳每 15 秒会结束并重连一次（`client: 到达接收时长上限`）。目测时给
`NYCDESK_RECEIVE_SEC=600` 可以避免这段抖动；默认值要不要改属于产品决定，本批没动。
