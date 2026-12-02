---
status: current
as_of: 2026-12-02
owner: project-maintainer
head_commit: 2dda4613
scope: 全仓库「当前状态」的唯一入口；历史报告保留但不得冒充当前状态
---

# NYCDesk 当前状态（唯一入口）

> 规则：**当前状态只写在这里**。`coord/status.md` 只追加批次历史，不得自称最新基线；README / 各平台 README / 计划文档只写稳定事实，并链接回本表，不复制状态。
> 每行必须给出可点击的证据路径；没有证据的项一律 `BLOCKED-EXTERNAL` / `DEFERRED`，不写通过。

## 1. 子系统状态

| 子系统 | 状态 | 证据 | 最后更新 | 备注 |
|---|---|---|---|---|
| 协议事实源 `protocol/schema` | ✅ 可用 | [protocol.toml](../protocol/schema/protocol.toml)、[errors.toml](../protocol/schema/errors.toml)、[manifest.json](../protocol/gen/manifest.json)、[protocol/README.md](../protocol/README.md) | 2026-12-02 | `protocol_version=2`、`schema_rev=22`；**49 条消息**（会话 37 条 id 1–37 + 信令 12 条 101–112）、**31 个错误码**；媒体头 20 B；`SESSION_COUNT=37`（`protocol/codegen/model.py:68`）。族边界：会话控制 15–19、远程解锁 20–24、文件互传 26–31、摄像头 32–35、可视区 36–37。今天 `gen.py --check` 实测，不是上一版文档里的 5/25/17 |
| 代码生成（C++/Go/Dart） | ✅ 可用 | [codegen/gen.py](../protocol/codegen/gen.py)、[manifest.json](../protocol/gen/manifest.json)、[contract_check.py](../tools/ci/contract_check.py) | 2026-12-02 | `python protocol/codegen/gen.py --check` → **12 个生成文件 up to date（schema_rev=22、messages=49、errors=31）**；contract 门禁 29 项 / 11 个生成文件一致。三语言 JSON 编解码都由生成物提供，手写即违规 |
| 门禁（dup/boundary/common_sync/contract/scancode/secret/trustpin/authgate/metrics） | ✅ **9/9 PASS** | [tools/ci/runall.py](../tools/ci/runall.py)、[rules.toml](../tools/ci/rules.toml)、[本次复跑日志](../reports/evidence/status-truth/20261202/runall.out) | 2026-12-02 | dup **14099/970779（1.4523%）cap 14562 余量 463**、boundary 144 文件 0 违规、common_sync 63 源 vs 62 清单 missing 0 stale 0、contract 29 项（schema_rev=22）、scancode 102、secret 714 文件 0 泄漏、trustpin 426 文件 0 违规、authgate 808 文件 38 声明全白名单 evidence 16/16、metrics reuse 0.6969 / platform_loc 27804。dup input_digest `e5a7aac24aea`（NYCD-93 抽公共段后从 104 回到 463）；**余量 < 200 才算黄色**，但新代码仍要先找 `test/support/` 复用、不抬 cap |
| 门禁自测 `--selftest` | ✅ **38/38 DETECTED** | 同上 | 2026-12-02 | 每个违规夹具都被检出；含 authgate 的两条自检（白名单没过期 + `auth mode=` 审计锚点仍在）与 contract 自测 |
| CI / CMake Presets | 🟡 本机等价全绿；远端 Actions **BLOCKED-EXTERNAL** | [ci.yml](../.github/workflows/ci.yml)、[native/CMakePresets.json](../native/CMakePresets.json)、[p2-b-ci 证据](../reports/evidence/p2-b-ci/20261124/README.md) | 2026-12-02（口径核对） | workflow 现为 **9 个 job**（gates / Linux gcc·clang / linux_media transport / linux_media capture / MinGW / MSVC / Go / Flutter / Android）。`origin/main` 已到 `2dda4613`，但 **Actions 是否跑过、跑成什么无法在本机验证**（无 `gh`，仓库私有不能网页查）——所以这一行不写"已绿"。本机等价复跑见本表其它行 |
| Windows 原生 `native/common` + `win_media` | ✅ 可用 | [win_media/tests/](../native/win_media/tests/)、[NYCD-92 报告](../reports/NYCD-92-host-lifecycle.md)、[desktop-ffi-v1.md](../docs/desktop-ffi-v1.md) | 2026-12-02 | MSVC `/W4 /WX` 全量构建 **0 告警** + `ctest` **25/25**（win_media 套件）；MinGW `ctest` **58/58**（今天本机复跑，[日志](../reports/evidence/status-truth/20261202/mingw-ctest.log)）。FFI **v1.18**（`NYCDESK_FFI_ABI=0x00010012`）、**54 个导出**；新增 `NYCDESK_ERR_ACCESS_DENIED=-12` / `NYCDESK_ERR_ALREADY_EXISTS=-13`，`nycdesk_listen_auth` / `nycdesk_listen_tls_auth` 带 `require_code` + `allow_unauthenticated`，老导出保留符号恒返回 `NYCDESK_ERR_UNSUPPORTED`。`pin_store` 并发首连竞争已根修（`FILE_SHARE_DELETE` + `FileRenameInfoEx` + 有界重试，NYCD-85） |
| TLS 总 deadline 与诊断 | ✅ 已落 | [p2-tls-fragmentation](../reports/evidence/p2-tls-fragmentation/20261124-112000/)、[W1.6b](../reports/evidence/w1-6b/20261124/README.md) | 2026-11-24（2026-12-02 未复跑） | Timeout/Eof/IoError 可区分；多 record / extra 明文 / 逐字节头由 W1.6b `tls_loopback`（11/11，真实 Schannel 记录层）覆盖，1.2-legacy 在 1809 实机 `.91` 通过。**这行的数字是 11-24 的**，没有今天的新证据 |
| 信令服务器 `server/signaling` | ✅ 可用（单实例） | [server/signaling/](../server/signaling/)、[W1.6 证据](../reports/evidence/w1-6/20261124/README.md)、[protocol.toml:40](../protocol/schema/protocol.toml) | 2026-12-02（Go 复跑） | 今天 `go vet ./...` + `go test ./... -race -count=1` **全 ok**（go1.26.3 windows/amd64：14 个包有测试全过、10 个包无测试文件）。W1.6 遗留的 `pub_key` TOFU 与 `relay` 方向**已随 schema_rev 8 进 schema**（`protocol.toml:40-45`、`:1182`、`:1198`），不再是 `BLOCKED-SCHEMA`。单实例模型未变；中继票据见 [docs/relay.md](../docs/relay.md) |
| 会话层双向化 | ✅ 已落（W1.3） | [W1.3 证据](../reports/evidence/w1-3-session/20261124/README.md)、[spec](specs/w1-3-session/spec.md) | 2026-11-24（未复跑） | `InputGrant` 租约 + 双向 pump + 媒体按 `stream_id` 分流 + 每方向释放 + 版本校验（修 F-05）；`grant_required` 仍为 false，三端升级后再翻 true |
| viewer / 本地输入（渲染与采集） | ✅ 全链闭环（纹理上屏自 2026-11-25 起不再 PARTIAL） | [desktop-ffi-v1.md](../docs/desktop-ffi-v1.md)、[W2.1](../reports/evidence/w2-1/20261125/README.md)、[W2.2](../reports/evidence/w2-2/20261125/README.md)、[frame_scaler.hpp](../native/common/include/nycdesk/media/frame_scaler.hpp) | 2026-12-02 | D3D11 共享纹理 + keyed mutex + NV12→BGRA 着色器；Raw Input 采集（五键 / 滚轮 / 扫描码 / `ReleaseAll`）。2026-12-02 抽出 `FrameScalerBase`（Win GDI 与 Linux CPU 两个实现共用校验与契约），修掉「ack 回了裁剪、发出去的还是整帧」 |
| 可视区裁剪 / 1:1 原生像素 / 视口切换 | ✅ 已合入并量化 | [viewport_crop.hpp](../native/common/include/nycdesk/media/viewport_crop.hpp)、[viewport_switch_bench.py](../tools/hil/viewport_switch_bench.py)、[viewport_crop_test.cpp](../tests/native/viewport_crop_test.cpp)、[protocol.toml:272](../protocol/schema/protocol.toml) | 2026-12-02 | 1:1 原生像素 **SSIM 1.0000 / pixel_diff_max=0**，2× 缩放 SSIM 0.9961，编码像素 **−77%**；视口切换实测（X11 抓屏档）首帧 **p95 47 ms**（判据 ≤300 ms）、**1.00 颗 IDR/切换**、**1:1 命中 8/8**；去抖：同矩形 4 次切换只强制 1 颗 IDR。会话 id 36/37 |
| Flutter 桌面 `apps/desktop_ui` | ✅ 可用 | [apps/desktop_ui/](../apps/desktop_ui/)、[desktop-ffi-v1.md](../docs/desktop-ffi-v1.md) | 2026-12-02 | `flutter analyze` **No issues**；`flutter test -j 1` **540 通过 / 2 跳过**（跨进程 e2e 需 `NYCDESK_HOST_E2E_EXE`，未给时跳过；给了跑 5/5）；`flutter build windows` 成功。必须 `-j 1`：`FakeAsync` 里 `Future.delayed` 是死等，会把整轮拖成假红。窗口模式 `NYCDESK_WINDOW_MODE=hidden|normal` |
| Android | ✅ 主控全链真机达成；被控端仅图标 | [apps/android/](../apps/android/)、[真机 13/13](../reports/evidence/realdevice/20261127/android-control/summary.json)、[G4A 功能证据](../reports/evidence/g4a/android/) | 2026-12-02（单测）/ 2026-11-27（真机） | 今天 11:19 本机跑过一次 `./gradlew :app:testDebugUnitTest --rerun-tasks` → **BUILD SUCCESSFUL**（23 tasks executed；不加 `--rerun-tasks` 会 `FROM-CACHE` 假绿），**用例数由 D 批（`chore/android-baseline-20261202`）落定**。真机全链数字仍是 **2026-11-27 的 13/13**（点击/按钮/滚轮/拖动/键盘 `nycdesk42`、注入 3.67 ms、31.1 fps），本轮无 Kotlin 行为改动，**不冒充今天**。剩余：被控端未实现、会话通道 TLS 缺 PFX |
| Linux `native/linux_media` | 🟡 capture/编码/注入可编可测；真实桌面 `BLOCKED-EXTERNAL` | [linux_media/README.md](../native/linux_media/README.md)、[WSL linux_media 日志](../reports/evidence/wsl/20261127/wsl-linux-media.log)、[frame_scaler_cpu_test.cpp](../native/linux_media/tests/frame_scaler_cpu_test.cpp) | 2026-11-27（10 套件 / 30 用例）；2026-12-02 新增缩放后端 | 今天补 `frame_scaler_cpu`（此前 ack 回裁剪却发整帧），测试文件已入仓但**本机没有跑**：全目标构建缺 `libva-dev`、无 Docker → 全目标 ctest `BLOCKED-EXTERNAL`。真实 GPU VA-API / 真实屏 RandR / XTest 落到真实应用同样 `BLOCKED-EXTERNAL`（需真 Linux 桌面机） |
| 摄像头 | ✅ Windows 采集 + 第二路流已合入；Linux 采集 ⛔ 未实现 | [camera_session.cpp](../native/common/src/session/camera_session.cpp)、[camera_mf.cpp](../native/win_media/camera_mf.cpp)、[camera_backend_linux.cpp](../native/linux_media/camera_backend_linux.cpp)、[protocol.toml:959](../protocol/schema/protocol.toml) | 2026-12-01（e2e 300 s） | 会话 id 32–35（`camera_list`/`start`/`stop`/`state`），第二路流走 `stream_id=1`；e2e 300 s：exit 0、`decode_errors=0`、`reconnects=0`。Linux 被控端**仍是 `supported=0 reason=v4l2_not_implemented`**（`camera_backend_linux.cpp:29`），不是"已支持"。2026-12-02 未复跑（需真摄像头） |
| 文件互传 | ✅ 双向已落（含续传与错误分档） | [file_transfer.cpp](../native/common/src/session/file_transfer.cpp)、[file-transfer-e2e.ps1](../tools/test/file-transfer-e2e.ps1)、[session-channels.md](../docs/session-channels.md) | 2026-12-02 | 六条消息 26–31。双向 p95（100 MB）：W↔W **8550 ms / 11.70 MB/s**、W↔L **12025 ms / 8.32 MB/s**；续传从 **37,748,736 字节**接上、最终 sha256 与源一致。错误路径四档（`OpenFile` 不再把"打不开"折叠成"不存在/成功"）+ 原子不覆盖改名；让路预算改按链路时间折算（1.66 → 8.5 MiB/s） |
| 远程解锁（阶段 1） | 🟡 阶段 1 已落；安全桌面阶段 2 `DEFERRED` | [unlock_service/README.md](../native/unlock_service/README.md)、[session-control.md](../docs/session-control.md)、[protocol.toml](../protocol/schema/protocol.toml) | 2026-12-01 | SYSTEM 助手服务（`NYCDeskInput`）+ 命名管道 + HMAC-SHA256 + 会话密钥文件（密钥永不上管道）+ 宿主侧 `nycdesk_unlock_ctl`；界面开关在设置页。协议侧 `unlock`/`unlock_ack`(20/21) 与 `unlock_service_get/set/state`(22–24) 自 schema_rev 14 起就在。**锁屏 / Winlogon 安全桌面（阶段 2）`DEFERRED`**，不记绿 |
| WebRTC 媒体通道 | ⛔ `DEFERRED`（未实现） | [session-channels.md](../docs/session-channels.md)、[三平台互控方案](plan/NYCDesk-三平台互控-实施方案-2026-11-24.md) | 2026-12-02（核对：仓库无实现） | 设计文档里作为备选讨论过，仓库里**没有任何 WebRTC 实现**。实际媒体路径是「同一条 TCP 首字节分流 + 20 B 头 + Annex-B H.264」。写这一行是为了让"没有"也有出处 |
| G1 出口（P1） | 🟡 待外部签字 | [stage-p1-g1-exit.md](../reports/stage-p1-g1-exit.md) | `24b7565`（2026-11-24 口径） | E2/E6 PASS（P1 口径）；P1 E8 基线（`24b7565`）是 ctest 25/25、dup 1.57%、metrics 0.8249。**当前数字看 §2**，别把 E8 基线当今天 |
| E9 外部安全评审 | 🔶 `BLOCKED-EXTERNAL` | [e9-security-review-package.md](../reports/e9-security-review-package.md) | `24b7565` | 材料齐，缺评审方 / 窗口期 / 签字；解锁条件见 [p1-closeout-conditional.md](../coord/p1-closeout-conditional.md) |
| A4 跨机 / E7-1809 真机 | ✅ 已闭环 | [A4](../reports/evidence/p1-lan-a4-cross/20261124-a4cross/)、[E7-1809](../reports/evidence/p1-e7/20261124-074410-1809/) | 2026-11-24（未复跑） | 笔记本（现 192.168.110.91）完成 A4 跨机与 1.2-legacy 验证；`.92` 不再作为依赖 |
| 三平台互控（G4） | 🟡 W↔W 五段 e2e PASS；长稳 1 项红；其余 4 方向 `DEFERRED` | [w-w 报告](../reports/g4-w-w.md)、[长稳报告](../reports/g4-longrun-w-w.md)、[RSS 根因](../reports/g4-longrun-rss-rootcause.md)、[方向汇总](../reports/g4-longrun-deferred.md) | 2026-11-26（2026-12-02 未复跑） | W↔W 五段 e2e PASS（**输入段判据 2026-11-26 已由回显改为落点**：`w_w_input_e2e.ps1` 8/8，改坏后 3/8；该脚本要交互式桌面、会真实注入，**不进** `runall.py`）。30 min 长稳 **FAIL**：`host_rss_drift` 5.64% > 5%，其余 8 项 PASS；根因已查（私有字节平坦、工作集一次性裁剪，非泄漏），判定不变、判据口径待裁定 |
| 真机验收（Android→Win / W↔W） | ✅ 2026-11-27 两条线全绿 | [Android 13/13](../reports/evidence/realdevice/20261127/android-control/summary.json)、[W↔W 8/8](../reports/evidence/realdevice/20261127/w-w/summary.json)、[方案](plan/NYCDesk-真机测试方案-2026-11-27.md) | 2026-11-27（未复跑） | 真机 `M2012K10C`(A13/arm64) + Windows 1920×1080。**Android 主控→Win 被控 13/13**：点击 `clicks 0→1`、按钮 `OFF→ON`、滚轮 `0→3`、拖动 `102,69`、键盘 `nycdesk42`、注入时延 3.67 ms、31.1 fps、`applied=66 rejected=0`。**W↔W 8/8**：拖动 `120,80`、时延中位数 5.89 ms。**不记绿**：Linux 真机（无设备）、Android 被控端（未实现）、Android 会话通道 TLS（缺 PFX，本轮显式明文）、手机→host 单程时延（本轮未测，`input_ack` 已具备载体） |
| Linux 用户态（WSL2 Ubuntu-22.04） | ✅ 2026-11-27 A/B/C **10/10**；今天全目标构建 `BLOCKED-EXTERNAL` | [汇总](../reports/evidence/wsl/20261127/wsl-summary.txt)、[Go 竞态](../reports/evidence/wsl/20261127/wsl-go-test.log)、[linux_media](../reports/evidence/wsl/20261127/wsl-linux-media.log)、[跨平台](../reports/evidence/wsl/20261127/wsl-cross.log) | 2026-11-27 | 2026-11-27 全量跑通（PASS=10 FAIL=0 SKIP=0）：Go `-race` 12 包、`signaling-linux` 真实进程 + healthz、TLS 1.3+CA+SPKI pin、明文被拒；`run-ci.sh` 10 套件/30 用例、真 Xvfb 抓帧 + 真 openh264（PSNR 71.17 dB）；Windows 客户端经 WSL 信令跨平台收帧。**2026-12-02 只做了 `parent_watch_linux.cpp` 的单文件 `-Werror` 编译与 WSL 行为验证**，全目标构建仍 `BLOCKED-EXTERNAL`（WSL 缺 `libva-dev`，本机无 Docker） |
| 被控端生命周期归属（NYCD-92） | ✅ 已落并合入 | [host-instance.md](../docs/host-instance.md)、[NYCD-92 报告](../reports/NYCD-92-host-lifecycle.md)、[host_instance_e2e_test.dart](../apps/desktop_ui/test/host_instance_e2e_test.dart) | 2026-12-02（`7af1db23`） | 根因是「没有定义宿主归谁」：`Process.start` 在 Windows 上不建立父子生存期关系，壳退出后宿主成孤儿并握着生产锁。修法：宿主 `--parent-pid <pid>`（父进程消失 → 走**正常收工**：放锁、删记录、停采集，非强杀）；壳起宿主时传自己的 PID；`--parent-pid` 不进参数摘要（否则"同版本同配置"永远不成立）。界面进被控页即盘点，给「PID/端口/启动时刻」+「接管它」（仅同版本同配置）「停止它」；孤儿不静默接管；"查不动"与"查到了坏结果"分开。判据是事实：宿主 **exit 0** + 记录被删 + 下一位 `lock=acquired`（跨进程 e2e 5/5）。Linux 侧 2026-12-02 已实测（`feat/linux-full-evidence`）：父进程被杀 → 宿主 exit 0 + `state=gone` + 记录被删 + 下一位 `lock=acquired`；同时修掉 `--parent-pid` 带尾巴的值被 `strtol` 静默截断（`7030abc` → `7030`，宿主会去观察陌生进程），现在一律 exit 2。**未验证**：会话进行中父进程消失的端到端 |

## 2. 当前数字（一次改全，不要各处各写）

| 项 | 值 |
|---|---|
| 协议版本 | `protocol_version=2`、`schema_rev=22`（`python protocol/codegen/gen.py --check`：12 个生成文件 up to date） |
| 消息数 / 错误码 | 49 条消息、31 个错误码（`gen.py --check` 口径，2026-12-02 实测） |
| 契约门禁项数 | 29（2026-12-02 复跑，`schema_rev=22`） |
| FFI（2026-12-02） | **v1.18**、`NYCDESK_FFI_ABI=0x00010012`、**54 个导出**；新增 `NYCDESK_ERR_ACCESS_DENIED=-12` / `NYCDESK_ERR_ALREADY_EXISTS=-13`；`nycdesk_listen_auth` / `nycdesk_listen_tls_auth` 带 `require_code` + `allow_unauthenticated`，老导出保留符号恒返回 `NYCDESK_ERR_UNSUPPORTED`（[desktop-ffi-v1.md](../docs/desktop-ffi-v1.md)） |
| ctest（2026-12-02 本机复跑，合并 `e91e2510` 后） | MinGW 侧 **58/58**、`win_media` MSVC 侧 **25/25**（`/W4 /WX` 全量构建 0 告警）；两份日志在 [evidence](../reports/evidence/status-truth/20261202/) |
| 门禁（2026-12-02 本机复跑，合并 `e91e2510` 后） | **9/9 PASS**（dup / boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics）；`--selftest` **38/38 DETECTED**；dup **14099 / 970779 / cap 14562**（余量 **463**，比例制 1.5%；NYCD-93 抽公共段把余量从 104 拉回 446）、647 文件、input_digest `e5a7aac24aea`；boundary 144 文件 0 违规；common_sync 63 源 / 62 清单；contract 29 项（schema_rev=22）；scancode 102；secret 714 文件 0 泄漏；trustpin 426 文件 0；authgate 808 文件 / 38 声明全白名单 / evidence 16/16；metrics reuse **0.6969**、platform_loc **27804**。余量 463（低于 200 才算黄色）；新代码仍要先找 `test/support/` 复用 |
| 门禁编码稳定性（2026-12-02 本机复跑） | `python tools/test/ci_encoding_test.py` → **FAIL**：三种编码口径下 `runall --json` 都能解析、`exit=0`、`gates=9`，但脚本断言 `len(gates) == 5`。**这是测试过期，不是门禁红**——修法是让它按 `runall` 自报的道数比对，不许改断言糊过去 |
| Flutter（2026-12-02 复跑） | `flutter analyze` No issues；`flutter test -j 1` **544 通过 / 2 跳过**（跨进程 e2e 需要 `NYCDESK_HOST_E2E_EXE`，未给时跳过；给了是 **5/5**）。比 `2dda4613` 的 540 多 4 条，正是 NYCD-97 加的那批；`flutter build windows` 成功 |
| Go（2026-12-02 本机复跑） | `cd server/signaling && go vet ./... && go test ./... -race -count=1` 全 `ok`（go1.26.3 windows/amd64：14 个包有测试全过、10 个包无测试文件） |
| Android | 2026-12-02 11:19 本机跑过一次 `:app:testDebugUnitTest --rerun-tasks` → **597 用例 / 0 失败 / 0 跳过**（23 tasks executed；必须带 `--rerun-tasks`，否则 `FROM-CACHE` 假绿）。真机口径仍是 2026-11-27 的 13/13 |
| Linux 用户态（2026-12-02 全目标实测） | WSL2 Ubuntu 22.04 / GCC 11.4 / Xvfb `:99`：`native/linux_media` ctest **14/14（58 用例 / 0 失败）**、`native/host` **114/114 链接成功 + ctest 15/15、跳过 0**，两侧 `-Werror` **0 告警**。`BLOCKED-EXTERNAL` 解除——`libva-dev` 2026-11-26 就装好了，真正缺的是 `docs/linux-host.md` 依赖表没列它，而 `native/host/CMakeLists.txt:37` 强制 `NYCDESK_LINUX_CAPTURE=ON`，照旧文档装必在 configure 期 FATAL。警惕 `ctest` 不带 `DISPLAY` 时 X 套件「跳过即通过」：现在的数来自 `NYCDESK_REQUIRE_X11=1` + 跳过标记 0 的那一次 |
| G4 矩阵（2026-11-26 口径，未复跑） | `W↔W` e2e 五段 PASS；长稳 30 min 8/9（host RSS 5.64%）；其余 5 方向 DEFERRED。输入**落点**另有验收命令 `tools/test/e2e/w_w_input_e2e.ps1`（2026-11-26 实测 8/8）；它需要交互式桌面、会真实注入，**不进** `runall.py` |
| 控制功能完成度（2026-11-26 复盘，**未复核**） | 控制清单 30 项真实完成度 **24/30**，剩余 6 项全为 UI 展示层。当轮报的 Flutter 139/139、Android 121/121、native 310/310、门禁 5/5 已被今天更大的套件取代（见本表上几行），**不要引用那组旧数字**。详见 [全项目复盘](NYCDesk-全项目复盘-2026-11-26.md) |
| 视口 / 1:1（2026-12-02） | 1:1 原生像素 **SSIM 1.0000 / pixel_diff_max=0**；2× 缩放 SSIM 0.9961；编码像素 **−77%**；切换首帧 **p95 47 ms**、**1.00 颗 IDR/切换**、**1:1 命中 8/8**（口径与工具见 `tools/hil/viewport_switch_bench.py`） |
| 文件互传（2026-12-02） | 100 MB 双向 p95：W↔W **8550 ms / 11.70 MB/s**、W↔L **12025 ms / 8.32 MB/s**；续传从 **37,748,736 字节**接上、最终 sha256 与源一致（`tools/test/file-transfer-e2e.ps1`） |

## 3. 下一批（按依赖，不并行抢写）

### 3.0 当前批次（2026-12-02）

**已合入**：NYCD-92 宿主生命周期归属（`--parent-pid` 看门狗 + 界面可接管/停止 + 孤儿判定，main 到
`7af1db23`）；NYCD-93 抽公共段把 dup 余量从 **104 拉回 446**（`4bf4fe44`）；NYCD-97 被控页说清
「关窗 ≠ 停止被控」+ 动作名单一来源（`925e0c96`）。都已推到 origin，main 当前 `d21d9771`。

**并行中的四批**（每批一条工作线程、各自分支、各自报告；完成后由主线程复验→合并→推送）：

| 批次 | 做什么 | 分支 | 判据 |
|---|---|---|---|
| B | 会话进行中父进程消失：native 用例断言 `RunHost` 返回 Ok + 假后端收到 **ReleaseAll** + `session.done`；`host-instance-accept.ps1` 加 `--parent-pid` 用例 | `test/host-session-parent-exit` | 用例名字在 `ctest -R … -V` 输出里出现；不许用注入计数证明放键 |
| C | Linux 全目标构建 + ctest（WSL 装 libva-dev 后跑 `native/host` 与 `native/linux_media`） | `chore/linux-full-build-evidence` | ctest 数字 + `nycdesk_host --help` 里有 `--parent-pid` |
| D | Android 当前数字（`:app:testDebugUnitTest --rerun-tasks`） | `chore/android-baseline-20261202` | 用例数与 `build/reports/tests/.../index.html` 一致 |
| E | 被控页写清「关窗 ≠ 退出」+ 谁负责收尸（本界面起的 vs 接管来的） | `fix/controlled-close-vs-quit-copy` | waiting 阶段有、idle 无；接管态文案与自起态不同 |

四批都不 push、不合并；合并与推送由主线程按 B→C→D→E 顺序做（每批先跑门禁再合）。
**E 已由 NYCD-97 落地**（`becdebd3` 提交 + `925e0c96` 合并），B/C/D 仍在并行。

**NYCD-92 的五条判据（保留；完成的给证据）**：

1. ✅ **父进程消失 → 宿主走正常收工（exit 0，不是被强杀）**：`apps/desktop_ui/test/host_instance_e2e_test.dart`（跨进程 5/5，含两条父进程消失用例）。
2. ✅ **实例记录被删、锁真的放回**：同一用例断言 `host_instance-*.lock` 消失、同参数再起是 `lock=acquired`（不是 `adopted`）。
3. ✅ **`--parent-pid` 不进参数摘要**：`native/common/src/platform/host_instance_meta.cpp` + `tests/native/host_instance_meta_test.cpp`（否则"同版本同配置"永远不成立）。
4. ✅ **界面进被控页即盘点**：`apps/desktop_ui/lib/src/controlled/controlled_host.dart` 给 PID / 端口 / 启动时刻，同版本同配置才给「接管它」，否则只给「停止它」（`test/controlled_page_test.dart`）。
5. ✅ **孤儿判定**：`apps/desktop_ui/lib/src/controlled/duplicate_host_probe.dart`——孤儿不静默接管；「查不动」不断言（宁可漏判一个孤儿，也不给健康宿主一个「停止它」）。

唯一没闭环的那条（**会话进行中**父进程消失）就是上表的 B 批。

**C 推翻的两条前提**（别再照旧说法派工）：

1. WSL **不缺** `libva-dev`（2026-11-26 就装了；`va/va.h`、`libva.pc`、`libva-drm.pc` 都由它提供）。真正的问题是
   `docs/linux-host.md` 依赖表没列它，而 `native/host/CMakeLists.txt:37` 强制 `NYCDESK_LINUX_CAPTURE=ON`、
   `native/linux_media` 用 `pkg_check_modules(... REQUIRED)` —— 照旧文档装必在 configure 期 FATAL。
2. `--parent-pid` 的 `strtol(..., nullptr, 10)` 不查 endptr：`7030abc` 被静默吃成 `7030`，宿主转去观察**另一个**进程，
   而日志里 `state=armed parent_pid=7030` 与正常绑定长得一样——比「没绑定」更坏。已修成非法值一律 `exit 2`。

**并行纪律**：同一段代码只能有一个 owner。B 与 C 都在动 `native/host/main.cpp` 的 `--parent-pid` 段，C 已合入，
B 落地前必须 `git merge main` 再验证；同一块代码两个 owner 同时改，最后一定要花时间解冲突，还容易把对方的证据覆盖掉。

**仍然 `BLOCKED-EXTERNAL` / `DEFERRED`**：E9 外部安全评审、剩余 4 方向真机 e2e、生产 PKI pin 下发、
长稳 30 min 的 RSS 判据裁定、Actions 远端运行结果核对（本机无 `gh`）。


### 3.1 历史（2026-11-26 口径，按依赖记录，勿再当"当前"）

> **2026-11-26 复盘结论优先**：控制链路已完整，剩余缺口集中在「用户知不知道自己被拦了」。建议下一批按 [全项目复盘 §7](NYCDesk-全项目复盘-2026-11-26.md) 的 8 项顺序（约 6.7 人日，无架构变更）执行，其中 Q1/Q2/P2 三项为纯展示层、可一批完成。

1. **W1.1 + W1.2 + W1.3**（已提交 `7373cad`/`b00ade4`）：schema v3 + codegen + 契约门禁 28 项 + 会话双向化。
2. **W1.4–W1.6**：transport 抽象（W1.4 完成）、viewer 契约 + offscreen 参考实现（W1.5 完成，真实平台实现待 W2/W3）、信令补齐（W1.6 完成，`BLOCKED-SCHEMA` 部分见请求文件）；安全闭包 W1.6b 完成（R-10/R-11 闭环）。
3. **P2-A 静态页已落**（连接/配对 + 会话壳，`b4078bd`）；完整业务 UI 待 W1.5 + W2.1/W2.2。
4. **P2-B**：B1 CI/Presets、B2 结构化日志、B3 指标事件化已完成；B4 按「不另建测试二进制」收口（4 已覆盖/1 自动可测/2 部分/3 `DEFERRED`）；**B5 30 分钟门 PASS（6/6），8 小时门 `DEFERRED`**；四项证据 README 就位，P0.7 提交待批准（见 [coord/status.md §41](../coord/status.md)）。
5. **W2/W3/W4 平台线首轮已落地**（W2.1–W2.4、W3 基础层、W4 骨架；证据见 §1 各行）；纹理上屏、真实 Raw Input 投递、Linux 真实 X11/VAAPI/XTest、Android 被控端与真机 HIL 仍为 `PARTIAL`/`DEFERRED`/`BLOCKED-EXTERNAL`，不记为通过。
6. **W5 矩阵验收已收尾**：W5.1 六份方向报告 + `W↔W` 五段 e2e PASS（其中**输入段的落点判据 2026-11-26 由 NYCD-19 更正并复验**，原判据是回显，见 [w-w 报告 §4](../reports/g4-w-w.md)）；W5.2 三十分钟长稳 `W↔W` **FAIL**（host RSS 5.64% > 5%，其余 8 项 PASS）；W5.3 打包/SBOM/发布文档与证据就位；收尾门禁 5/5 已复跑。后续待办：① 用户批准 W5 批次提交与推送（此前批次已提交）；② 长稳 RSS 尖峰根因排查（不改阈值）；③ 按解锁条件推进纹理上屏、R-10 生产接线、D-052 注入决策、W4 真机与跨平台方向；④ RSS 尖峰根因已排查（见 [根因报告](../reports/g4-longrun-rss-rootcause.md)：非泄漏，判定仍 FAIL，判据口径变更待 lead/评审裁定）。
7. **G4A 双轨并行批次（用户 2026-11-25 指令，当前最高优先）**：以 `nycdesk-dual-track` 团队两智能体并行——win-agent 负责桌面内容、android-agent 负责 Android 主控功能，文件所有权互斥，lead 统一收口。
   - **Win 轨已落**：纹理桥（`TextureRegistrar`+`OpenSharedResource1`+D3D11 GPU surface，含 Dxgi 回退）、常驻会话（`nycdesk_connect_persistent` + 取消检查点）、FFI v1.1.0/ABI 0x00010001、打包 portable/MSIX 均含 DLL；`flutter analyze` 0、`flutter test` 21/21、`build windows` 成功、lifecycle 四步 PASS。
   - **Android 轨已落**：真实 TLS 1.3+SPKI pin 信令握手、P2P `session.input` 输入通道、单线程后台发送；`assembleDebug` + JVM 21/21；Redmi K40 真机端到端（signaling/host 日志双向实证），错 pin 如实报错。被控端维持仅图标。
   - **合并复验（lead 独立执行）**：门禁 5/5 PASS（dup 5331/322437=1.65%、boundary 0、contract 28、secret 0、metrics reuse 0.7634）；Flutter 21/21、Android 21/21 均复跑一致；改动均在各自白名单内，未越界。
   - **第二轮（media-researcher + peer-agent + 两轨续派，15:21 核验）**：
     - **媒体通道裁决已出**：[media-decision.md](../reports/evidence/g4a/research/media-decision.md)（5 问 file:line 证据）——媒体与 JSON **复用同一条明文 TCP**（首字节 `0x02` 媒体/`0x7B` JSON），非 UDP/DTLS；20B 头按 `frag_total` 收齐成帧（EndOfFrame 接收端不读）；`Encrypted` bit3 收发都不碰、明文 Annex-B H.264 无需解密；Android 可纯 Kotlin MediaCodec 直出 Surface，无需 JNI。**已解锁 Android 画面解码开工**。
     - **LAN IP 缺陷已闭环**：`native/host/lan_address.hpp` 新增 LAN 探测决策，host 默认上报可路由 LAN IPv4（127 需显式 `--advertise`）；android-agent 真机 E2E 确认 `lookup_reply.candidates[].addr=192.168.110.228:60002`（非回环）+ input_rx，从单测/编译门禁到真机全链闭环。
     - **Win frame pump**：落帧回调 → `NYCDESK_EVENT_FRAME_READY` → Dart → `MarkTextureFrameAvailable` 通知链全通；ABI 升 `0x00010002`/v1.2.0；Flutter **25/25**。**缺口**：native/common `RunClient` 解码帧只落盘/比较，未 Present 到 FFI renderer，通知链尚无触发源（正在接线）。
     - **Android 输入 + SRP**：修复裸 JSON bug（此前 applied=1 实为 release_all 兜底，信封帧被丢弃；改裸 JSON 后 host 真收 55 条 input_rx）；补 MouseMove/Button/Wheel/Relative；纯 Kotlin SRP-6a（RFC5054-2048/SHA256）真机与 C++ host 互操作（srp_ok / srp_failed AUTH_FAILED）。JVM **28/28**。
     - **合并复验**：Flutter 25/25、Android 28/28、CTest **32/32**、门禁 5/5（dup 5330/330965、metrics 0.7624），均在各自白名单内、无越界、无 git 写。
   - **画面最后一环已达成（15:30 终验）**：① **Android 画面真正上屏——真机证明**：MediaCodec video/avc 直出 Surface，host `video_tx frames=271` / App 收帧 270·丢弃 0，截图显示 stimulus 图案且 PARTIAL 撤销（[media-e2e-final.png](../reports/evidence/g4a/android/media-e2e-final.png)）；② **Win 解码帧→FFI 纹理 Present 已接线**（`ClientConfig.on_decoded_frame` → `renderer->Present`，weak/shared_ptr 规避竞态），代码链与 CTest 32/32 通过；交互式桌面目测于 16:32/16:36 补上并通过（见下条，黑屏两处根因已修复）。终验：Android **34/34**、Flutter **25/25**、CTest **32/32**、门禁 5/5。
   - **Win 画面交互式桌面目测已补上并通过（16:32/16:36，lead 独立复核）**：黑屏两处根因——① 纹理句柄 NT/keyedmutex 与 ANGLE legacy `OpenSharedResource` 不兼容；② FFI persistent 会话缺 `receive_sec` 未进 `RunVideoClient` 收帧分支——均已修复（legacy DXGI shared handle + `Flush()`、`config.receive_sec` 兜底）；[fixed-04.png](../reports/evidence/g4a/win-desktop/fixed-04.png) 等三张截图稳定显示 stimulus 图案。此前「代码已通、环境无法无人值守验证」的 PARTIAL 撤销。终验：Flutter analyze 0 / test 25/25 / build windows 成功、CTest 32/32、build_win_media 零告警、门禁 5/5。
   - **双端并发远程控制实测（16:46–16:56，两智能体同时开工）**：用户令「两个智能体同时打开 android 和桌面端进行远程控制测试」。因 host 是**单连接模型**（`host_runner.cpp:236-247` 只 accept 一条），采用两个独立 host（Android 端口 47777 / 桌面端口 47802）各连各的，两端证据分别见 [Android](../reports/evidence/g4a/dual-e2e/android/README.md)、[桌面](../reports/evidence/g4a/dual-e2e/desktop/README.md)。**Android 三段通过**：TLS1.3+pin 信令握手→lookup→P2P 连上；真机画面收帧 270·丢弃 0（[01-connected-video.png](../reports/evidence/g4a/dual-e2e/android/01-connected-video.png)，彩色渐变上屏）；输入真机 `已发送 19 / 回显 21`、回包裸 JSON `{"kind":"ReleaseAll",...}`（[05-input-only.png](../reports/evidence/g4a/dual-e2e/android/05-input-only.png)）。**桌面两段通过、一段受限**：连接经 SRP-6a 双方 `srp_ok` + `session.start`（note：桌面 app 是**直连 P2P**，无 signaling lookup/设备发现 UI，会话页「TLS 已协商·pin 已校验」为 `SessionSummary` 展示字段，真正 TLS1.3 在 host↔signaling）；画面 `video_rx frames=453 dropped=0 decode_errors=0`，10 张间隔截图中 stimulus 图案稳定显示但**仅占视频区左上小块**（240×180 小 stimulus 图，YAVG≈37 vs 上轮填满时 112，填充不完整的现象如实记录）；**输入段桌面 app 侧无输入板 UI、无法自动触发，不记绿**——仅 CLI `--input-selftest` 后端验证 15 条 `input_rx` / `applied=16 rejected=0`（[input-selftest.out](../reports/evidence/g4a/dual-e2e/desktop/input-selftest.out)），明确标注非桌面 app 输入（该入口 2026-12-01 已整条删除，见 [docs/test-injection-gate.md](../docs/test-injection-gate.md)）。**关键纠正**：桌面 `NYCDESK_AUTOCONNECT` 省略 code 时默认填 `000000`（main.dart:23）→ 进入 `config.srp_code`（nycdesk_ffi.cpp:273）→ `client_runner.cpp:544` 只要非空必走 SRP；故两端 SRP 配置必须匹配（最终桌面 host 开 `--require-code 310002` + app code 310002 一次通过；不开则 `SRP_TIMEOUT`，见 [app-nocode.out](../reports/evidence/g4a/dual-e2e/desktop/app-nocode.out)）。环境障碍如实记录：防火墙仅放行 39000/47777，47801/47802 无入站规则且需管理员才能改；测试进程已按 PID 精确清理，无残留。
   - **手机显示真实桌面画面已达成（17:19 终验，用户明确要求「真实图像、非截图转发」）**：此前手机画面为 host `--stimulus-bmp` 喂的固定测试图；本轮去掉该参数、加 `--capture gdi`，host 连续抓真实 1920×1080 Windows 桌面并编码推送，手机 MediaCodec 解码上屏，**App 端零改动**。[真实桌面证据](../reports/evidence/g4a/real-desktop/android/README.md)：host `capture_level=gdi degraded=0`、`video_tx frames=136 bytes=2909307`（≈21390 B/帧 vs stimulus ≈214 B/帧）；[final-A/B/C.png](../reports/evidence/g4a/real-desktop/android/final-A.png) 三张活会话截图（lead 逐张图像核验）中动态窗口时间 17:19:32→34→36、帧计数 049963→050214→050473、红点位置、App 收帧 40→70→100 四项同步递增，可见真实中文窗口 + 任务栏图标，host 17:19:38 才 session.done（三张均在会话存活期内）——实时帧流而非静态图/截图转发，已证伪。截图/落盘 BMP 仅取证，不参与传输。
   - **桌面窗口显示模式已可配置（17:37，用户要求可选隐藏/不隐藏 + 任务栏恢复）**：新增环境变量 `NYCDESK_WINDOW_MODE=hidden|normal`（大小写不敏感、默认 normal）。改动仅 runner C++（`main.cpp` 读 env → `FlutterWindow(project, hidden)` → `Win32Window::Create(..., hidden)`；`win32_window.cpp` 用 `CreateWindowEx(ex_style= hidden?WS_EX_TOOLWINDOW:0)`、`Show()` 在 hidden 下 no-op；`flutter_window.cpp` 首帧回调 `if(!hidden_) Show()`）+ [docs/desktop-ffi-v1.md §10](../docs/desktop-ffi-v1.md)。**实测（[window-mode 证据](../reports/evidence/g4a/window-mode/README.md)）**：normal 初始 `visible=true`、`ex_style=0x100`（无 toolwindow 位）、`style=0x14cf0000`；`SW_MINIMIZE` → `IsIconic=true`；`SW_RESTORE` → `IsIconic=false`、矩形复原 10,10–1290,730（标准重叠窗口 + 无 WS_EX_TOOLWINDOW ⇒ Win32/Shell 保证任务栏图标、可点击恢复；任务栏按钮为 Win11 XAML 合成、工具读不到文字，故以窗口样式语义为证而非伪造视觉断言）。hidden：`ex_style=0x180`（toolwindow 位=true）、`visible=false`、进程常驻且收帧 453·decode_errors=0·无自我退出。flutter analyze 0 / test 25/25 / build windows 成功。**窗口"消失"真因是进程被 shell 会话回收、非 app 隐藏；无人值守仍须后台任务保活**。
   - **仍 PARTIAL/未做（不记绿）**：① 生产 PKI pin 下发（当前 devcert 内嵌）；② 真机五段 e2e 与其余 4 方向 `DEFERRED`；③ 代理重复键需 `env -u` 绕开构建；④ 桌面 app 输入板 UI 缺失（输入段仅后端 CLI 验证，桌面端交互输入不记绿）；⑤ 桌面 240×180 stimulus 只填视频区左上小块、未铺满（画面真实但填充不完整，待布局/缩放裁决）。
   - **存疑已裁决（2026-11-25，见 [后 G4A 收口规划 §4](NYCDesk-后G4A收口规划-2026-11-25.md)）**：`version` 统一为 2（仅文案）；UDP 残留常量保留并标注「未实现」、`Encrypted` bit3 不启用、`keyframe_request` 维持未接线（后续增强）、240×180 stimulus 小块非缺陷（真实 GDI 1920×1080 已全屏通过）、SRP 不强制（仅显式 code 握手）、H265 不要求 / 120ms 超时维持。
   - **架构决策（2026-11-25）**：明确否决「信令服务器改 frp 模式」，保持现有信令 + P2P 直连架构；评估存档 [frp-migration-assessment.md](../reports/frp-migration-assessment.md)。
   - **控制功能缺口盘点已成清单（2026-11-25）**：[控制功能任务清单](NYCDesk-控制功能任务清单-2026-11-25.md)——鼠标模拟/触摸/键盘/输入法/缩放/多屏共 7 组 30 项任务，含能力矩阵、三条硬约束（缩放与坐标强耦合同批交付、输入法必须扩协议不可用扫描码冒充、UIPI 属系统边界不绕过）、P0/P1/P2 批次（3.5 / 6.5 / 7–12 人日）与四轨文件所有权分工。**核心结论**：注入链路已完整，缺口集中在主控端交互层与协议表达能力——Android 只发移动+释放（点不动）、桌面键盘 down 即 up（Ctrl 组合与长按失效）、协议 `InputKind` 仅 5 种无文本通道（中文输入法物理不可用）、两端画面拉伸填满无宽高比。
   - **W5+G4A 已提交并推送**：`e1133c3`（262 files / +12421 / -600），origin/main 已同步至 `e1133c3`。
   - 证据：[G4A 界面](../reports/evidence/g4a/20261125/README.md)、[G4A 功能](../reports/evidence/g4a/android/)、[媒体裁决](../reports/evidence/g4a/research/media-decision.md)；收口排期见 [后 G4A 收口规划](NYCDesk-后G4A收口规划-2026-11-25.md)。
   - **桌面主控 app 交互输入闭环已落地（2026-11-25，待提交）**：补上 G4A 唯一不记绿项。native 新增 `InputInjector`（线程安全队列 + 会话内单调 seq）挂 FFI `State` 跨轮持久（常驻会话 15s 一轮重连不丢队列）；`client_runner.cpp:346-380` 在会话线程 `session.Pump()` 后泵出裸 JSON `session.input`，UI 线程 `nycdesk_send_input` 只入队不碰 channel（单写者）；FFI ABI 升 **v1.3.0 / 0x00010003**，新增第 30 个导出 `nycdesk_send_input`（kind/button 枚举、x_norm/y_norm>10000、wheel/scan_code/modifiers 越界 → `INVALID_ARGUMENT`），仅 `connect_persistent` 会话挂载、CLI/一次性会话零回归。Dart 侧 `DesktopNative.sendInput` + 会话页 `SessionInputPad`（鼠标区拖动/点击/滚轮 + 方向键/常用键，坐标 0..10000 归一，会话存活才启用）；老 DLL 缺符号降级 `UNSUPPORTED`。**队列丢弃策略**（`DropOldestSafe`）经三轮加固为「永不丢弃 toggle up」三段式（丢非 toggle → 丢任意 down → 极端全 up 兜底 pop_front 并补发 `ReleaseAll` 复位），并修掉 `TakeReleaseAllIfPending` 的 seq 倒序竞态（锁内 `!queue_.empty()` 拒绝）。**验证**：CTest **33/33**（`input_injector` **12/12**，含 verifier 卡键反例回归 + seq 倒序回归）、门禁 **5/5**、Flutter analyze 0 / test **30/30** / build windows 成功、build_win_media 零告警、CLI smoke 不回归（200/200、16/16）。**E2E 记绿口径**：UI 手势→`sendInput` 由 widget 测试覆盖、`sendInput`→host 由 `client-e2e.out`（8 次 rc=0）+ `host5.log`（8 条 `input_rx` seq 0..7）覆盖，两段合并证闭环；**如实声明未做真实 GUI 点击**（computer-use 隔离桌面所限，不伪造），证据 [README](../reports/evidence/g4a/desktop-input/README.md)。
   - **桌面全键盘 + 扫描码表已落（2026-11-25/26，待提交）**：新增 `apps/desktop_ui/lib/src/session/scan_code_map.dart`（PC/AT Set-1 共 102 键、E0 扩展位折叠、未收录键返回 null 不猜）与会话页 `KeyboardForwarder`（body 外层 `Focus`+`onKeyEvent`，物理键 down/up 转发，会话断开补发 up 防卡键，不拦截系统快捷键）；新增 `test/scan_code_map_test.dart`、`test/keyboard_forwarder_test.dart`。验证：`flutter analyze` **No issues**、`flutter test` **62/62**。**不记绿/差异**：① K5 原要求「三端共用同一份生成数据」——2026-11-26 补：三端表已收敛到共用期望值 `tests/fixtures/keymap/scancode_contract.json`（102 条），新增第 6 道门禁 `scancode`（`tools/ci/check_scancodes.py`）双向核对 Dart / Kotlin / C++ VK / Linux evdev 四张表，并禁止手写扩展位常量；顺带修掉 Linux 表把 NumLock 写成 `0x0045`（应为 E0 45）的真实漂移。生成链路（codegen 直出四端）仍是后续；② 远端真实注入未在交互式桌面复验（GUI 自动化受限）；③ 长按连发依赖被控端自身 repeat，未验证。
