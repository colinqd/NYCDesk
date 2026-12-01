# Linux 被控端（`nycdesk_host`）

- 状态：**可用**（本机实测 WSL2 Ubuntu 22.04 + Xvfb；真机桌面见 §6 未验证项）
- 二进制：`native/host` → `nycdesk_host`（与 Windows 同一个 `main.cpp`，平台差异在
  `native/linux_media` 与 `native/common`）
- 平台层：`native/linux_media`（X11 捕获 / OpenH264 编码 / OpenSSL TLS / XTest 注入）
- 长驻：`tools/deploy/linux-host/{install.sh,uninstall.sh}` + systemd 单元

---

## 1. 依赖

| 依赖 | 用途 | Ubuntu 包 |
|---|---|---|
| X11（Xlib / Xrandr / Xext / Xtst） | 抓帧（MIT-SHM）、屏表（RandR）、注入（XTEST） | `libx11-dev libxrandr-dev libxext-dev libxtst-dev` |
| OpenH264 | 软件编码 / 测试侧解码 | 自行编译或发行版 `libopenh264-dev` |
| OpenSSL 3 | 会话通道 TLS 1.3 + 设备身份（ECDSA P-256） | `libssl-dev` |
| CMake ≥ 3.20 + Ninja + 支持 C++17 的编译器 | 构建 | `cmake ninja-build g++` |

```bash
sudo apt-get install -y build-essential cmake ninja-build \
    libx11-dev libxrandr-dev libxext-dev libxtst-dev libssl-dev
```

OpenH264 没有放进 `apt` 的发行版，编译一份前缀即可（下面用 `$HOME/oh264/prefix/usr`）：

```bash
git clone --depth 1 https://github.com/cisco/openh264.git ~/oh264/src
make -C ~/oh264/src -j"$(nproc)" BUILDTYPE=Release PREFIX="$HOME/oh264/prefix/usr" install
```

## 2. 构建（一条命令）

```bash
cmake -S native/host -B build/linux_host -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DNYCDESK_OPENH264_ROOT="$HOME/oh264/prefix/usr" \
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
- `--allow-input` **默认关**：长驻不等于默认放权，没有这个开关时远程注入会被拒
  （日志 `input_authorization=denied`，`input.stats rejected=` 递增）。
- `--serve` 让一条会话结束后继续监听同一端口（`--listen` 必须是固定端口）。

## 4. 长驻与开机自启（systemd）

```bash
# 1) 先构建（§2），再用 --bin 指到构建产物
# 2) 用户级安装（推荐）：不需要 root，单元继承当前登录会话的 DISPLAY / XAUTHORITY
tools/deploy/linux-host/install.sh --user --bin build/linux_host/nycdesk_host --listen 0.0.0.0:7812 --allow-input
systemctl --user status nycdesk-host
journalctl --user -u nycdesk-host -n 50 --no-pager
tools/deploy/linux-host/install.sh --print-pin      # 打印会话身份 pin（给主控端）

# 系统级（无用户登录也要跑的场景；需要 root）
sudo tools/deploy/linux-host/install.sh --system --bin /usr/local/bin/nycdesk_host --listen 0.0.0.0:7812

# 卸载（保留二进制与会话身份）
tools/deploy/linux-host/uninstall.sh --user        # 等价于 install.sh --uninstall
```

- 单元是 `Restart=always` + `RestartSec=2`：进程被 `kill -9` 后 2 秒内自动拉起
  （实测 PID 变化、`journalctl` 里有新一条 `port=`）。
- **会话身份是落盘的**（`~/.local/state/nycdesk/session.pfx`，EC P-256，2 年，0600）：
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
./build/linux_host/nycdesk_host --listen 127.0.0.1:7812 --serve --video --fps 15 --allow-input

# 终端 B：主控端收 10 帧并落盘一帧，pin 取终端 A 打印的 spki_pin=
./build/linux_host/nycdesk_client --port 7812 --peer-tls-pin <64 hex> \
      --frames 10 --save-frame /tmp/frame.bmp
```

主控端会打印 `video_rx frames=10 ... decode_errors=0`；`/tmp/frame.bmp` 用图片查看器
打开必须是真实桌面（不是全黑）。

## 6. TLS 1.3 与 Windows 主控的互操作：服务端必须关掉握后票据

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

## 7. 文本注入与中文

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

## 8. 已知缺口（如实记录，不要当成"已验收"）

| 项 | 状态 | 说明 |
|---|---|---|
| X11 真桌面手感（输入法、特殊键、多屏热插拔） | **未验** | 只在 Xvfb 1280x800 上验过鼠标落点与扫描码；真机桌面、多屏热插拔没跑过 |
| 真实开机自启（重启机器后自动起来） | **未验** | 只验了 `systemctl --user` 下的安装/自动重启/卸载；没重启过机器 |
| Wayland 会话 | **不支持** | 捕获与注入都基于 X11（`XDG_SESSION_TYPE=wayland` 时会走 XWayland，行为未验） |
| 会话通道的 manifest ECDSA 验签 | **UNSUPPORTED** | `nycdesk_verify_ecdsa_p256` 在 Linux 侧如实返回 `NYCDESK_ERR_UNSUPPORTED`（未移植），Windows 侧照旧 |
| 硬件编码（VA-API） | 未接 | 只走 OpenH264 软编；`encoder=openh264` 是当前唯一取值 |
