# Linux 被控端（`nycdesk_host`）

- 状态：**可用**（本机实测 WSL2 Ubuntu 22.04 + Xvfb；真机桌面见 §9 未验证项）
- 二进制：`native/host` → `nycdesk_host`（与 Windows 同一个 `main.cpp`，平台差异在
  `native/linux_media` 与 `native/common`）
- 平台层：`native/linux_media`（X11 捕获 / OpenH264 编码 / OpenSSL TLS / XTest 注入）
- 长驻：`tools/deploy/linux-host/{install.sh,uninstall.sh}` + systemd 单元

---

## 1. 依赖

| 依赖 | 用途 | Ubuntu 包 |
|---|---|---|
| X11（Xlib / Xrandr / Xext / Xtst） | 抓帧（MIT-SHM）、屏表（RandR）、注入（XTEST） | `libx11-dev libxrandr-dev libxext-dev libxtst-dev` |
| VA-API（`libva` / `libva-drm`） | `platform_caps` 的硬件编码探测：开 `/dev/dri/renderD*`、`vaInitialize`、查 `VAEntrypointEncSlice` | `libva-dev` |
| OpenH264 | 软件编码 / 测试侧解码 | 自行编译或发行版 `libopenh264-dev` |
| OpenSSL 3 | 会话通道 TLS 1.3 + 设备身份（ECDSA P-256） | `libssl-dev` |
| CMake ≥ 3.20 + Ninja + 支持 C++17 的编译器 | 构建 | `cmake ninja-build g++` |
| Xvfb | **验证用**：被控端跑在一个不碰真实桌面的 X 服务器上（见 §10） | `xvfb` |
| xterm / xdotool / xev | **验证用**：注入落点的独立观察者（`xev` 印 X 服务器真正收到的事件、`xdotool` 读指针、`xterm` 读回字符） | `xterm xdotool x11-utils` |
| ImageMagick `display` / `import` + `python3-pil` | **验证用**：把基准图铺到 root 窗口、生成基准 BMP、读回帧尺寸 | `imagemagick python3-pil` |

```bash
sudo apt-get install -y build-essential cmake ninja-build libva-dev \
    libx11-dev libxrandr-dev libxext-dev libxtst-dev libssl-dev \
    xvfb xterm xdotool x11-utils imagemagick python3-pil
```

后三行只有验证用（`tools/test/e2e/linux_host_matrix_e2e.sh`），运行时不依赖它们；
但**没有它们的验证等于没验**：被控端自报的 `input_stats applied=` 只是旁证，
落点与字符必须由 X 服务器那一侧的程序读回来（理由见 `docs/test-injection-gate.md`）。

`libva-dev` 不是可选项：`native/host` 把 `NYCDESK_LINUX_CAPTURE` 强制成 ON，
而 `native/linux_media/CMakeLists.txt` 用 `pkg_check_modules(... REQUIRED)` 查 `libva` 与
`libva-drm` 两个 pkg-config 模块 —— 缺它时**configure 期**就 FATAL，连不编码的宿主也建不出来。
这一个包同时提供 `va/va.h` 与两个 `.pc`（`libva2` / `libva-drm2` 只是运行期库，装了也不够）。
2026-12-02 实测：Ubuntu 22.04 的 `libva-dev` 是 2.14.0，`vaInitialize` 在 WSLg 上能跑通。

OpenH264 没有放进 `apt` 的发行版，编译一份前缀即可。**2026-12-09 实测的前缀是 `$HOME/oh264/usr`**
（库在 `$HOME/oh264/usr/lib/x86_64-linux-gnu/libopenh264.so.2.2.0`、头在 `$HOME/oh264/usr/include/wels/`；
本文旧版写的 `~/oh264/prefix/usr` 在这台 WSL2 上并不存在，照抄会在 configure 期报
「找不到 wels/codec_api.h 或 libopenh264」）：

```bash
git clone --depth 1 https://github.com/cisco/openh264.git ~/oh264/src
make -C ~/oh264/src -j"$(nproc)" BUILDTYPE=Release PREFIX="$HOME/oh264/usr" install
```

`lib/` 与 `lib/x86_64-linux-gnu/` 两种布局 CMake 都会找（`native/linux_media/CMakeLists.txt:177`），
把上面那个前缀原样传给 `-DNYCDESK_OPENH264_ROOT=` 即可。

## 2. 构建（一条命令）

```bash
cmake -S native/host -B build/linux_host -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DNYCDESK_OPENH264_ROOT="$HOME/oh264/usr" \
  && cmake --build build/linux_host -j"$(nproc)"
```

产物：

| 文件 | 说明 |
|---|---|
| `build/linux_host/nycdesk_host` | 被控端 |
| `build/linux_host/nycdesk_client` | 主控端 CLI（同一次构建，联调用） |
| `build/linux_host/libnycdesk_ffi.so` | Flutter 桌面壳用的 FFI 库（见 `docs/linux-desktop.md`） |

## 3. 启动（一条命令）

```bash
./build/linux_host/nycdesk_host --listen 0.0.0.0:7812 --serve --video --fps 30 --allow-input \
    --require-code 310002
```

2026-12-01（NYCD-82）起**必须选一种认证方式**：要么 `--require-code <6 位码>`（会话前跑 SRP-6a，
主控端要给 `--code`），要么 `--allow-unauthenticated`（明确声明谁都能连）。两个都不给时宿主
**拒绝启动**（exit 3，`auth mode=refused`）——以前"不给码 = 不认证"是隐式默认，日志里看不出来。
`--allow-unauthenticated` 只该用在回环自测上。

启动后日志里必须能同时看到这四行（缺一行就说明对应那条链路没接上）：

```
input_authorization=granted
port=7812
session_tls=on spki_pin=<64 hex>
host_state capture_level=x11_shm capture_degraded=0 encoder=openh264
```

- `spki_pin=` 是**会话通道**证书的 SPKI pin（进程内一次性自签）。主控端要用
  `--peer-tls-pin <这个值>` 才能建连 —— 会话通道没有"关掉校验"的开关。
- `--allow-input` **默认关**，而且是**唯一**的注入开关：长驻不等于默认放权，没有这个开关时
  远程注入会被拒（日志 `input_authorization=denied reason=no-allow-input`，`input.stats rejected=` 递增）。
  桌面壳（Windows/Linux 的 Flutter 壳）恒定传它；直接把宿主当 CLI 起时仍然要自己给。
  2026-12-01 之前还需要进程环境里的 `NYCDESK_ALLOW_INJECT=1`，那道闸门已从宿主路径删除——
  需要两个开关才能开的功能等于没开。
- `--serve` 让一条会话结束后继续监听同一端口（`--listen` 必须是固定端口）。
- `--parent-pid <pid>` 是**生命周期归属**：起这个宿主的那个进程（桌面壳）一消失，宿主就走正常收工
  路径退出（放 flock、删实例记录、停采集），而不是留在后台当孤儿占着设备身份。不给这一位 =
  手工起的，行为与以前一致。Linux 侧判定是轮询 `/proc/<pid>` 的创建时刻（PID 复用骗不了它），
  僵尸进程也算结束。桌面壳起宿主时自动带上；`systemd` 起的宿主**不要**带它（那一任"父进程"
  是 systemd，它不该跟着谁退）—— `install.sh` 只认自己那张参数白名单，**未知参数直接 exit 2**，
  所以照 §4 装出来的单元不可能带上这一位，不用指望它"大概不会出事"。
- 绑上没绑上、为什么退的，看这两行（2026-12-02 在 WSL 上实测：父进程被杀 → 宿主 `exit 0` →
  实例记录被删 → 同一目录再起一个是 `lock=acquired` 而不是 `adopted`）：

  ```
  host_parent_watch parent_pid=1606 state=armed    # 取到锁之后才起看门狗
  host_parent_watch state=gone action=shutdown      # 父进程没了，走正常收工
  ```

  参数本身也收得紧：`--parent-pid 0` / `-5` / `abc` / `7030abc`（带尾巴）/ 后面没有值，
  一律 `exit 2`。带尾巴的值曾被 `strtol` 静默截成 `7030`，于是宿主去观察一个**陌生**进程 ——
  那比"没绑定"更坏：它在日志里长得和正常一模一样。

## 4. 长驻与开机自启（systemd）

```bash
# 1) 先构建（§2），再用 --bin 指到构建产物
# 2) 用户级安装（推荐）：不需要 root，单元继承当前登录会话的 DISPLAY / XAUTHORITY
tools/deploy/linux-host/install.sh --user --bin build/linux_host/nycdesk_host \
    --listen 127.0.0.1:7812 --allow-input --require-code 310002
systemctl --user status nycdesk-host
journalctl --user -u nycdesk-host -n 50 --no-pager
tools/deploy/linux-host/install.sh --print-pin      # 打印会话身份 pin（给主控端）

# 系统级（无用户登录也要跑的场景；需要 root）：默认创建无登录 shell 的系统用户 nycdesk，
# 并把状态目录 /var/lib/nycdesk（session.pfx、host-auth.env）归它所有
sudo tools/deploy/linux-host/install.sh --system --bin /usr/local/bin/nycdesk_host \
    --listen 127.0.0.1:7812 --require-code 310002

# 卸载（保留二进制与会话身份）
tools/deploy/linux-host/uninstall.sh --user        # 等价于 install.sh --uninstall
```

- **认证必须显式**：install.sh 与宿主同一口径 fail-closed —— 既不给 `--require-code <6 位数字>` 也不给 `--allow-unauthenticated` 时直接 `exit 2`，不再替你落到不认证；`--require-code` 必须是 6 位数字（写 `-` 表示从 stdin 读一行，避免码留在安装命令的 argv 里）。要从其它机器接入就把 `--listen` 改成 `0.0.0.0:7812`（或本机 LAN 地址）并保留 `--require-code`；`--allow-unauthenticated` 只在明确要做无认证回环自测时才加。
- **配对码落盘**：写入 `${STATE_DIR}/host-auth.env`（0600；用户级 `~/.local/state/nycdesk/`，系统级 `/var/lib/nycdesk/`），unit 用 `EnvironmentFile=` 引入、`ExecStart` 里只写 `--require-code ${NYCDESK_HOST_REQUIRE_CODE}`，unit/drop-in 文件本身不含明文码。**已知限制**：宿主目前只接受命令行 `--require-code`，systemd 展开后进程 argv（`/proc/<pid>/cmdline`）里仍有明文码（同机用户可读），待宿主支持 `--require-code-file` 后改用文件路径。
- 系统级安装默认创建系统用户 `nycdesk`（`--service-user` 可指定**已有**用户，不存在时报错不代建），并把状态目录、`session.pfx`、`host-auth.env` 统一 `chown -R` 给该用户：单元以 `User=@SERVICE_USER@` 运行，不会再出现 217/USER 或读不到身份文件。
- 单元是 `Restart=always` + `RestartSec=2`：进程被 `kill -9` 后 2 秒内自动拉起
  （实测 PID 变化、`journalctl` 里有新一条 `port=`）。
- **会话身份是落盘的**（用户级 `~/.local/state/nycdesk/session.pfx`、系统级 `/var/lib/nycdesk/session.pfx`，EC P-256，2 年，0600）：
  install.sh 生成一次后一直复用，因此重装/重启后 `spki_pin` 不变，主控端不用重新配对。
  这与直接跑 `--listen`（进程内一次性自签、每次重启换 pin）**不是同一种口径**，
  长驻部署必须走 install.sh 或显式给 `--tls-cert-pfx`。
- 注入授权写在独立的 drop-in（`nycdesk-host.service.d/10-allow-input.conf`），
  单元文件保持"模板渲染结果"这一件事；删掉 drop-in 就回到"只传画面"。
- 用户级单元要**没有登录会话也能起来**，得 `loginctl enable-linger <user>` ——
  这是运维的显式决定（登出后进程继续跑），install.sh 只提示不代劳。

## 5. 联调（同一条命令能自证）

```bash
# 终端 A：宿主（--allow-input 才允许注入）
./build/linux_host/nycdesk_host --listen 127.0.0.1:7812 --serve --video --fps 15 --allow-input \
    --require-code 310002

# 终端 B：主控端收 10 帧并落盘一帧，pin 取终端 A 打印的 spki_pin=
./build/linux_host/nycdesk_client --port 7812 --peer-tls-pin <64 hex> --code 310002 \
      --frames 10 --save-frame /tmp/frame.bmp
```

主控端会打印 `video_rx frames=10 ... decode_errors=0`；`/tmp/frame.bmp` 用图片查看器
打开必须是真实桌面（不是全黑）。

## 6. 键鼠控制：怎么开、怎么退出捕获

**被控端（Linux 宿主）**：只有一个开关 `--allow-input`，启动时日志会把结论写死在一个字段上：

```
input_authorization=granted          # 开了
input_authorization=denied reason=no-allow-input   # 没开，本次只传画面
```

反方向的 `--no-input`（不注入）与 `--echo-only`（连注入后端都不创建）保留：它们是「不注入」那一侧。

**主控端（桌面 App）**：进入会话后鼠标**直接可用**（点哪里就是哪里），键盘要**点一下画面**才接管：

| 画面底部的提示 | 含义 | 怎么退出 |
|---|---|---|
| 「点一下画面即可用键盘控制远端」 | 键盘还在本机，按键不会外发 | 点一下画面开始控制 |
| 「键盘已接管远端 · Esc 退出」 | 物理键与本机输入法都发往远端 | `Esc`（锁定鼠标时第一下先解锁，第二下退出捕获） |

退出捕获的三条路径都会给远端补一条 `ReleaseAll`（协议 kind 4）：

1. `Esc`；
2. 应用失焦/最小化/切到别的窗口（`AppLifecycleState != resumed`）；
3. 焦点被本页别的控件抢走（点开控制面板的文本框）或离开会话页。

为什么必须发 `ReleaseAll`：切窗口时用户可能正按着 Ctrl/Shift，而远端收不到那一下 KeyUp，
回来之后远端会一直「按着」——表现为敲什么键都不对劲。宿主侧以 `input_stats release_all=`
计数，验收就数它（切窗口前后各读一次，差 1）。

**验证方式（Xvfb，不碰真实桌面）**：

```bash
Xvfb :99 -screen 0 1920x1080x24 &
export DISPLAY=:99
./build/linux_host/nycdesk_host --listen 127.0.0.1:7812 --serve --video --allow-input \
    --require-code 310002 &
# 主控端连上并发输入之后，在宿主这一侧读回：
xdotool getmouselocation            # 落点判据：1920x1080 上 x_norm=2500 → 480±1px
xdotool key ctrl+a                  # 卡键判据：远端没有残留修饰键时这是一次干净的 Ctrl+A
```

绝对落点、按键字符、`ReleaseAll` 的自动化用例都在 `native/linux_media/tests/xtest_backend_test.cpp`
（ctest 名 `xtest`，10 例），跑法见 `native/linux_media/README.md` 的容器一节。

## 7. TLS 1.3 与 Windows 主控的互操作：服务端必须关掉握后票据

Linux 宿主默认在进程内生成一次性自签身份，走 TLS 1.3。**服务端必须不发
`NewSessionTicket`**，否则 Windows 主控（Schannel）在握手成功、pin 校验通过之后，
把第一条握后票据判成「消息意外或格式错误」（`SEC_E_ILLEGAL_MESSAGE` `0x80090317`），
整条连接当场被判死 —— 现象是 `frames=0 reconnects=28`，日志里只有一句
`tls: 对端发来 TLS 1.3 NewSessionTicket（0x80090317）`。

实现上两条缺一不可（`native/linux_media/tls_openssl.cpp` 的 server ctx 里）：

```c
SSL_CTX_set_options(ctx_, SSL_OP_NO_TICKET);   /* 只关「复用状态票据」 */
SSL_CTX_set_num_tickets(ctx_, 0);              /* TLS 1.3 真正决定发几条的是这个 */
```

只加第一条实测仍会发 2 条票据（回归用例 `linux_media/tests/tls_openssl_test.cpp`
的 `tls_server_sends_no_post_handshake_session_ticket` 会红）。本产品每次会话都完整
握手，票据没有任何收益，所以任何拿 OpenSSL 当服务端的平台（Linux 被控端、将来的
macOS）都要照此处理，否则 Windows 主控连不上。

## 8. 文本注入与中文

`session.text` 在 Linux 侧由 `XTestInputBackend::Text()` 注入：X11 没有 Unicode 注入原语，
所以做法是**临时借一个没有映射的 keycode → 映射成目标字符的 keysym（Latin-1 用码点，
其余 `0x01000000|码点`）→ XTest 按下抬起 → 全部打完后还原**（xdotool `type` 的同一套办法）。
字符之间 6ms、末尾 25ms 的 settle 是给接收端处理事件的时间，调小会丢字。

**口径（别让用户以为是输入法）**：这套办法保证**字符一定送到 X 服务器**，但接收程序能不能
显示取决于它自己——用 `XLookupString` 只解 8 位字符的老程序，看到 `keysym=U4E2D`（中）
也解不出字形（日志里表现为 `ch=-`）；GTK/Qt/现代终端正常。被控端**不需要也不该装**中文输入法。

**路由（2026-11-30 起）**：按键语义由**被控端**的输入法决定，主控端的输入法只影响
「上屏文字」这一条通道。落地方式：

- 会话页默认**停用主控端本机输入法**（Windows 由 runner 的 `nycdesk/ime` 通道在本线程
  `ITfThreadMgr::Deactivate`），键盘事件原样按扫描码下发 —— 中文输入法激活时敲 `abc`
  到的就是 `a`/`b`/`c`，不会再变成汉字。
- 面板里的「使用本机输入法」打开后，主控端输入法可用，组合上屏的结果走 `session.text`；
  远端能不能显示仍取决于它自己（见上一条）。
- 打开/关闭都会在离开会话页时还原，不会把用户的输入法留在「关」的状态。

主控端的输入法也会干扰测试：Windows 上当前若是中文输入法，敲 `abc` 会被它组成拼音串
（实测把 `abc` 上屏成了「按不出」）。要验「原样送达」先切英文布局
（`WM_INPUTLANGCHANGEREQUEST` 到 `00000409`），这不是产品缺陷，是本机输入法的行为。

## 9. 已知缺口（如实记录，不要当成"已验收"）

| 项 | 状态 | 说明 |
|---|---|---|
| X11 真桌面手感（输入法、特殊键、多屏热插拔） | **未验** | 只在 Xvfb 1280x800 上验过鼠标落点与扫描码；真机桌面、多屏热插拔没跑过 |
| 真实开机自启（重启机器后自动起来） | **未验** | 只验了 `systemctl --user` 下的安装/自动重启/卸载；没重启过机器 |
| Wayland 会话 / WSLg 的 `:0` | **抓不到窗口内容**（2026-12-04 实测） | 捕获与注入都基于 X11；Wayland 会话里连的是 **rootless Xwayland**，根窗口里没有画面：`XShmGetImage(root)` 会「成功」地交回一张全零图、`XGetImage(root)` 直接 `BadMatch`（WSL2 + WSLg 1.0.79 实测，证据见 [reports/NYCD-130.md](../reports/NYCD-130.md)），而宿主此时仍报 `capture_degraded=0`。注入（XTest）不受影响。**WSL 里调试请用 Xvfb**：`Xvfb :130 -screen 0 1600x900x24` 后 `DISPLAY=:130 ./nycdesk_host ...`，同一批二进制在两个显示上的 A/B 是 `x11_capture` 失败 vs 全过。`Init` 检出 `XWAYLAND` 扩展时会打一行 `x11_capture: 检出 XWAYLAND 扩展…` |
| 会话通道的 manifest ECDSA 验签 | **UNSUPPORTED** | `nycdesk_verify_ecdsa_p256` 在 Linux 侧如实返回 `NYCDESK_ERR_UNSUPPORTED`（未移植），Windows 侧照旧 |
| 硬件编码（VA-API） | 未接 | 只走 OpenH264 软编；`encoder=openh264` 是当前唯一取值 |

## 10. 交叉验证（W→L / L↔L）与 X server 重启

一条命令跑完两个方向的自动化部分（在 WSL2 里跑；Xvfb `:99`，**不使用 WSLg 的 `:0`**）：

```bash
# L↔L（WSL 主控端 → WSL 被控端）
bash tools/test/e2e/linux_host_matrix_e2e.sh --directions l-l
# W→L（Windows 主控端 exe → WSL 被控端），两个方向一起跑
bash tools/test/e2e/linux_host_matrix_e2e.sh
```

产物目录（日志、帧、xev 记录、双向互传的 sha 对照）在脚本末尾打印；退出码 0 =
每一格 PASS 或**如实标注的** DEFERRED。

判据选的是「目标那一侧的独立观察者」，不是被控端自报的计数：

| 格 | 判据 |
|---|---|
| TLS + 配对码 | 对码成功（`session_tls=1.3` + `srp_ok`）；错码失败且错误归到认证（`srp_failed code=AUTH_FAILED`，**不是** `SRP_TIMEOUT`） |
| 视频 | 基准图铺在 root 上（`display -window root`，逐像素等于基准），主控端收 300 帧、落一帧 BMP 与基准比：PSNR_Y ≥ 40 dB、SSIM_Y ≥ 0.995、丢帧 0、实测 fps 在 30±20% |
| 鼠标 | `x_norm/y_norm=2500` 在 1920x1080 上必须是 (480,270)：`xev` 印出的 `ButtonPress root:(480,270)` 与 `xdotool getmouselocation` 两边都要对上（原样透传会得到 2500） |
| 键盘 | 扫描码敲 `nycd194`+Enter 进 `xterm` 里的 `read`，断言它读到的字符串逐字节相等 |
| 文本 | `--text-script` 发 `nycd194-中文`，同上读回比对（走的是「借 keycode + keysym」那条注入路径） |
| 文件 | 双向 1 MB / 10 MB，两端 sha256 相同 |
| 重连 | 主控端按住 Ctrl 时被 `kill -9`：宿主存活、第二会话收满 10 帧、`xev` 里那个 Ctrl 有按下也有抬起 |
| 分辨率 | Xvfb 换成 1280x720：宿主存活、新会话帧是 1280x720、`x_norm=2500` 落在 (320,180)（注入也重开了） |
| 音频 | WSL2 无 PulseAudio 且平台层返回 `pipewire_not_implemented` → 如实 `DEFERRED`，探测证据落盘 |
| 剪贴板 | 协议里没有剪贴板消息（`protocol/schema` 命中 0 处）→ `DEFERRED` |

**X server 重启不再带走宿主（2026-12-09，NYCD-194）**：Xvfb/显示服务消失时 Xlib 的默认
IO 错误处理器是 `exit(1)`，宿主会当场退出（日志只有一行 `XIO: fatal IO error`），
实例锁、会话、按着的键一起丢。现在两个 X11 后端（捕获、注入）都装了
`native/linux_media/x11_io_guard.{hpp,cpp}` 的处理器：把「连接已死」表达成一次
`siglongjmp` 回调用方，捕获在下一次会话 `Init` 重开连接（顺带重新枚举屏表，所以新尺寸
自然生效），注入在 `EnsureOpen` 里退避 1 s 重开。**这条路径没被覆盖时仍按 Xlib 默认退出**——
那说明还有一处没装 Guard，别指望它自己好。

主控端在无 WM 的 Xvfb 上要显式给键盘焦点：脚本用 `xdotool windowfocus` 扮演窗口管理器的角色，
然后断言**字符**到位。指针落在窗口里并不自动等于键盘落到它上面（实测同一个 `xterm`，
指针在其内部时按键一个都没落地）。
