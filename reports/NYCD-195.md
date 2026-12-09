# NYCD-195 Linux 主控端 × Windows 被控端（L→W）交叉验证

- 分支：`nycd195`（本地提交，未 push）
- 日期：2026-12-09
- 环境：WSL2 Ubuntu 22.04（Linux 主控端 + Xvfb）+ 本机 Windows（被控端 `--echo-only`）

## 1. 结论

**Linux CLI 主控端 → Windows 被控端整条链已经跑通**：一条命令
`tools/test/e2e/linux_controller_w_e2e.sh` 在 WSL2 里跑完 **PASS=26 / FAIL=0 / SKIP=1**；
`flutter build linux --release` 第一次被实测出来，壳能起、能连、FFI 侧拿到的是**正确画面**
（解码帧平均 RGB 与 stimulus 对得上）。**唯一没做到的是"窗口里肉眼看到画面"**：
Xvfb 里 `import`/`xwd` 抓到的窗口是应用 UI，抓图通道证不了上屏（见 §3）。

### 2.1 CLI 主控端（Linux）→ Windows 被控端（`--echo-only --video --stimulus-bmp`）

| 项 | 验收口径 | 结果 |
|---|---|---|
| TLS + SRP 配对码 | 正确码连上、错误码被拒 | ✅ 正确码 `srp_ok` + `session_tls=1.3`；错码两端都记 `error_code=AUTH_FAILED`，主控端 exit 1（不是 0） |
| 视频解码 | 落一帧 BMP 与 stimulus 比 pixel/SSIM | ✅ 300 帧、**32.7 fps**、`decode_errors=0`；`ssim_y=0.9995`、`psnr_y_db=62.31`、`non_black_ratio=1.0000` |
| 输入上行 | `--input-script` 发 move/click/key，宿主计数对得上 | ✅ 主控端 `lines=62 sent=62 failed=0 echoed=62`（`rtt_p50=1 ms / p95=5 ms`）；宿主 `input_rx=62`、`input_stats applied=61 rejected=2 release_all=1`。`applied` 比合法条数多 1 是宿主收工时自己合成的一条 `ReleaseAll`（用只发 1 条的脚本单独验过：`applied=2 release_all=1`）。两条非法扫描码（0、65535）被计入 `rejected` |
| 桌面零注入 | 宿主 `--echo-only` 不创建注入后端 | ✅ 脚本把宿主启动参数原样落盘（`host-video.args`），断言里有 `--echo-only`；宿主的输入只经 `NullInputBackend`（`host_runner.cpp:657`）。验收口径是宿主计数，不是桌面上出现字符 |
| 文件互传 | 双向 1 MB / 10 MB，sha256 一致 | ✅ L→W 1 MB `9ed96c94335d8c69…`、10 MB `43a2488b76c26483…`；W→L 10 MB `43a2488b76c26483…` 与源一致（宿主日志 `file_recv_done … sha256=…`） |
| 断线重连 | kill 主控端再起，宿主不崩、可再连 | ✅ `kill -9` 主控端后宿主进程仍在；同一宿主上再连成功（`echoed=1`，exit 0） |
| 信令 | `--via-signaling` lookup + 直连回落 | ✅ 宿主注册（`device_id=nycdesk-host-01a2c50f9c49a7dd`）；主控端 `lookup` 后 `candidate_race winner=172.30.96.1:17844 kind=host elapsed_ms=0`（直连），再收 60 帧、exit 0 |
| 剪贴板 | 双向文本往返 | ⛔ **SKIP（缺功能）**：协议里没有 `session.clipboard`。`protocol/schema/protocol.toml` 只在 `capabilities` 的注释里出现过 "clipboard" 这个词（`protocol.toml:450`），两端都没有实现，无从验起 |

### 2.2 Linux 桌面壳

- `flutter build linux --release`：**成功**（WSL2，Flutter 3.29.3）。
  产物 `apps/desktop_ui/build/linux/x64/release/bundle/nycdesk_desktop_ui`，
  sha256 前 16 位 `fbd1b9472398932c`；同目录 `libnycdesk_ffi.so` `72cd11a0aa5919b0`。
- 在 Xvfb `:98` 里启动 bundle（`GDK_BACKEND=x11`、`unset WAYLAND_DISPLAY`），
  `NYCDESK_AUTOCONNECT=172.30.96.1:17850:310002` 连 Windows `--echo-only` 宿主：
  日志有 `session_tls=1.3`、`srp_ok`、`session.start`；FFI 帧通道实测
  `publish seq=1..3 1280x720 stride=5120`，首帧**平均 RGB 69,123,125**，
  与 stimulus BMP 的平均 69.7,123.6,125.7 对得上。
- 截图（应用 UI，**不含远端画面**）：`~/.capy/drive/captain-captain/renders/NYCD-195/linux-shell-xvfb98.png`。
  同目录 `frame_evidence.log` 是壳自己打印的取帧证据。
- 窗口上屏与 UI 走查：**DEFERRED**（见 §3）。

## 2. 修了什么

| # | 症状 | 根因 | 改法 | 证据 |
|---|---|---|---|---|
| 1 | `cmake --build build/linux_host` 在 `ffi_linux_smoke.cpp` 处 `fatal error: ffi_status_contract.hpp: No such file or directory`，Linux 侧 host/client/ffi **一个都出不来** | Windows 侧 `native/win_media/CMakeLists.txt` 用 `include_directories(${NYCDESK_ROOT}/tests/support)` 给所有目标挂了夹具目录；Linux 的 `native/host/CMakeLists.txt` 给 `ffi_linux_smoke` 只挂了 `tests/native` | 给该目标补 `tests/support` 一行（`native/host/CMakeLists.txt:123`） | 重新 configure+build 全量 134/134 通过；`ffi_linux_smoke` 6/6 |
| 2 | `nycdesk_client` / `ffi_linux_smoke` 链接失败：`undefined reference to nycdesk::signaling::ResolveViaSignaling` / `MakeClientPunchSource`；`libnycdesk_ffi.so` 里也带这两个未定义符号 | Linux 侧「薄壳专用」源文件清单只有 `signaling_client.cpp`，漏了 `punch_source.cpp` 与 `session_bootstrap.cpp`（Windows 清单里两个都在），而 `main.cpp` 与 FFI 都引用它们 | 把两个 `.cpp` 补进同一份 `target_sources`（`native/host/CMakeLists.txt:66-72`） | 重编 9/9 通过，产出 host/client/ffi/smoke 四个产物；信令段 e2e 实测 lookup+直连成功 |
| 3 | Linux 桌面壳连上后**白屏**：`video_rx` 正常、`decode_errors=0`，窗口画面区域一片纯色 | `session_shell_page._buildVideo` 先判 `textureId`、再判 `cpuFrames`。Linux 的 `nycdesk_texture_create` **会成功**（`CpuVideoRenderer::Init` 不看句柄），gateway 于是把一个 token 当 `textureId` 带回；引擎里没有这份纹理，页面走 `Texture(token)` 分支，CPU 帧永远上不了屏 | `cpuFrames` 非空时优先走 `RawImage`；Windows 的 `cpuFrames` 恒为 `null`，行为不变（`session_shell_page.dart:1703`） | 改后壳内实测 `publish seq=1..3`、`decoded image 1280x720`、首帧平均 RGB 69,123,125 == stimulus 69.7,123.6,125.7 |
| 4 | 两份 FFI 冒烟用例红：`ffi_linux_smoke` 断言版本 `1.19.0`、MSVC `ffi_smoke_test` 断言 `1.20.0`，库已是 `1.21.0` | ABI 升到 1.21 时漏改两处**独立的**版本字面量（它们的作用正是"第二个说法"） | 两处字面量改成 `1.21.0` | Linux 侧 `ffi_linux_smoke` 由 1 处断言失败 → **6/6 通过** |

## 3. DEFERRED

| 项 | 原因 | 三步手工验法 |
|---|---|---|
| 窗口里真的看到远端画面（`apps/desktop_ui` on Linux） | Xvfb `:98` 里 `import -window`/`xwd` 抓到的窗口是应用 UI（侧栏 + 浅底 + 画面占位），**没有那块黑背板与视频**；连续 20 次每秒抓图，窗口内容逐像素几乎不变（3 秒内仅 94 px 变化，且每次启动都是同一张图）。壳自己打印的取帧证据说明帧已经到 Dart 并且像素正确，但这条抓图通道不能证明"上屏"，也不能排除是 Xvfb/无 WM 的问题 | 1) Windows 被控端：`nycdesk_host.exe --listen 0.0.0.0:7812 --serve --echo-only --video --fps 30 --require-code 310002`；2) 真 Linux 桌面（Xorg/Wayland 会话）里 `flutter --no-version-check build linux --release` 并启动 bundle 里的 `nycdesk_desktop_ui`，连接卡填 `<IP>:7812`、码 `310002`、pin 留空；3) 期望会话页中央出现黑背板 + 远端画面，`import -window $(xdotool search --name '^NYCDesk$')` 抓图后背板区域不是单色 |
| 主控端关键 UI 走查（连接卡 / 设置 / 被控端页） | 同上：窗口在 Xvfb 里只抓到首帧，后续重绘抓不到，走查无法给可信证据 | 1) 接上一步的会话；2) 依次点连接卡、设置、被控端页；3) 每页截图，确认没有「仅 Windows 可用」的空实现或崩溃（平台门禁在 `lib/native/desktop_native.dart:113/116/603`） |
| 剪贴板双向文本 | 协议没有 `session.clipboard`（不是验收缺口，是功能缺口） | 需要先加协议消息（`protocol/schema/protocol.toml` + 生成物 + 两端接线），不是手工能验的 |

## 4. 回归（最终 head 上自跑）

| 项 | 结果 |
|---|---|
| `python tools/ci/runall.py` | **10/10 PASS**（dup / boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics / rules_guard） |
| `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| dup | ratio **0.01444**、cap **21589**、**headroom 806**；`input_digest=630a7d3d018a`（基线 `4a68cf852f87`，digest 变了所以 ratchet 判 stale、不报警） |
| Flutter Windows `flutter test -j 1` | **793 通过 / 2 跳过**（与基线一致） |
| Flutter Linux（WSL2）`flutter test -j 1` | **793 通过 / 2 跳过**（与 Windows 同数；基线 789/2，只升不降） |
| 原生 Windows 构建 | `bash tools/build/build_win_media.sh` → 237/237、**0 告警**（`/W4 /WX`），产出 host/client/ffi |

## 5. 三问

三问：必须=是（L→W 是"三平台互控"里唯一没验过的一跳）；客户需要=是（Linux 用户要能控 Windows）；缺了达不到要求=是（没有它，"Linux 主控端可用"只是单测结论）
