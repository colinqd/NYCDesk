# NYCD-201 光标通道落地（schema_rev 26，三端本地合成）

> 分支 `nycd201`（已 rebase 到 main `eeda1d1f`），**本地提交，未 push、未开 PR**
> （用户 2026-11-26 明令暂不同步 GitHub）。

## 1. 结论

`docs/session-channels.md` §3 的「光标通道」落成代码：`schema_rev 25 → 26`，只新增三条会话消息
（42 `session.cursor` / 43 `session.cursor_shape` / 44 `session.cursor_shape_request`），既有字段
一字节未动。被控端按 60 Hz 采样系统光标、单槽只保留最新、形状按内容哈希去重；主控端 Android
与桌面壳各自在本地合成光标（同一套落点判据），视频 3 fps 时光标仍独立采样与刷新。

**模拟机闭环这一轮跑通了**（上一版报 DEFERRED 的那一段）：宿主 `cursor_tx rows=86
shapes=1 shape_bytes=1024`，App 侧 `cursor_rx rows/s=12.0 rows=40 baked=0 pts=333000
presented=333000 delta=29 at=7396,7120`，两张截图里箭头分别在 (801,1304) 与 (355,1007)，
逐像素差分只剩这两个位置 —— **一颗指针，且跟着手指走**。

跑通的过程里抓到并修掉 **5 个会让「一颗指针都没有」或「指针钉死」的缺陷**，全部在本轮新代码里，
每个都先跑红再改绿（详见 §3.4）。另外查清两条**与光标无关、但一直被误判**的现场：
SRP `AUTH_FAILED` 的真实成因（TOFU 弹窗 + 客户端口令未规范化）和「连过一次的地址再连必失败」。

## 2. 三端逐条对 §3

| § | 要求 | 落地位置（分支上的文件） | 状态 |
|---|---|---|---|
| 3.2 | WGC `put_IsCursorCaptureEnabled(0)`；GDI/DXGI 直接翻 bool；拿不到 session2 如实 `NotSupported` | `native/win_media/capture_wgc.cpp`、`capture_gdi.cpp`、`capture_dxgi.cpp`、`media_engine.cpp`、`win_internal.hpp` | 已实现 |
| 3.3 | 三条消息 + 协商 | `protocol/schema/protocol.toml`（42–44）、`protocol/schema/errors.toml`、`protocol/profiles.toml`、`native/common/src/session/cursor_channel.cpp`、`apps/android/.../protocol/CursorMsg.kt` | 已实现；协商信号 = 客户端首条 `cursor_shape_request{shape_id:0}`（写进 §3.3） |
| 3.4 | 归一坐标 0..10000，与 `session.input` 同口径 | `cursor_channel.cpp`（`CursorNormalize`）、`android/.../net/CursorChannel.kt`、`desktop_ui/lib/src/session/remote_cursor.dart` | 已实现（口径按「目标屏完整矩形」，理由写进 §3.4） |
| 3.5 | `pts_us` 对齐 + `transform_version` 几何版本 | `cursor_client.cpp`（`OnFramePresented`）、`VideoDecoder.kt`（`onPresented`）、`client_runner.cpp`（`drain_decoded`）、`cursor_channel.cpp`（毫秒截断，见 §3.4-③） | 已实现并实测 |
| 3.6 | 热点 / DPI / 多显示器原点 | `cursor_bake.hpp` 的 `CursorShape.hotspot_*`、`remote_cursor.dart`（`hotspot * scale`）、`CursorChannel.kt` | 已实现；双屏跨屏未实测（DEFERRED） |
| 3.7 | 形状 LRU 32 + 请求重发 + 降级 | `cursor_client.hpp/.cpp`、`CursorChannel.kt`、`host_runner.cpp`（`SetCursorBaking` 失败即不启用） | 缓存与协商期降级已实现；**运行期回退未实现**（需要第四条 `session.cursor_fallback`，本批只批三条），已在 §3.7 与 §5 标明 |

## 3. 验收

### 3.1 编译与测试（本轮实测，均在合并后的最终树上）

| 项 | 结果 |
|---|---|
| MSVC `/W4 /WX` 全量（`bash tools/build/build_win_media.sh`） | **PASS，0 告警**（`nycdesk_ffi.dll` / `nycdesk_host.exe` / `nycdesk_client.exe`） |
| MinGW `ctest` | **87/87 通过**（含新增 `cursor_client_unbakes_on_the_first_cursor_row`） |
| 协议生成物 `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=26, messages=58, errors=34)` |
| Android `:app:testDebugUnitTest --rerun-tasks` | **1382 通过 / 0 失败 / 3 跳过**（基线 1366/0/3，新增 16 条） |
| Flutter `flutter analyze` | `No issues found!` |
| Flutter `flutter test -j 1` | **809 通过 / 2 跳过**（基线 798/2，不回归） |
| 门禁 `python tools/ci/runall.py` | **10/10 PASS**；dup `tokens=22344 cap=22906 headroom=562`、`input_digest=e4409a5be8f0`；boundary `win_media 15100 / android 15091 / linux 7341`，violations=0 |
| 门禁自测 `runall.py --selftest` | **44/44 DETECTED** |

平台层 LOC 上限**没有抬**（`native/win_media` 仍 15100，零余量；Android 15091/15100）。
`rules.lock.json` 只因 dup 基线随新增代码上移而重签一次（`--why` 已写进锁文件）。

### 3.2 单测钉住的东西（每条都能红过）

- `tests/native/cursor_channel_test.cpp`（8 条）：单槽只保留最新、60 Hz 节流、形状内容哈希去重、
  几何变化 bump `transform_version` 并立刻同步位置、`OnShapeRequest` 重发与 miss 记账、
  **收到 cursor 即解除烘焙**（先红 7 处断言）。
- `tests/native/srp_handshake_test.cpp`：`srp_failure_codes_are_not_collapsed` —— 换回旧的
  「一律 AUTH_FAILED」写法会红 6 处断言。
- `apps/android/.../CursorChannelTest.kt`（10 条）：同一组判据的 Kotlin 版；「一条 cursor 都没来时
  按烘焙处理、来了之后立刻画」与「显式烘焙仍优先，下一行 cursor 再解除」两条先红（2 条用例失败）。
- `apps/android/.../ControllerAuthTest.kt`：`srpCodeIsCanonicalNotRaw`（先红：
  `expected:<[ABCD]2345> but was:<[abcd-]2345>`）。
- `apps/desktop_ui/test/remote_cursor_test.dart`（5 条）：四角/中心落点误差 ≤1 px、热点参与换算、
  letterbox 之外不画（`Rect.contains` 不含右下边界那条把它逼出来）。

### 3.3 模拟机闭环（本轮跑通，AVD `nycdesk-test` / `emulator-5556`）

环境：宿主 `nycdesk_host.exe --listen 0.0.0.0:47908 --require-code 123456 --serve --echo-only
--allow-input --video --fps 3 --stimulus-bmp stimulus1920.bmp --cursor-synthetic`；
模拟机 `adb reverse tcp:47908 tcp:47908`，App 直连 `127.0.0.1:47908`。

| 读数 | 原文 |
|---|---|
| 宿主通道激活 | `cursor_channel active=1 baked=0 transform_version=0` |
| 宿主发送侧 | `cursor_tx rows=86 unchanged=1532 coalesced=0 shapes=1 shape_bytes=1024 requests=0 read_fail=0 send_fail=0 x=3271 y=2241 seq=86` |
| App 接收侧 | `cursor_rx rows/s=12.0 rows=40 total=42.1 cached=1 req=0 delta=29 at=7396,7120 stale=0 baked=0 video_fps=6.0 pts=333000 presented=333000` |
| 单指针（截图差分） | 箭头中心 (801,1304) → (355,1007)；两张图逐像素差只剩这两个 blob，其余为缩放差异 |

`rows/s=12` 是 App 侧**按帧合并后落地的条数**（3~6 fps 视频下一帧只留最新一条）；宿主侧
`unchanged` 以 60 Hz 累加（`unchanged=1532` 对 `rows=86`）证明采样节流独立于视频帧率。
截图与日志在 `reports/evidence/NYCD-201/`（`shot-a4.png` / `shot-c4.png` /
`shot-*-pointer.png` / `host-cursor-tx.log` / `app-cursor-rx.txt`）。

**没做到**：只在模拟机上验过，用户真机（`192.168.110.7`）一条命令都没发；桌面壳的本地合成
仍只有 Dart 单测证据，没有目视走过。

### 3.4 本轮修掉的 5 个缺陷（都在新代码里，都先跑红）

| # | 症状 | 根因 | 修法 |
|---|---|---|---|
| ① | 会话「已连接」但一条光标都不画 | 客户端只认 `session.start.cursor_baked`，而那条 START 一旦没到就永远 `baked=true`；通道只在对端 `SetCursorBaking(false)` 成功后才激活，**收到 cursor 本身就证明画面里没有指针** | `CursorClient::OnCursor` 与 `CursorChannel.onCursor` 各一行解除烘焙；用例先红（C++ 7 处断言 / Kotlin 2 条用例） |
| ② | 指针钉在第一次落地的位置 | 打戳用「最新采集帧」的 pts，而静画时限流/静态跳过让那帧根本没发出去，客户端 `cursor.pts <= 已上屏帧 pts` 永不成立 | 改在 `drain_encoded` 里「真的发出去之后」打戳 |
| ③ | 同上，且方向更隐蔽 | 帧头 pts 是毫秒，客户端上屏回 `333000` 而光标带 `333333`，差 333 µs 让比较永远失败（现场：宿主 36 条 cursor、App 只落地 1 条，`pts=0 presented=333000`） | 发送侧按毫秒截断 `pts_us` |
| ④ | 一有 cursor 就整条会话读循环死亡 | `"a" + "b".format(...)`：`.format` 只作用于第二个字面量，实参却从第一个开始对位，某个 `%d` 吃到 Double → `IllegalFormatConversionException: d != java.lang.Double` | 改成**一个**字面量、占位符与实参逐一对着数；读循环的 catch 补上异常本体（原先只留类名+message，栈全丢，白查两轮） |
| ⑤ | `--stimulus-bmp --echo-only` 下宿主 `0xc0000005` | `activate_cursor_channel` 里 `capture->cursor_baked()` 解引用空指针（无采集后端） | `capture != nullptr && capture->cursor_baked()`（上一版已修） |

### 3.5 SRP `AUTH_FAILED` 查清（推翻上一版结论）

上一版把模拟机的连接失败判成「口令不匹配」。实测三条独立成因，**没有一条是"码敲错"**：

1. **客户端校验**：直连不填码，App 连发都不发，只提示「请输入配对码：配对码应为 6–64 位」。
2. **首次连接 TOFU 弹窗**（`信任并连接`）：不点掉，TCP 被 App 主动关掉，宿主侧表现为
   `srp_failed code=SRP_CHANNEL_CLOSED reason=ChannelClosed`，App 侧显示
   `连接 reset` / `SSLHandshakeException: connection closed`。
3. **口令未规范化**：App 把用户输入原样送进 SRP，宿主却先 `NormalizePairCode`，
   `abcd-2345` 与 `ABCD2345` 永远对不上 —— 症状只有 `AUTH_FAILED`。

正向证据（两段独立进程，App 输入 `abcd-2345`，宿主 `--require-code ABCD2345`）：

```
App : srp_code canonical_len=8 sha8=a00d7664        -> srp_ok role=client
Host: srp_require_code canonical_len=8 sha8=a00d7664 -> srp_ok method=srp6a group=rfc5054-2048
                                                        role=host peer=nycdesk-android
```

两档各自的原文（同一次会话连打）：

```
真口令错   : srp_failed code=AUTH_FAILED        reason=AuthFailed     （App：「配对码不对：被控端 … 拒绝了这个码」）
对端关链   : srp_failed code=SRP_CHANNEL_CLOSED reason=ChannelClosed
```

以前合并成一档，是因为 `FailHandshake` 把「非超时的任何失败」都印成 `AUTH_FAILED`，
重连循环又把这个错误当成可重试的瞬间故障 —— 于是「对端关链」在日志里长得和「码错」一模一样。

### 3.6 新发现（本轮不修，建议单开）

**连过一次的地址再连几乎必失败**：新端口（首次连接 → `信任并连接`）一次就成，已信任过的
`127.0.0.1:47799` 连试 4 次全部 `建立会话通道：SSLHandshakeException: connection closed` /
`Connection reset`。这就是用户反复报的「失败于：建立会话通道（直连）」的方向，属于 App 的连接
状态机（TOFU 之后的复用路径），与光标通道无关，本批没有动它。

## 4. 为什么以前没发现

指针一直是**烘焙在视频像素里**的：它看起来「能用」，因为视频正常时指针跟着画面走。NYCD-200 的
归因才是这条通道存在的理由 —— 输入链四跳全通，但在 3 fps 的弱网会话里指针**跟着视频一起冻住**，
而日志里 `applied=N rejected=0` 一切正常。这是「同一个症状第二次出现」的典型：上一轮修的是输入
链路，没人问「指针为什么只能以视频像素存在」。

本批的根因结论：光标是纯合成元素（32×32 位图 + 位置），烘进视频等于让它的刷新率等于视频帧率，
并且每次移动鼠标都让整帧"变化"、静止检测失效（用户实测 90–195 kbps）。所以修法是拆成独立通道，
而不是去调视频参数。

## 5. 分支、提交、产物

- 分支 `nycd201`，基线 `eeda1d1f`。本轮新增三个提交（可分别回退）：
  - `bb8e4896` fix(srp)：失败原因分档 + Android 口令规范化
  - `f413a7cd` fix(cursor)：四处断点（烘焙/打戳/毫秒截断/格式串）+ `CursorChannel` 迁到 `net/` + 平台层压缩
  - `bae5985b` chore(ci)：重刷 dup 基线并重签 rules_guard
- APK（release，本分支构建，已 `adb install -r` 到 AVD，未卸载任何东西）：
  `~/.capy/work/NYCD-201/app-release.apk`，sha256 `f485f55f9f6ee990091232dec6c9f1eb30853903d7c79fe9ca1c913ea033902a`。
- 二进制：`~/.capy/work/NYCD-201/{nycdesk_host.exe,nycdesk_client.exe,nycdesk_ffi.dll}`。
- 未 push、未 `pr_create`、未合并。

## 6. 三问

三问：必须=**是**（指针是弱网下唯一还能操作的东西，冻住就直接不可用）；客户需要=**是**；
缺了达不到要求=**是**（视频 3 fps 下指针不动，等于不能操作）。

## 7. 没做到的部分

1. **运行期回退**（§3.7 第 2 条）：需要第四条消息 `session.cursor_fallback`，本批硬约束只加三条。
   今天断流的表现是「本地光标消失、画面里也没有指针」。已如实写进文档，要拍板。
2. **多显示器跨屏**（§3.6）：代码按 `display_id` 归一，双屏 1.5 倍缩放未实测。
3. **真机与真实桌面**：用户手机一次都没碰；桌面壳只有 Dart 单测与 `flutter analyze`，
   没有在真实桌面上目视走过。
4. **§3.6 已信任地址重连**：查到现象与方向（§3.6 上一条），本批没修。
