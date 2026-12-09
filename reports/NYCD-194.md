# NYCD-194 Linux 被控端 × 桌面主控端 交叉验证（W→L / L↔L）

- 分支：`nycd194`
- 环境：Windows 10 主机 + WSL2 Ubuntu 22.04（GCC 11.4，16 核）；被控端跑在 **Xvfb `:99`**，
  主控端两个形态：WSL 里的 `nycdesk_client`（L↔L）与 Windows 的 `nycdesk_client.exe`（W→L）
- 日期：2026-12-09

## 1. 结论

**两个方向都通了，且证据来自目标那一侧的独立观察者**：一条命令
`bash tools/test/e2e/linux_host_matrix_e2e.sh` 连跑两轮，两轮都是 `RESULT: PASS`
（每方向 7 格 PASS + 2 格如实 DEFERRED）。途中修掉 4 个真缺陷：3 个「只在 Linux 构建里成立」
的断裂（Linux 工程根本建不出来 / 建的 .so 加载即炸 / ABI 守卫停在旧版本）和 1 个产品缺陷
（X server 一重启，宿主被 Xlib 的默认 IO 错误处理器 `exit(1)` 带走）。

| 方向 | TLS | 视频 | 鼠标 | 键盘 | 音频 | 文件 | 剪贴板 | 重连 | 分辨率 |
|---|---|---|---|---|---|---|---|---|---|
| **L↔L**（WSL 主控 → WSL 被控） | PASS | PASS | PASS | PASS | DEFERRED（无设备） | PASS | DEFERRED（协议无消息） | PASS | PASS |
| **W→L**（Windows 主控 → WSL 被控） | PASS | PASS | PASS | PASS | DEFERRED（无设备） | PASS | DEFERRED（协议无消息） | PASS | PASS |

每格的证据文件都在 `~/.capy/work/nycd-194/matrix/<时间戳>/`（两轮：`20261209-090923`、
`20261209-091246`）；下表里的文件名是该目录下的。

| 格 | 数字（L↔L / W→L） | 证据 |
|---|---|---|
| TLS + 配对码 | 对码 `session_tls=1.3` + `srp_ok`、rc=0；错码 rc=1 且 `srp_failed code=AUTH_FAILED`（**不是** `SRP_TIMEOUT`） | `tls-good-*.log`、`tls-bad-*.log` |
| 视频 | 300 帧、丢帧 0、fps **30.0 / 28.2**；落帧 vs 基准 **PSNR_Y 54.60 / 54.59 dB**、**SSIM_Y 0.9999**、non_black 1.0000（阈值 40 dB / 0.995 / 丢帧 0 / fps±20%） | `frame-*.bmp`、`video-*.log` |
| 鼠标 | `x_norm=y_norm=2500` → `xev` 读到 `ButtonPress root:(480,270)`、`xdotool` 同为 480,270（1920×1080 的 25%） | `xev-*.log`、`mouse-*.log` |
| 键盘 | 扫描码敲 `nycd194`+Enter，xterm 里 `read` 读回 `nycd194` | `kbd-*.txt`、`kbd-client-*.log` |
| 文本 | `--text-script` 送 `nycd194-中文`，读回逐字节相等（借 keycode + keysym 那条注入路径，含非 ASCII） | `text-*.txt`、`text-client-*.log` |
| 音频 | **DEFERRED**：`/dev/snd` 不存在、无 `pactl`，且平台层自己报 `audio_backend platform=linux supported=0 reason=pipewire_not_implemented` | `audio-*.log` |
| 文件 | 双向 1 MB / 10 MB，两端 sha256 相同 | `recv-*/`、`back-*/`、`file-*.log` |
| 剪贴板 | **DEFERRED**：`protocol/schema` 里没有剪贴板消息（命中 0 处），只有 `capabilities` 里的字符串 | `grep -rciI 'session\.clipboard\|clipboard_set\|clipboard_get' protocol/schema` |
| 重连 | 主控端按住 Ctrl 时被 `kill -9`：宿主存活、第二会话收满 10 帧、`xev` 里该 Ctrl **按下 1 次、抬起 1 次**（宿主在会话消失时真的抬了键） | `xev-rel-*.log`、`reconnect-second-*.log` |
| 分辨率 | 运行中把 Xvfb 换成 1280×720（X server 重启）：宿主**存活**、新会话帧 1280×720、`PSNR 53.90 dB`、`x_norm=2500` 落在 **(320,180)**（注入也重开了连接） | `res-*.log`、`frame-*-1280x720.bmp`、`res-input-*.log` |

## 2. 修了什么

### 2.1 Linux 宿主工程建不出来：`ffi_linux_smoke` 缺 `tests/support` include

- **症状**：`cmake --build build/linux_host` 在编译 `ffi_linux_smoke.cpp` 时
  `fatal error: ffi_status_contract.hpp: No such file or directory`，整个 Linux 构建停在这里。
- **根因**：NYCD-181 把公共夹具抽到 `tests/support/ffi_status_contract.hpp`，改了
  `native/CMakeLists.txt` 与 `native/win_media/CMakeLists.txt`，**没改 `native/host/CMakeLists.txt`**
  这个只在 Linux 上用到的 target。
- **为什么以前没发现**：`tools/ci/runall.py` 不编译任何 C++；MinGW 的 preset 只编
  `native/CMakeLists.txt`（common）；MSVC 编的是 win_media。`native/host` 只在 WSL 里有人手跑，
  而 NYCD-181 之后没有人再跑过 WSL 构建。
- **改法**：给 `ffi_linux_smoke` 补上 `${...}/tests/support`（`native/host/CMakeLists.txt`）。
- **证据**：见 §4 的 WSL 构建输出。

### 2.2 `nycdesk_client` 链接失败、`libnycdesk_ffi.so` 带未定义符号（Linux 桌面壳会加载失败）

- **症状**：修完 2.1 后链接期报
  `undefined reference to nycdesk::signaling::ResolveViaSignaling(...)` 与 `MakeClientPunchSource(...)`；
  `nycdesk_client` 建不出来。而 `libnycdesk_ffi.so` **「成功」出产**，`nm -D --undefined-only` 里
  仍有这两个符号 —— dlopen 才会炸，桌面壳在 Linux 上等于加载不了 FFI。
- **根因**：`native/host/CMakeLists.txt` 的「薄壳专用 common 源文件」清单只列了
  `signaling_client.cpp` 与 `relay.cpp`；NYCD-166/178 往 Windows 侧 `win_media` 的同一份清单里加了
  `punch_source.cpp`、`session_bootstrap.cpp`，Linux 侧没跟上，两份清单从此不一致。
  `.so` 能出产是因为共享库链接默认允许未定义符号（`--allow-shlib-undefined`），把问题推迟到加载期。
- **为什么以前没发现**：同上——Linux 工程不在任何门禁里，`.so` 的「链接成功」看起来是绿的。
- **改法**：把两个源文件补进 Linux 侧的同一份清单，并在注释里写清「两边必须同一份清单」。
- **证据**：`nm -D --undefined-only build/linux_host/libnycdesk_ffi.so | c++filt | grep -c 'signaling::'`
  → 修前 **2**，修后 **0**；`nycdesk_client` 链接成功。

### 2.3 两处「升 ABI 必须来改这里」的字面量停在 1.20.0

- **症状**：`ffi_linux_smoke` 红：`abi=0x00010015 version=1.21.0` 但断言写死 `1.19.0`。
- **根因**：NYCD-178 把 ABI 升到 v1.21（`NYCDESK_FFI_ABI 0x00010015`、`kVersionString "1.21.0"`），
  两处「第二个独立说法」——Linux 的 `ffi_linux_smoke.cpp` 与 Windows 的 `ffi_smoke_test.cpp`——都没改。
- **为什么以前没发现**：这两条用例分别在 MSVC 构建与 WSL 构建里跑，而两者都不在门禁里；
  Linux 这一侧自 2.1 起根本编不出来，等于守卫彻底失效。
- **改法**：两处都改成 1.21.0 / `0x00010015`，并在 Windows 那份的 ABI 对照表里补一行 v1.21 的来历。
  **没有削弱断言**：仍然是「精确相等」，升版本不进这里就继续红。
- **证据**：Windows 侧本次未跑 MSVC（见 §5），Linux 侧 `ctest -R ffi_linux_smoke` PASS。

### 2.4 产品缺陷：X server 一重启，宿主被 Xlib `exit(1)` 带走

- **症状**：`Xvfb :99` 被杀掉重启成另一尺寸后，宿主进程直接消失，日志只剩
  `XIO: fatal IO error 0 (Success) on X server ":99"`；新会话 `frames=0`，实例锁/会话身份/
  正按着的键一起断在半路，用户看到的是「控制端断开」。
- **根因**：Xlib 的默认 IO 错误处理器是 `exit(1)`。宿主（捕获与注入两个后端各持一条 X 连接）
  没有接管它，于是「显示服务消失」被翻译成「进程退出」。
- **为什么以前没发现**：所有 Linux 侧验证都跑在**一个从头到尾不死**的 Xvfb 上（ctest 的
  `x11_*` 用例也在同一个 server 生命周期内），从来没人把 X server 从宿主脚下拿走。这次任务书
  要求「分辨率变化」，才第一次出现「X server 重启」这个场景。
- **改法**：新增 `native/linux_media/x11_io_guard.{hpp,cpp}`：
  1. 装自己的 `XSetIOErrorHandler`，把「连接已死」表达成一次 **`siglongjmp`** 回到调用方预先
     用 `sigsetjmp` 埋好的点（Xlib 的这个处理器**不允许返回**，返回即 exit），并按线程隔离
     （跳回点必须是同线程的），每次死连接 +1 一个代数；
  2. 捕获后端在下一次会话 `Init` 重开连接（宿主每条会话都会 `Init`，顺带重新枚举屏表，
     所以新尺寸自然生效），死连接上不发任何请求、也不 `XCloseDisplay`；
  3. 注入后端在 `EnsureOpen` 里退避 1 s 重开并重建屏表映射。
  没有装 Guard 的路径仍走 Xlib 默认行为（打印后退出）——那说明还有一处没覆盖，静默继续只会更坏。
- **证据**：同一实验改前/改后（`res-l-l.log` / `res-input-l-l.log`）：
  改前宿主 `XIO: fatal IO error` 退出、第二会话 `frames=0`；改后宿主存活、帧 1280×720、
  `x_norm=2500` 落在 (320,180)。**我怎么让它红过**：不装 Guard 时这条用例必红（就是本批第一次
  跑出来的形态，见上面「改前」）；装 Guard 但不重开连接时也是红的（死连接上 `Acquire` 返回
  `IoError`、`frames=0`）。

### 2.5 测试脚本自身的三个「假检查」（记录在案，因为它们正是本仓库最怕的形态）

| 踩到的坑 | 现象 | 处置 |
|---|---|---|
| 用 `sed 's/.*frames=\([0-9]*\).*/\1/p'` 解析 `video_rx frames=300 ... keyframes=6` | greedy 命中 `keyframes=`，300 帧被读成 6 帧 | 改 `field()` 按字段名精确取 |
| 用 `import -window root` 校验「基准图铺上去了」 | **截图动作本身会把 root 弄黑**：之后宿主每一帧 `non_black=0.0000`；顺序对照 S1/S3（不截图）绿、S2/S4（截图）黑 | 删掉这条检查，改用**被测链路**收 4 帧看 `non_black_ratio`，不足就重铺 |
| WSL 启动 Windows exe 时 `env NYCDESK_ALLOW_INJECT=1` | interop 进程拿不到 WSL 的环境变量，客户端报「需要 NYCDESK_ALLOW_INJECT=1，已拒绝」 | 现场生成 `.cmd` 在 Windows 侧 `set` 后再调 exe；且 `cmd.exe` 不能以 `\\wsl.localhost\...` 为 cwd，产物目录改落在 `C:` |

## 3. 仍未做 / 做不了的

| 项 | 状态 | 原因 | 三步手工验法 |
|---|---|---|---|
| 音频 | **DEFERRED（无设备）** | WSL2 没有 PulseAudio/PipeWire 设备（`/dev/snd` 不存在、无 `pactl`），且平台层自身返回 `audio_backend ... reason=pipewire_not_implemented` | ①在有声卡的 Linux 桌面上 `pactl info` 有输出；②宿主加 `--allow-audio` 起，日志出现 `audio_list allowed=1 devices≥1`；③主控端 `--recv-audio` 收流并听声 |
| 剪贴板 | **DEFERRED（协议无消息）** | `protocol/schema` 里没有剪贴板族消息，只有 `capabilities` 里的字符串 `clipboard` | ①先按 schema+codegen 加消息（需要 Captain 拍板的协议扩展）；②宿主接 X11 selection；③两端往返文本 |
| 真实 Linux 桌面（非 Xvfb） | **未验** | 本批只在 Xvfb 上跑，没有真机桌面 | ①真实桌面上起宿主 + `--allow-input`；②主控端拖窗/打字；③用 `xev` 或目标程序读回 |
| Wayland 会话 | **仍未验**（沿用 docs/linux-host.md §9） | rootless Xwayland 下根窗口无画面 | 见 docs/linux-host.md §9 |
| MSVC 侧 `ffi_smoke` 复跑 | **未验** | 本批没跑 MSVC 全量（改了它的字面量，但未在本机构建验证） | ①`bash tools/build/build_win_media.sh`；②`ctest --test-dir build/win_media -R ffi_smoke`；③期望 `abi=0x00010015 version=1.21.0` |

## 4. 回归数字

| 项 | 结果 | 说明 |
|---|---|---|
| WSL2 构建（`native/host`，Release + `-Wall -Wextra -Wpedantic -Werror`） | **成功、0 告警**；`nycdesk_host` / `nycdesk_client` / `libnycdesk_ffi.so` 三个产物齐 | `-DNYCDESK_OPENH264_ROOT=$HOME/oh264/usr` |
| WSL2 `ctest --test-dir build/linux_host`（`DISPLAY=:99 NYCDESK_REQUIRE_X11=1`） | **15/15** | 修前 14/15（`ffi_linux_smoke` 红） |
| `nm -D --undefined-only libnycdesk_ffi.so \| grep -c signaling::` | **0**（修前 2） | FFI 可加载 |
| `python tools/ci/runall.py` | **10/10 PASS** | dup `ratio=0.014431`、`cap=21602`、`tokens=20783/1440144`、**headroom=819**（本批开工前是 806，新增的都是不重复的代码）；`ratchet[stale]`：input_digest 从 `4a68cf852f87` 变 `8d57e149c7f8`，门禁按设计不报警，**没有**改阈值也没有刷基线 |
| `python tools/ci/runall.py --selftest` | **44/44** | |
| MinGW ctest | **未跑** | 本批没有改 `native/common`（只动 `native/linux_media` 与 `native/host/CMakeLists.txt`），按任务书口径不要求 |
| Flutter（Windows `flutter test -j 1` 793/2） | **未跑** | 本批没有改 Dart |
| `tools/test/e2e/linux_host_matrix_e2e.sh` | **连跑两轮 `RESULT: PASS`** | 每轮两个方向各 7 PASS + 2 DEFERRED |

## 5. 三问（对每一处增删）

| 改动 | 必须 | 客户需要 | 缺了达不到要求 |
|---|---|---|---|
| `x11_io_guard.{hpp,cpp}` + 两个 X11 后端接线 | 是 | 是（X/显示服务重启后不用重装、不用人工拉活） | 是（否则「分辨率变化」这条验收在宿主侧必崩） |
| `native/host/CMakeLists.txt` 补 include 与两个信令源文件 | 是 | 否（用户看不到，但少了它 Linux 端根本建不出来） | 是（建不出来 = 没有 Linux 被控端） |
| `ffi_linux_smoke` / `ffi_smoke_test` 的版本字面量 1.20.0 → 1.21.0 | 是 | 否 | 是（守卫失效等于没有守卫） |
| `tools/test/e2e/linux_host_matrix_e2e.sh`（新增 1 个脚本，~500 行） | 是（任务书要求的交付物） | 否（测试工具，不进产品） | 是（没有它就没有可复跑的证据） |
| `docs/linux-host.md`：依赖表补 Xvfb/xterm/xdotool/x11-utils/imagemagick/python3-pil、OpenH264 前缀改正、新增 §10 | 是 | 是（照旧文档装依赖会 configure 期 FATAL；前缀写错就找不到 OpenH264） | 否（不影响运行，但影响「能不能复现」） |
| `DOC/STATUS.md` 新增一行 + G4 行口径 | 是 | 否 | 否 |

## 6. 复跑方式

```bash
# WSL2 里
rsync -a --delete --exclude .git --exclude build \
  /mnt/c/Users/DHL/.capy/worktrees/jam_01M9AS07EWCG7KZ5G7HTQ1CXB8/repo/ ~/nycdesk-194/
cd ~/nycdesk-194
cmake -S native/host -B build/linux_host -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DNYCDESK_OPENH264_ROOT="$HOME/oh264/usr" && cmake --build build/linux_host -j16
bash tools/test/e2e/linux_host_matrix_e2e.sh          # 两个方向；退出码 0 = 无 FAIL
```
