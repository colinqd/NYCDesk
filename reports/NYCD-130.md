# NYCD-130：WSL2 + xfce4 里的 Linux 端互控验收

- 线程：NYCD-130（Captain 派工）
- 日期：2026-12-04（Asia/Shanghai）
- 基线提交：`ced575c1`（`main`，工作树 `git -C /mnt/d/MyProg/NYCDesk worktree add` 出来的副本）
- 本次分支：`nycd-130/linux-wsl-diagnostics`，代码提交 `9d348b0b`（其后一提交只加本报告）
- **不 push、不开 PR**（按 CREW 第 4 条）
- 主机：Windows 11 `DHL`，WSL2 `Ubuntu-22.04`（内核 `6.18.58.1-microsoft-standard-WSL2`），WSLg 1.0.79

## 0. 结论（先看这五条）

1. **Linux 被控端在这台机器上编得出来、起得来，端到端能连通**：Windows 主控 → WSL 里的
   `nycdesk_host`，TLS 1.3 + SRP-6a 建链、**fps 14.8 / decode_errors 0 / dropped 0**、
   键鼠真落到目标窗口（字符级证据见 §6.4）。
2. **但 WSLg 的 `:0`（也就是用户 xfce4 会用的那个显示）抓不到画面**：WSLg 跑的是
   **rootless Xwayland**，根窗口里没有画面 —— `XGetImage(root)` 直接 `BadMatch`，
   产品走的 `XShmGetImage(root)` 会「成功」地交回一张全零图。Windows 主控首帧 BMP
   `mean=0 max=0 colors=1`（1920×1080 全黑），而宿主仍报 `capture_degraded=0`。
   **这不是用户装错了，是 X11 抓根窗口这条模型在 Wayland/Xwayland 上的固有缺口**（§8 待排期 1）。
3. **能用、且已实测的调试路子是 Xvfb**：`Xvfb :130 -screen 0 1600x900x24` + `DISPLAY=:130`
   跑同一批二进制，`ctest` **15/15 全过**（含 `x11_capture`、`xtest`、`media_engine`），
   端到端首帧 `mean=0.355 colors=65`（真画面）。§10 给了复用步骤。
4. **注入（XTest）在 WSLg 上本身是好的**：`XTestFakeMotionEvent` 到 `(0,0)`/`(1919,1079)`
   都零误差；`xtest` 套件 13 例，隔离复跑 6 次全绿。抓不到画面 ≠ 控不了。
5. **反向「Linux 作主控」如实写「未做」**：Linux 主控端的**本机输入采集**没实现
   （`native/linux_media/local_input_linux.cpp:30` 返回 `NotSupported`），Flutter Linux GUI 本轮未构建。
   只验到「Linux 能当观看端」：Linux CLI 客户端连 Windows 宿主，TLS 1.3 互通、
   收到 1920×1080 真桌面帧（`decode_errors=0`）。

## 1. 环境清单（装了什么、没装什么）

### 1.1 摸到的

| 项 | 版本/状态 | 来源 |
|---|---|---|
| 编译器 | `g++ (Ubuntu 11.4.0-1ubuntu1~22.04.3)`，`clang 14.0.0` | 已装 |
| 构建 | `cmake 3.22.1`、`ninja 1.10.1`、`pkg-config 0.29.2` | 已装 |
| X11 开发包 | `libx11-dev 1.7.5`、`libxext-dev 1.3.4`、`libxrandr-dev 1.5.2`、`libxtst-dev 1.2.3`、`libxfixes-dev 6.0`、`libxcomposite-dev 0.4.5` | 已装（这台机器有 ROS，依赖很全） |
| VA-API | `libva-dev 2.14.0`（pkg-config `libva 1.14.0`、`libva-drm`） | 已装 |
| OpenSSL | `libssl-dev 3.0.2` | 已装 |
| OpenH264 | **系统包未装**；用 `~/oh264/usr` 下 `dpkg -x` 解出来的 2.2.0+dfsg-2（上一个线程留的私有前缀） | `NYCDESK_OPENH264_ROOT` |
| X 工具 | `xdpyinfo` `xrandr` `xwininfo` `xwd` `xdotool` `xev` `xterm` `xev` `ImageMagick(convert)` `Xvfb 21.1.4` 都在 | 已装 |
| 缺 | `ffmpeg`（不需要，BMP/PNG 用 `convert` 就够） | — |

### 1.2 装了什么

**系统包一个都没装**：`sudo -n true` → `sudo: a password is required`，我没有密码，也没有去动
Windows 侧的开发环境。OpenH264 走仓库已经支持的私有前缀路线：

```
$ ls ~/oh264/usr/lib/x86_64-linux-gnu/
libopenh264.so  libopenh264.so.6  libopenh264.so.2.2.0
$ ls ~/oh264/usr/include/wels/codec_api.h
```

> 建议（不擅自做）：长期用就 `sudo apt install libopenh264-dev`（universe 里有 2.2.0+dfsg-2，
> 候选版本与私有前缀一致），装完把 `-DNYCDESK_OPENH264_ROOT` 去掉，省得每次记 `LD_LIBRARY_PATH`。
> 私有前缀的运行时库要 `LD_LIBRARY_PATH=$HOME/oh264/usr/lib/x86_64-linux-gnu`（ctest 里我给了；
> 宿主实际用不到这条，因为编译期已把 `.so` 路径写进 RPATH 之外的链接行 —— 实测宿主直接起得来）。

### 1.3 桌面会话现状（红线相关）

测试时**用户的 xfce4 会话没有在跑**：

```
$ ps -eo pid,cmd | grep -Ei "xfce|dbus-run|startxfce4" | grep -v grep
（空）
$ DISPLAY=:0 xwininfo -root -children
     3 children:
     0x200027 "Weston WM": ()  10x10+0+0        ← WSLg 自己的
     0x200002 ... 0x200001 ...                  ← Xwayland 内部窗口
```

所以我没有起、也没有碰他的桌面（红线：不 kill、不重启、不改 xfce 配置）。
`:0` 就是 WSLg 的 Xwayland，**他之后自己 `dbus-run-session -- startxfce4` 也还是同一个 X server**，
所以 §5 的抓帧结论对他同样成立（换 WM 不改变根窗口语义，见 §8 待排期 5 的限定）。

## 2. 构建（WSL 内、ext4 上，不落 C:）

源码用 worktree 放到 WSL 自己的文件系统（`/mnt/d` 上构建又慢又脏，也会占 D:）：

```bash
$ git -C /mnt/d/MyProg/NYCDesk worktree add --detach /home/colin/nycd130/src ced575c1
$ cd /home/colin/nycd130/src
$ git switch -c nycd-130/linux-wsl-diagnostics        # 于是主仓 main 不动，分支留在这里
$ cmake -S native/host -B /home/colin/nycd130/build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DNYCDESK_OPENH264_ROOT=$HOME/oh264/usr
-- Found X11: /usr/include
-- linux_media/openh264: prefix /home/colin/oh264/usr
-- linux_media/capture: X11 /usr/include / libva 1.14.0
-- linux_media: GNU 11.4.0 / Release
-- Configuring done
$ cmake --build /home/colin/nycd130/build -j16
[116/116] Linking CXX executable ffi_linux_smoke
real    0m16.037s
```

产物（`/home/colin/nycd130/build/`，12 MB）：

| 文件 | 用途 |
|---|---|
| `nycdesk_host` | Linux 被控端 |
| `nycdesk_client` | Linux 主控端 CLI（本轮用来验「观看端」） |
| `libnycdesk_ffi.so` | Flutter 桌面壳的 FFI 库（本轮未构建 GUI） |
| `linux_media/linux_media_capture_tests`、`linux_media_tests`、`ffi_linux_smoke` | 套件 |

`NYCDESK_LINUX_FLAGS` 带 `-Werror`：**全量构建零告警**（这也是本次改动没被 `-Werror` 拦下的证据）。

## 3. 第 2 项：被控端跑起来（`:0`，用户会话所在的显示）

`--profile test` + 独立身份/实例/设置目录 + 独立端口（**没碰 7812，没占 8443**，8443 上本来就有别人的服务）：

```bash
$ DISPLAY=:0 ./build/nycdesk_host --listen 0.0.0.0:17812 --serve --video --fps 15 \
    --allow-input --print-port --profile test \
    --identity-dir ~/nycd130/identity --instance-dir ~/nycd130/instance \
    --settings-file ~/nycd130/settings/host-settings.json --require-code 130130
host_instance pid=1460 lock=acquired owner_pid=1460 profile=test
camera_authorization=denied reason=no-allow-camera
input_authorization=granted
encoder_cap name=openh264 hardware=0 usable=1 kind=openh264 gop_ctl=0 low_latency=1 bframes_ctl=0
signaling_state state=disabled
port=17812
session_tls=on spki_pin=bd10c1fa86d5f977e63e9fc1a0615994b6824c5472abc197ee291a91a8e9a6e8
auth mode=srp
encoder_choice requested=mf_software actual=openh264
host_state capture_level=x11_shm capture_degraded=0 encoder=openh264
```

`docs/linux-host.md:3` 要求的那四行齐了（`input_authorization=granted` / `port=` / `session_tls=on spki_pin=` / `host_state capture_level=…`）。
`ss -ltn | grep 17812` → `LISTEN 0.0.0.0:17812`。

一次完整会话（Windows 主控连上来 15 秒）后宿主侧：

```
video_tx frames=3 bytes=6232 keyframes=1 forced_idr=0 capture_recoveries=0 ...
video_static enter streak=3 cell_threshold=6 after_frames=3
video_static skipped=153 silent_ms=10192
input_stats applied=1 rejected=0 release_all=1
```

`frames=3 / bytes=6232` —— 因为**抓到的每一帧都是全黑的静态图**，`video_static` 把它当「静止画面」跳过了。
这就是 §0 第 2 条的现场。

两处容易误读的日志，先说清：

- 会话前那两条 `session_tls=failed … error_code=TLS_HANDSHAKE_FAILED`（01:57:44.9 / 01:57:45.5）是
  **我在 Windows 侧做的 `Test-NetConnection -Port 17812` 探活**（连上就关，不握手）。宿主按设计
  「继续监听下一条连接」，不是缺陷。
- `:130` 上那个「60 帧」的会话，宿主侧同时有 `video_live fps=15.1 kbps=208.2 target_kbps=8000`，
  `video_tx frames=60 bytes=116403`；208 kbps 是因为画面里只有一个滚动窗口在动（静止区被跳过），
  不是码率没生效。

## 4. 第 3 项：RandR 屏表 / 捕获 / 注入，逐项实测

### 4.1 `:0`（WSLg，rootless Xwayland）

```
$ xdpyinfo | head
name of display:    :0
vendor release number:    12401012                  X.Org 1.24.1.12
number of extensions:    24
    BIG-REQUESTS Composite DAMAGE DOUBLE-BUFFER GLX MIT-SHM Present RANDR RECORD
    RENDER SECURITY SHAPE SYNC X-Resource XC-MISC XFIXES XFree86-VidModeExtension
    XINERAMA XInputExtension XKEYBOARD XTEST XVideo XWAYLAND
$ xdpyinfo | grep -E "dimensions|depth of root"
  dimensions:    1920x1080 pixels (508x285 millimeters)
  depth of root window:    24 planes
$ xrandr --query
Screen 0: minimum 16 x 16, current 1920 x 1080, maximum 32767 x 32767
rdp-0 connected 1920x1080+0+0 (normal left inverted right x axis y axis) 0mm x 0mm
   1920x1080     59.96*+   …（28 个模式）
$ xrandr --listmonitors
Monitors: 1
 0: +rdp-0 1920/508x1080/286+0+0  rdp-0
```

**屏表：可用**。一块屏 `rdp-0`、1920×1080、原点 (0,0)、物理尺寸 508×286 mm、96dpi（`display_enum.cpp`
要的字段全齐；`x11_display` 套件在 `:0` 上也是绿的）。注意 WSLg 的屏随 RDP 客户端窗口变，所以
分辨率不是固定的（这里 1920×1080 是当前值）。

### 4.2 捕获（`:0`）：**失败，且失败方式最坏的一种**

```
$ xwd -root -out /tmp/root.xwd
X Error of failed request:  BadMatch (invalid parameter attributes)
  Major opcode of failed request:  73 (X_GetImage)
$ DISPLAY=:0 ./linux_media/linux_media_capture_tests --filter=x11_capture
  frame 1920x1080 stride=7680 size=8294400 display_id=1
  TL=(0,0,0) TR=(0,0,0) BL=(0,0,0) BR=(0,0,0)          ← 测试往根窗口画了四色图案，读回来全 0
  FAIL x11_capture_test.cpp:50 CHECK_EQ 失败: top_left.r == 0xFF，实际 0，期望 255
  …（5 处断言失败）
```

- 产品的 SHM 路径：`XShmGetImage` 返回**成功**，交回的是一张全零图（`x11_capture.cpp:283`）；
- 非 SHM 回退路径：`XGetImage` 返回 nullptr（上面那条 `BadMatch`）；
- 只有**应用窗口**读得到：`xwd -id 0x600003`（我自己起的 `xlogo`）→ `mean=0.78 colors=2` 正常；
- Xwayland 的根窗口和它自己的内部窗口（`0x200002`/`0x200001`/`0x200027`）**全部** `BadMatch`。

**首帧是否非全黑的判定方法**（本次统一口径，BMP 是客户端 `--save-frame` 落盘的帧）：

```
$ convert x0-first.bmp -format "size=%wx%h mean=%[fx:mean] max=%[fx:maxima] stddev=%[fx:standard_deviation] colors=%k\n" info:
size=1920x1080 mean=0 max=0 stddev=0 colors=1        ← :0，全黑（colors=1 是关键：整帧只有一个颜色）
```

### 4.3 注入（`:0`）：**可用**

```
$ cat > xtprobe.c   # 只调 XTestFakeMotionEvent + XQueryPointer，见 §10
$ DISPLAY=:0 ./xtprobe
xtest(0,0)     -> ptr=(0,0)
xtest(1,1)     -> ptr=(1,1)
xtest(1919,1079) -> ptr=(1919,1079)
$ DISPLAY=:0 ctest -R "^xtest$"      # 连跑 3 次
100% tests passed, 0 tests failed out of 1   （×3）
```

`xtest` 套件在 `:0` 上 13 例：首轮有一次 `xtest_absolute_motion_lands_on_requested_pixel` 红
（`(0,0) -> (320,240)`，当时指针正停在 `xlogo` 窗口里；同一套件随后 6 次复跑全绿，同一轮里还有一次
`XOpenDisplay 第 1/1 次失败`）。这与 `native/linux_media/README.md` 记的「WSL 上 6 轮 1 轮红、
X server 中途消失」是同一种现象 —— **WSLg 的 X 有抖动，不能当 CI 判据**，本轮复现 1 次。

### 4.4 对照：`Xvfb :130`（同一批二进制、同一个 WSL）

```bash
$ setsid Xvfb :130 -screen 0 1600x900x24 -nolisten tcp &
$ DISPLAY=:130 xrandr --listmonitors
Monitors: 1
 0: +screen 1600/423x900/238+0+0  screen
$ DISPLAY=:130 ctest            # 空桌面
1/15 … 15/15
100% tests passed, 0 tests failed out of 15      Total Test time (real) = 10.10 sec
```

同一批二进制在两个显示上的 A/B：

| 套件 | `:0`（WSLg） | `:130`（Xvfb） |
|---|---|---|
| `x11_display`（RandR 屏表） | Passed | Passed |
| `x11_capture`（抓帧读回像素） | **Failed**（5 处断言，全黑） | Passed（9 例） |
| `xtest`（注入） | Passed（首轮 1 次抖动红） | Passed（13 例） |
| `media_engine` | 未过（抓到的帧全黑，判黑路径失效） | Passed |
| `tls_openssl` / `h264_encoder` / `viewer_cpu` / `frame_scaler_cpu` / `platform_caps` / `capture_toolchain` | Passed | Passed |

**结论口径**：WSL 的「X11 捕获」不是「WSL 特有 bug」，而是「rootless Xwayland 的根窗口里没有画面」
这一条平台事实；WSL 只是把它变成本机可达的最小复现。

## 5. 第 4 项：win ↔ linux 端到端

### 5.1 连接与建链

Windows 主控端：`%LOCALAPPDATA%\Programs\NYCDesk-latest\nycdesk_client.exe`（2026-12-04 09:25 构建）。
地址：**局域网直连**（Windows → WSL 的 eth0 `172.30.108.102:17813`；WSLg/WSL2 NAT 下
`127.0.0.1:17812` 也能通，走的是 WSL 的 localhost 转发 —— 两种都实测 `Test-NetConnection` = True）。

```
client: session_tls=1.3 role=client peer=172.30.108.102:17813 peer_pin=a9fb8b76…511c
client: srp_ok method=srp6a group=rfc5054-2048 role=client
host  : session_tls=1.3 role=host peer_pin=
host  : srp_ok method=srp6a group=rfc5054-2048 role=host peer=nycdesk-client
```

**连上耗时**：客户端进程启动 → 宿主 `session.start` ≈ **595 ms**（T0=1796349652793，
宿主 `session.start`=02:00:55.022 与同轮宿主 `video.tx` 02:00:59.006 对齐后换算；
两机时钟有 ~100 ms 偏差，**这条只能当旁证**）。单机时钟能硬钉的是下面这一条：

**首帧耗时**：宿主 `session.start` → 首包 `video.tx` = **131 / 109 / 146 ms**（3 次 `--frames 1`）。
整链「进程启动 → 首帧落盘」= **646 / 549 / 606 ms**（含 `--help` 基线 75 ms 的进程冷启动）。

### 5.2 画面

```bash
$ nycdesk_client.exe --host 172.30.108.102 --port 17813 --peer-tls-pin a9fb…511c \
    --code 130130 --frames 60 --stats-interval 1 --save-frame …\x130-first.bmp
video_progress elapsed_s=1.0 interval_frames=15 interval_fps=14.9 frames_total=15 frame_gap_p50_ms=76 …
video_progress elapsed_s=3.0 interval_frames=15 interval_fps=14.9 frames_total=45 frame_gap_p50_ms=63 …
video_rx frames=60 bytes=116403 fps=14.8 keyframes=1 dropped=0 drop_overflow=0 drop_timeout=0
         drop_mismatch=0 drop_stream=0 lost=0 late_dropped=0 superseded=0
         decode_errors=0 assemble_errors=0 reconnects=0
         frame_gap_p50_ms=63 frame_gap_p95_ms=79 frame_gap_max_ms=80
```

- **平均 fps = 14.8**（宿主 `--fps 15`），`decode_errors=0`、`dropped=0`、`reconnects=0`；
- 116403 B / 60 帧 ≈ 1.9 KB/帧：`:130` 上只有一个滚动窗口在动，静止区被 `video_content` 跳过，
  这是**要报出来的事实**（不能当成编码效率的证明）；
- 首帧落盘 BMP：`size=1600x900 mean=0.355 max=1 colors=65`；
- **内容对得上**（按我自己窗口的几何裁切比对，`:130` 上布局是 `xterm@+20+20`、`xev@+500+200`、
  滚动 `xterm@+1000+550`、空白桌面）：

| 裁切区域 | mean | colors |
|---|---|---|
| `484x316+20+20`（xterm 白底） | 0.988 | 29 |
| `400x300+500+200`（xev 窗口） | 0.978 | 17 |
| `364x264+1000+550`（滚动 xterm） | 0.921 | 65 |
| `200x100+1400+100`（空白根窗口） | 0 | 1 |

### 5.3 鼠标：一条真实动作的落点证据

客户端回放（`--input-script`，一行一条 NDJSON，格式同 `tools/test/e2e/w_w_input_e2e.ps1:141`）：

```
{"kind":"MouseMove","seq":1,"x_norm":4377,"y_norm":3893}
{"kind":"MouseButton","seq":2,"button":"Left","down":true}
{"kind":"MouseButton","seq":3,"button":"Left","down":false}
```

注入目标是**我自己起的 `xev` 窗口**（`xev -name nycdmouse -geometry 400x300+500+200`），
它把收到的事件打在自己日志里：

```
$ DISPLAY=:130 xdotool getmouselocation
x:700 y:350 screen:0 window:0
$ grep -A3 ButtonPress logs/xev.log
MotionNotify event, serial 28, window 0x400001, (198,148), root:(700,350), state 0x0
ButtonPress   event, serial 28, window 0x400001, (198,148), root:(700,350), state 0x0, button 1
ButtonRelease event, serial 28, window 0x400001, (198,148), root:(700,350), state 0x100, button 1
```

归一 (4377,3893)/10000 → 1600×900 的 (700,350)：**与 `DisplayMap` 的 `(w-1)` 取整规则一致，误差 0**
（窗口内 (198,148) 是去掉 2px 边框的窗口坐标）。

### 5.4 键盘：一条真实动作的**字符**证据（不看注入计数）

键盘目标是我自己的 `xterm`，里面跑 `stty -icanon -echo; dd bs=1 count=3 of=…/typed3.txt`，
回放 set-1 扫描码 `48`(b) / `46`(c) / `32`(d)：

```
$ nycdesk_client.exe … --input-script keys3.ndjson
{"input_script":{"lines":6,"sent":6,"failed":0,"echoed":0,…}}
$ od -c typed3.txt
0000000   b   c   d
0000003
```

对照（证明夹具本身能收到字符）：`DISPLAY=:130 xdotool key a` → 同法子窗口的 `typed2.txt` = `a`。

两处**必须说清的口径**：

1. 第一次跑键盘时 `typed.txt` 是 0 字节 —— 原因是我的夹具用了**规范模式**的 pty，`dd bs=1` 要等换行；
   换成 `stty -icanon` 后成立。**不是产品问题**，写在这里免得下次又被当成「按键没到」。
2. 客户端回放输入需要 `NYCDESK_ALLOW_INJECT=1`（`docs/test-injection-gate.md` 的产品闸门），
   不给时客户端直接拒绝（`client: 输入/文本回放需要 NYCDESK_ALLOW_INJECT=1`，exit 2）。
   注入目标全程是 **Xvfb `:130` 上的自有窗口**，用户的 `:0` 一个事件都没收到。

### 5.5 反向（Linux 作主控 → Windows 被控）：**未做**，只做到「观看端」

**如实口径**：Linux 主控端不完整 —— 本机输入采集没实现
（`native/linux_media/local_input_linux.cpp:1` 头注释「本版不提供平台采集」，`:30` `return Status::NotSupported;`），
所以 Linux **发不出键鼠**；Flutter Linux GUI 本轮也未构建（任务书禁止跑 flutter）。

能验的那一半验了：Linux CLI 客户端（OpenSSL 客户端）→ Windows 宿主（Schannel 服务端），
宿主只监听 `172.30.96.1:17815`（WSL 的 vEthernet 网关地址；**监听 127.0.0.1 时 WSL 连不上**，
本轮实测），且**不带 `--allow-input`**（宿主 `input_authorization=denied reason=no-allow-input`，
保证任何路径都注不进用户桌面）：

```
$ ./build/nycdesk_client --host 172.30.96.1 --port 17815 --peer-tls-pin f9f0…cbce \
    --code 130130 --frames 20 --save-frame ~/nycd130/logs/win-first.bmp
video_rx frames=6 bytes=356145 fps=0.4 keyframes=1 dropped=0 … decode_errors=0 reconnects=0
$ convert win-first.bmp -format "size=%wx%h mean=%[fx:mean] colors=%k\n" info:
size=1920x1080 mean=0.931 colors=51101
```

6 帧而不是 20：Windows 桌面静止，宿主按设计走 `content_skip`（`content_skip=221`），
客户端等满 20 帧超时后报 `FRAME_SHORTFALL`。**TLS 1.3 两个方向都通**（OpenSSL ↔ Schannel）。

## 6. 缺陷清单

### 6.1 已修（1 条，本分支）

| # | 缺陷 | 根因 | 修法 | 验证 |
|---|---|---|---|---|
| 1 | rootless Xwayland 上抓帧全黑，**日志里一个字都没有**（`capture_level=x11_shm capture_degraded=0`），用户只看到「连上了但画面不动」 | `Init` 只判 DISPLAY 能不能开；`XShmGetImage` 在 rootless Xwayland 上返回成功 + 全零，捕获层没有「能读但是空的」这一档 | `native/linux_media/x11_capture.cpp:238-250`：`Init` 里查 `XWAYLAND` 扩展，检出就 `fprintf(stderr, "x11_capture: 检出 XWAYLAND 扩展（rootless Xwayland）：根窗口不含窗口内容，抓帧会得到全黑画面…")`。**不改行为、不改协议、不加环境变量开关** | `:0` 上打出来（宿主启动日志里那一行）；`:130` 上 `grep -c XWAYLAND = 0` 且 `x11_capture` 9 例全过 —— 两头都实过 |

「怎么让它红过」：这条诊断的判据是「X server 有 XWAYLAND 扩展」，所以**反证在 `:130`（Xvfb）上跑
时那行必须不出现**，`grep -c` = 0 已经过；正证在 `:0` 上出现。CI 里造不出来（CI 的 Xvfb 永远没有这个扩展），
所以**没有为新行加断言** —— 按 CREW 的口径这是 NOT-PROVABLE in CI，不是「加了没验」。

文档同步：`docs/linux-host.md:237` 的「Wayland 会话 不支持 / 行为未验」改成实测口径
（rootless Xwayland 抓不到窗口内容 + `XShmGetImage` 返回全零 + 注入不受影响 + 用 Xvfb 调试 + 这一行诊断）。

门禁（在改完的工作树上跑的，Python 3.10 缺 `tomllib`，用 `tomli` 轮子补的 shim，见 §10）：

```
PASS boundary files=148 violations=0 platform_loc={'native/win_media': 13570, 'native/linux_media': 6662, 'apps/android/app/src/main': 8344}
PASS common_sync common=65 win=64 excluded=4 missing=0 stale=0
```

（`runall.py` 全量没跑：`metrics` 那道会重写 `reports/stage-b-metrics.md`，任务书不许我碰那份生成物。
改了 `native/linux_media` 一个文件、新增零 include，dup/contract/scancode/secret/trustpin 都不涉及。）

### 6.2 待排期（需要设计或需要别的线程裁定）

| # | 项 | 现状与证据 | 建议改法 | 判据 |
|---|---|---|---|---|
| 1 | **X11 捕获只抓根窗口** → 任何「窗口内容不在根窗口里」的桌面（Wayland/Xwayland、开了合成器的 X 桌面）都看不到画面 | §4.2：`:0` 上 `XShmGetImage(root)` 全零、`XGetImage(root)` BadMatch；应用窗口 `xwd -id` 正常 | ① X11：`XCompositeGetOverlayWindow` / 逐 toplevel `XCompositeNameWindowPixmap` 自己合成（需要栈序 + damage + 光标）；② Wayland 正路：`xdg-desktop-portal` + PipeWire screencast | WSLg `:0` 上首帧非全黑（`colors > 1`）且窗口内容可见 |
| 2 | **全黑帧被「静止」吃掉，指标还报健康** | §3：`video_static enter streak=3` / `skipped=153`，`capture_degraded=0`；`MediaStats` 没有判黑字段（`native/common/include/nycdesk/media/interfaces.hpp:79-87`），Linux 引擎的 `black_frames` 计数（`media_engine_linux.cpp:466`）到不了宿主日志 | 给 `MediaStats`（或宿主日志的 `video_tx` 行）加 `black_frames=`，先让「抓到的全是黑的」可见，再决定要不要告警 | 全黑源上日志出现非零 `black_frames`；真静止桌面不误报 |
| 3 | `media_engine_black_frames_are_counted_not_hidden` **要求整屏全黑** | 我在 `:130` 上开了几个 xterm 后必红（`black_frames=0 black_seen=0`），关掉窗口 100% 绿 | 用例自己清屏/自建一个专属 display，或用假后端喂合成黑帧 | 有窗口的 X 上也能绿 |
| 4 | **WSL2 NAT 下的联调地址规则**没写进文档 | Windows→WSL：`127.0.0.1:<port>`（localhost 转发）与 `172.30.108.102` 都通；WSL→Windows：宿主绑 `127.0.0.1` 时 WSL **连不上**，必须绑 vEthernet（`172.30.96.1`） | 写进 `docs/linux-host.md` 的联调一节 | — |
| 5 | xfce4 会话内的行为未验（WM 相关） | 测试时用户会话没起，我没起（红线）；`:0` 的抓帧失败发生在 X server 层，与 WM 无关 | 用户起会话后补一次：焦点/输入法/多屏 | 首帧非全黑仍不成立（预期），但注入焦点行为要有记录 |
| 6 | WSLg 的 X 有抖动 | §4.3：一轮 5 套件里 1 次 `XOpenDisplay` 失败 + 1 次 warp 落点异常，之后 6 次全绿；与 `native/linux_media/README.md` 的旧记录一致 | 维持「WSL 不当 CI 判据」的结论，别再加轮次去凑绿 | — |

## 7. 磁盘

| 位置 | 内容 | 大小 |
|---|---|---|
| WSL ext4 `/home/colin/nycd130/src` | worktree（2359 文件） | 113 MB |
| WSL ext4 `/home/colin/nycd130/build` | Release 构建产物 | 12 MB |
| WSL ext4 `/home/colin/nycd130/logs` | 宿主/客户端/xev/Xvfb 日志 | 8.0 MB |
| WSL ext4 合计 | | **132 MB**（`/` 1007G，剩 945G） |
| `C:\Users\DHL\.capy\work\nycd130` | 客户端日志、输入脚本、首帧 BMP | **20 MB**（跑完已清到 <1 MB） |

- `df -h` 起手：`C: 301G 用 287G 剩 14G (96%)`，`/mnt/d 176G 剩 35G`；收尾 `C: 剩 11G`。
  **C: 这 3 GB 不是本线程占的**（我的 C: 产物 20 MB，已清）；WSL 侧一个字节都没落 C:。
- 构建、日志、身份目录全在 ext4；`/mnt/d` 只被 `git worktree add` 写了几 KB 元数据。

## 8. 复用步骤（给用户/下一个线程，都实测过）

```bash
# 0) 源码与构建（WSL 内）
git -C /mnt/d/MyProg/NYCDesk worktree add /home/colin/nycd130/src nycd-130/linux-wsl-diagnostics
cmake -S /home/colin/nycd130/src/native/host -B /home/colin/nycd130/build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DNYCDESK_OPENH264_ROOT=$HOME/oh264/usr
cmake --build /home/colin/nycd130/build -j"$(nproc)"

# 1) 调试用虚拟桌面（抓帧只有这条路走得通）
Xvfb :130 -screen 0 1600x900x24 -nolisten tcp &
DISPLAY=:130 xterm &        # 随便开点窗口看效果

# 2) 被控端（独立 profile/身份/端口）
DISPLAY=:130 ./build/nycdesk_host --listen 0.0.0.0:17813 --serve --video --fps 15 \
    --allow-input --print-port --profile test \
    --identity-dir ~/nycd130/identity130 --instance-dir ~/nycd130/instance130 \
    --settings-file ~/nycd130/settings/host-settings-130.json --require-code 130130

# 3) Windows 主控
%LOCALAPPDATA%\Programs\NYCDesk-latest\nycdesk_client.exe --host <WSL_IP> --port 17813 \
    --peer-tls-pin <宿主打印的 spki_pin> --code 130130 --frames 60 --stats-interval 1 \
    --save-frame C:\tmp\frame.bmp
```

`Xvfb` 只在调试时用；真要抓「用户真实桌面」，得等 §6.2 第 1 条落地（XComposite 或 Portal），
**WSLg 的 `:0` 现在抓不到，用户自己起 xfce 也一样**。

## 9. 未验证 / 做不到

| 项 | 原因 |
|---|---|
| 真 Linux 桌面（非 WSL、非 Xvfb）上的抓帧、多屏、DPI | 这台机器没有 |
| VA-API 硬编 | `/dev/dri/renderD128` 在 WSL 里打不开（`media_engine_vaapi_probe_is_honest_without_gpu`：`Permission denied`），编码器实际是 OpenH264 软编 |
| Linux 作主控（发键鼠） | 平台层未实现（§5.5） |
| Flutter Linux GUI | 任务书禁止跑 flutter |
| xfce4 会话内行为 | 用户会话未起，我没起（§0.3 / §6.2 第 5 条） |
| `runall.py` 全量门禁 | `metrics` 会重写 `reports/stage-b-metrics.md`，任务书不许碰 |
