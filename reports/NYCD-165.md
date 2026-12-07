# NYCD-165 重复代码去重：余量 19 → 1140

- 分支：`feat/NYCD-165-dedup`，起点 main **`aacd061e`**；**源码 head `f386f4c9`**，其后只有收尾提交（基线/lock/指标/本报告）。
  分支 head 以 `git log -1` 为准（本报告每改一次就会多一个只动文档的提交）。
- 范围：只动重复段所在文件 + 新增 3 个 helper（`common/path_util.hpp`、`win_media/win_text.hpp`、`internal/testkey/`）
- 阈值：**一个数字都没改**（`rules.toml` 未动；`rules.lock.json` 只是随基线重签）
- 断言：**一条都没删**；测试数与基线逐项相同
- 真机：**没碰任何手机**（按 CREW 2026-12-04 口径）

---

## 交付摘要（Outcome / PR / Needs / Cost / Lesson）

- **Outcome**：dup 19944/1330861（cap 19963，headroom 19，YELLOW）→ **18811/1330035**（cap 19951，headroom **1140**，PASS）。
  阈值一个数字没动，总 token 少 826（没有虚增分母）。8 处真去重，10 类「看了但没抽」写明理由。
- **PR**：按 CREW 不 push、不开 PR。分支 `feat/NYCD-165-dedup`（源码 head `f386f4c9`），等 Captain 合进本地 main。
- **Needs**：无（不需要拍板、不需要额外权限）。合并时唯一要注意的是 Linux 侧 `host_instance_linux.cpp`
  未在本机编译过（见 §7）。
- **Cost**：一轮（约 30 分钟机器时间）；MinGW 全量构建 101 s + ctest 126 s、MSVC win_media 57 s + ctest 103 s、
  Android 单测 177 s、门禁每轮 ~70 s。
- **Lesson**：这一轮的 8 处里有 5 处是「同一份判据在生产写一遍、测试再抄一遍」。dup 余量不是被某次大改吃掉的，
  是被「夹具复述实现」按批吃掉的 —— 抽的时候一律让测试调用生产那一份，而不是让两份更像。

---

## 0. 结论（先看这一段）

| | dup / total | ratio | cap | headroom | input_digest |
|---|---|---|---|---|---|
| main `aacd061e` | **19944** / 1330861 | 1.50% | 19963 | **19**（YELLOW） | `d2a00d5f9737` |
| 本分支（源码 head `f386f4c9`） | **18811** / 1330035 | 1.41% | 19951 | **1140** | `30bcd3de8fa3` |

- 重复 token 少 **1133**；总 token 少 **826**（抽公共段没有虚增分母，cap 因此只降了 12）。
- 目标「headroom ≥ 600」达成，余量 1140 ≥ 600，且 ≥ 200 的 YELLOW 线，门禁从 YELLOW 回到 PASS。
- 8 处真去重（下表 1），另 10 类「看了但没抽」并写明理由（下表 2）。

---

## 1. 抽了什么（8 处，全部是「两处以上、语义相同」）

| # | 原两处（或多处）路径 | 新位置 | 重复块（dup token，两侧合计） | 为什么是真去重 |
|---|---|---|---|---|
| 1 | `native/common/src/crypto/bignum_vendor.cpp:194`（`HexDigit`）<br>`native/common/src/session/file_transfer.cpp:44`（`ParseHexDigest` 里的 `nibble` lambda） | `native/common/include/nycdesk/common/hex.hpp`（`HexDigit`，与既有 `HexLower` 同处） | 61 × 2 | 同一个「a-f / A-F 都要认，非法返回 -1」的判定；`file_transfer` 的 `HexDigest` 也一并换成既有的 `HexLower`（同口径的编码侧）。解码口径只有一份后，不会出现「一端认大写、一端不认」 |
| 2 | `native/host/main.cpp:269`（`SteadyNowMs`）<br>`native/win_media/tests/session_test_harness.hpp:37`（`NowMs`） | `native/common/include/nycdesk/common/clock.hpp` + `native/common/src/clock.cpp`（`nycdesk::SteadyNowMs`） | 51 × 2 | 心跳监护/退避的毫秒口径。混用 `system_clock` 与 `steady_clock` 的表现是「刚连上就判超时」（NYCD-95），这份口径本来就不该有两份 |
| 3 | `server/signaling/internal/pinmanifest/manifest_test.go:31`（`newTestSigner`）<br>`server/signaling/internal/manifesttrust/e2e_test.go:163`（`newKey`）<br>`server/signaling/internal/upgradetest/helpers.go:19`（`Key`） | 新叶子包 `server/signaling/internal/testkey/testkey.go`（`Key(t)`） | 54 × 3 | 三处逐行相同的「P-256 + Fatalf」。不能塞进 `upgradetest`：它 import `pinmanifest`，而 `pinmanifest` 自己的测试 import 回去就是 import cycle；新包不依赖任何业务包，三方都能引 |
| 4 | `native/win_media/host_instance_win.cpp:32/49`（`WideFromUtf8`/`Utf8FromWide`）<br>`native/win_media/device_identity.cpp:66/293`（`ToWide`/`Utf8FromWide`）<br>`tests/native/host_parent_gone_test.cpp:61/75`（`Widen`/`Narrow`）<br>`native/win_media/win_internal.hpp:570`（`Utf8FromWide(const wchar_t*)`，改为委托） | 新 `native/win_media/win_text.hpp`（`win::Utf8FromWide` / `win::WideFromUtf8`） | 67 × 2 + 66 × 2（同一区域的上下两段）+ `win_internal` 的第三份 | UTF-8 ↔ UTF-16 的严格口径（坏字节 → 空串，不静默换成 `?`）。`win_internal.hpp` 的注释本来就写着「**只该有一份**」，但它自己又留了一份；测试夹具另抄一份则意味着「转换失败时测试与产品表现不同」，正是 NYCD-18 那类假绿 |
| 5 | `native/common/src/platform/host_instance_meta.cpp:58`（`JoinPath`）<br>`native/linux_media/host_instance_linux.cpp:33/72`（`JoinPath`/`FileNameOf`）<br>`native/win_media/host_instance_win.cpp:62`（`FileNameOf`） | 新 `native/common/include/nycdesk/common/path_util.hpp`（`JoinPath` / `FileNameOf`） | 53 × 2 + 55 × 2 | 纯字符串函数，两平台各写一份且分隔符判断不一致（Linux 侧只认 `/`）。记录文件名的口径不一致不会编译失败，只会让「锁明明在，下一任却捡不到」。**行为差异**：POSIX 上含字面反斜杠的路径现在按反斜杠切分（原实现不切）—— 现有调用点（`/proc/self/exe`、XDG 目录）不可能出现这种路径，见 §5 |
| 6 | `tests/support/delivering_capture_backend.hpp:47`<br>`tests/support/stalling_capture_backend.hpp:53`<br>`tests/support/uniform_capture_backend.hpp:63`（三份 `Acquire` 的前置判据） | `tests/support/frame_buffer_shape.hpp`（基类 `BufferBackedCaptureBackend::RequireFrame`） | 40 × 3 | 三个假后端都从同一个基类派生，判据（`out == nullptr \|\| buffer_.empty()` → `InvalidArgument`）与「哪个后端」无关；各自的后端语义（stall / fail / 棋盘）留在各自的 `Acquire` 里 |
| 7 | `apps/android/app/src/main/java/com/nycdesk/app/net/Framing.kt:31`（`Framing.readLength`）<br>`apps/android/app/src/test/java/com/nycdesk/app/net/SessionSrpNegotiationTest.kt:58`（测试自己重算） | 直接用 `Framing.readLength(header)` | 67 × 2 | 测试把生产端 4 字节小端长度解了一遍。用例的判据是「客户端怎么理解服务端发的帧」，重算一份等于断言自己那份实现（CREW：夹具必须从生产者一侧取值） |
| 8 | `apps/android/app/src/main/java/com/nycdesk/app/net/SessionChannel.kt:294`（`private fun isPinMismatch`）<br>`apps/android/app/src/test/java/com/nycdesk/app/net/SessionPinOptionalTest.kt:26`（`pinMismatchInChain` 副本） | 同文件包级 `internal fun isPinMismatch`（只对同模块可见，不扩对外 API） | 48 × 2 | 「身份不符 vs 网络抖动」是产品判据；测试抄一份的结果是两边漂移后用例照样绿 |

合计（按重复块两侧计数）≈ 1218 token；实测 dup 下降 1133（差额是块边缘的窗口覆盖）。

---

## 2. 看了但没抽（含理由）

| 路径 | 大小 | 为什么不抽 |
|---|---|---|
| `native/linux_media/socket_linux.cpp:88/110` ↔ `native/win_media/socket_win.cpp:76/94`（`ListenTcp` / `ConnectTcp`） | 84 × 2 / 81 × 2 | 两份都是 OS 调用，合并需要「建连后是否回阻塞」「REUSEADDR vs EXCLUSIVEADDRUSE」这类平台开关 —— `net_platform.hpp` 的注释已裁定这是伪抽象的开始；`ConnectTcp` 84 token 另有既有裁决不合并 |
| `native/linux_media/tls_openssl.cpp:767` ↔ `native/win_media/tls_schannel.cpp:442`（`DialTls`） | 69 × 2 | 同上：OpenSSL 与 Schannel 的握手循环只是长得像，抽象出来要传 7 个参数 |
| `native/linux_media/host_instance_linux.cpp:204` ↔ `native/win_media/host_instance_win.cpp:224`（单实例获取） | 67 × 2 | 两侧都已经是「平台取 pid/启动时间 → 交给 common 的 `CompleteHostInstanceAcquisition`」，剩下的重复是平台取值调用本身 |
| `native/client/main.cpp:28-35`、`native/host/main.cpp:22`、`client_runner.cpp:18`、`viewport_ack_truth_test.cpp:10`（`#include` 块） | 40–49 × 4~5 | 每个 TU 必须自己 include；抽成 prelude 头会把依赖藏起来并让所有 TU 互相牵连（本仓库的层归属纪律禁止） |
| Android 测试的 `import org.junit.Assert.*` 块（9 个文件） | 47 × 9 | Kotlin 每个文件必须自己 import，没有共享点 |
| `server/signaling/internal/app/upgradehttp_internal_test.go:158` ↔ `w16_test.go:220`（起 `Run` + 等 ready） | 70 × 2 | 两个测试分属 `package app`（internal）与 `package app_test`（external）。共享 helper 只能放进生产包，或放进 `apptest`（它 import `app` → 与 internal 测试构成 cycle）；剩下的唯一形态是「把 `Run` 当回调参数传进去」，属伪抽象 |
| `tests/native/channel_test.cpp:33`（`Payload`）↔ `file_transfer_test.cpp:71`（`Pattern`） | 63 × 2 | 骨架相同、填充公式不同（后者用 `31*index%251` 造不可压缩序列）。统一公式等于改测试数据（传输测试依赖「数据不重复」），是行为改动 |
| `native/common/src/media/frame_change.cpp:163` ↔ `text_mask.cpp:207`（8 邻域洪水填充） | 62 × 2 | 谓词与状态数组不同（`dirty_mask_ != 1` 对 `text != 0 && visited == 0`），一个还要收集连通域。抽成通用 flood fill 要传两个数组 + 两个回调，属伪抽象 |
| `native/win_media/ecdsa_verify.cpp:157` ↔ `tests/.../ffi_smoke_test.cpp:472`（P-256 SPKI 前缀常量） | 82 × 2 | 测试**刻意**抄一份常量做独立验证（与 HIL 探针同一口径：复用被测实现会让「独立验证」消失） |
| `apps/android/app/.../TlsPin.kt:147` ↔ `apps/android_server/.../AndroidUpdateDeps.kt:84`（匿名 `X509TrustManager`） | 57 × 2 | 跨 Gradle 模块（`:app` 与 `:android_server`），共用要新建共享模块 —— 属架构变更，需拍板，不在本任务边界 |
| `apps/desktop_ui/test/*` 的 `tap(byKey) + pumpAndSettle` 骨架（3 文件） | 42 × 3 | 不是同一语义（不同按钮、不同前置条件），只是 token 骨架相同；只改这 3 处会留下其余几十处同一骨架，等于大面积改测试 |
| `client_runner.cpp:716/956` ↔ `host_runner.cpp:3012/3271`（printf 参数列） | 53 × 2 / 51 × 2 | 分属主控端与被控端两条日志路径；合并会把两端口径绑在一起（改一条日志要动两个进程的表现），收益只是少几个 `static_cast` |
| Kotlin 测试里构造 SRP hello（`HelloCapabilityTest` ↔ `Srp6aTest`） | 54 × 2 | 两处构造参数与断言目的不同，抽 helper 要传 6 个参数 |

---

## 3. 验证（全部在本 worktree `D:/CapyData/work/nycd165` 实测）

| 项 | 命令 | 结果 |
|---|---|---|
| dup（前） | `python tools/ci/dupcheck.py` | `YELLOW dup 19944/1330861 cap=19963 headroom=19` input `d2a00d5f9737` |
| dup（后） | `python tools/ci/dupcheck.py` | `PASS dup 18811/1330035 (1.41%) cap=19951 headroom=1140` input `30bcd3de8fa3`，`ratchet=ok` |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**（dup / boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics / rules_guard） |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| MinGW 构建 | `cmake -S native -B D:/CapyData/build/mingw-165 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON` + `cmake --build . -j 4` | **223/223**，`/Werror` 生效 |
| MinGW 测试 | `ctest -E local_input --output-on-failure` | **85/85 passed**（125.56s，与基线 85/85 相同） |
| MSVC 构建 | `NYCDESK_WIN_MEDIA_BUILD_DIR=D:/CapyData/build/wm165 bash tools/build/build_win_media.sh` | **PASS，零告警**（`/W4 /WX`） |
| MSVC 测试 | `ctest -E local_input` | **31/31 passed**（102.57s；含 `host_parent_gone`、`device_identity` —— 本次改动所在的两条路径） |
| Go | `go vet ./...`；`go test ./... -count=1` | 干净 / 全绿 |
| Android | `./gradlew :app:testDebugUnitTest --rerun-tasks` | **BUILD SUCCESSFUL**；结果 XML 汇总 **988 tests / 0 failures / 0 errors / 3 skipped**（= 基线 988/0/3） |
| Dart | 未跑 | 本次**没有改动任何 Dart 文件**（`git diff --name-only` 里无 `.dart`），故不占一轮 `flutter test -j 1` |
| 收尾 | `dupcheck --update-baseline`；`rules_guard --update-lock --why "…"` | `dup_baseline.json` 写入 18811（input `30bcd3de8fa3`）；`rules.lock.json` 重签（`changed=0 added=0 removed=0`，阈值未动） |

---

## 4. 三个提交

| sha | 内容 |
|---|---|
| `ba6e1904` | 8 处公共段 + 3 个新 helper + 基线/lock 首次刷新 |
| `f386f4c9` | 补回 `DefaultAppDataDirectory` 的「为什么不用 getenv」注释（抽 `Utf8FromWide` 时被连带删掉，它解释的是调用点而不是被抽走的实现） |
| `8c379880` | 收尾：`dupcheck --update-baseline` + `rules_guard --update-lock`（阈值未动），`reports/stage-b-metrics.md` 随 metrics 门禁刷新 |
| `df4aaa57` 及其后 | 只动 `reports/NYCD-165.md`（本文件） |

## 5. 根因（为什么余量会被吃到 19）

dup 门禁是**比例制**（1.50% × 总 token），所以「多写代码」不会自己变安全，只有「少复制」才会。
这一轮找到的 8 处里有 5 处是同一类病：**同一份判据先在生产代码里写一遍，再在测试/夹具里抄一遍**
（`Framing.readLength`、`isPinMismatch`、`Utf8FromWide`、`Payload` 型夹具、`newKey`）。
生产侧每加一条判据，测试侧就多一份逐字副本 —— 余量不是被某一次大改动吃掉的，是被这种
「夹具复述实现」的写法按批吃掉的。

所以这次的抽法一律是「让测试调用生产那一份」，而不是「两边各留一份但长得更像」：
后者只降低 dup 数字，不降低下一次的风险（NYCD-18：夹具与实现错在同一个假设上，单测永远绿）。

---

## 6. 需要知道的两处行为细节（不是行为改动，但要说清）

1. `FileNameOf` / `JoinPath` 现在认 `\` 与 `/` 两种分隔符（取两者并集）。
   POSIX 上如果路径里真的含字面反斜杠，`FileNameOf` 会按它切分（原实现只按 `/`）。
   现有调用点只有 `/proc/<pid>/exe`、XDG 目录与 Windows 侧元数据路径，不可能出现这种输入。
2. `device_identity.cpp` 的 `ToWide` 保留了原来的 `utf8.size() > 4096` 上限与 bool 返回，
   只把转换体换成 `win::WideFromUtf8`；`host_instance_win.cpp` 的 32767 上限随实现一起搬到
   `win_text.hpp`。测试夹具 `Widen`/`Narrow` 因此从「无上限、不校验返回值」变成严格口径
   （坏字节 → 空串），这是**收紧**，且只影响测试自己的临时路径。

## 7. 没做到 / 未验证

- **Linux 原生侧没跑**：`host_instance_linux.cpp` 与 `socket_linux.cpp` 在本机（Windows）编不了，
  本轮只保证 MinGW 与 MSVC 两侧绿。该文件的改动是「删两个本地函数 + 加一行 include + 调同名
  common 函数」，但仍属**未在 Linux 上验证**，合并到 Linux CI 时要看一眼 `common-gcc-debug`。
- **Dart 未跑**：未改动，见上表。
- 报告表 1 里的「重复块大小」来自 dupcheck 的窗口聚簇（两侧合计），与「实测 dup 下降 1133」
  不是同一口径的加总，差额来自块边缘的窗口覆盖 —— 以 dupcheck 的前后实测值为准。

## 8. 收尾状态（给合并的人）

- worktree：`D:/CapyData/work/nycd165`（127 MB，`git status` 干净），分支 `feat/NYCD-165-dedup` @ `8c379880`。
  **没有删 worktree**：验证用的两个构建目录指向它，删掉这两个目录就得重配。合并完成后
  `git worktree remove D:/CapyData/work/nycd165` 即可（分支留着）。
- 构建目录（都在 D:，可随时删，重配约 2 分钟）：
  - `D:/CapyData/build/mingw-165`（423 MB，MinGW `NYCDESK_WERROR=ON`，本报告 85/85 的来源）
  - `D:/CapyData/build/wm165`（169 MB，MSVC `/W4 /WX`，本报告 31/31 的来源）
- 盘：D: 剩 9.6 GB（95% 满）、C: 剩 31 GB（90% 满）—— 合并前建议先清上面的构建目录。
- 临时分析脚本在 `~/.capy/work/nycd165/`（`analyze.py` / `triage.py` / `show.py`），不在仓库里。
