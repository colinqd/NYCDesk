# Linux 主控端（Flutter 桌面壳）

- 状态：**代码与单测完成，`flutter build linux` 未验**（本机 Windows + WSL 无 GTK 开发包，见 §5）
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

## 2. 依赖

```bash
sudo apt-get install -y clang cmake ninja-build pkg-config libgtk-3-dev liblzma-dev
```

另外需要：

- Flutter SDK（3.29.x，`flutter config --enable-linux-desktop`）
- 已构建好的 `libnycdesk_ffi.so`（见 `docs/linux-host.md` §2：同一次
  `cmake --build build/linux_host` 就产出它）

## 3. 构建（一条命令）

```bash
# 1) 先出 FFI 库（放 bundle 期望的位置）
cmake -S native/host -B build/linux_host -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DNYCDESK_OPENH264_ROOT="$HOME/oh264/prefix/usr" \
  && cmake --build build/linux_host -j"$(nproc)"

# 2) 再出桌面壳
cd apps/desktop_ui
flutter pub get
flutter build linux --release -d linux
```

产物：`apps/desktop_ui/build/linux/x64/release/bundle/nycdesk_desktop_ui`，同目录下必须
有 `libnycdesk_ffi.so`（`apps/desktop_ui/linux/CMakeLists.txt` 会把它拷进 bundle 根；
库不在 `build/linux_host/` 时用 `-DNYCDESK_FFI_SO=<路径>` 指过去）。

## 4. 启动

```bash
# 被控端（另一台机器或本机，见 docs/linux-host.md §3）
./build/linux_host/nycdesk_host --listen 0.0.0.0:7812 --serve --video --fps 30

# 主控端
./apps/desktop_ui/build/linux/x64/release/bundle/nycdesk_desktop_ui
```

在界面上填被控端地址与 `spki_pin`（被控端启动日志里的 `session_tls=on spki_pin=`）。

- 库缺失或 ABI 不匹配时，界面**如实回落**成「后端未接入」的占位，不伪造成功。
- 找不到 `libnycdesk_ffi.so` 时按顺序找：`NYCDESK_FFI_PATH` 环境变量 →
  可执行文件同目录 → 系统库名（`libnycdesk_ffi.so`）。

## 5. 未验证项（如实记录）

| 项 | 状态 | 原因 |
|---|---|---|
| `flutter build linux` | **未验** | 本机是 Windows；WSL Ubuntu 22.04 缺 GTK3 开发包，`pkg-config --modversion gtk+-3.0` 报 `Package gtk+-3.0 was not found`，装包要 sudo。运行器与 `CMakeLists.txt` 按 Flutter 3.29.3 模板写就，但没在 Linux 上真正编出 bundle |
| Linux 上「取帧 → 上屏」端到端 | **未验** | 同上：没有可运行的 Linux bundle。FFI 语义由 `frame_pull_test.dart`（假源 + 布局/时序断言）与 `ffi_linux_smoke`（真 `.so` 的 C++ 侧烟测）钉住，但两者都不是「真窗口里看到远端画面」 |
| `flutter analyze` / `flutter test` | **已验（Windows 宿主）** | `analyze` → `No issues found!`；`test` → `394 passed, 1 skipped`。Dart 代码与平台无关，但**跑在 Windows 宿主上**，Linux 宿主没跑过 |

WSL 里跑 `flutter analyze` 会得到几千条 `Target of URI doesn't exist`：那是
`.dart_tool/package_config.json` 里写的是 Windows 路径（`file:///C:/...`）导致的环境问题，
不是代码问题 —— 换宿主跑 Flutter 前要重新 `flutter pub get`，否则连生成物都可能被改坏。
