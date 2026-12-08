# NYCD-188 dup 合并后超限：抽公共段回 500 余量

- 分支：`chore/NYCD-188-dup-again`（本地，**未 push、未开 PR**）
- 代码提交：`4755f85a`（rebase 到 `d8485635` 之后的抽段提交）；基线 main `33dfdf02` → rebase 目标 `d8485635`
- 本报告在其后提交，head 以 `git log -1` 为准
- 只改公共段与测试夹具：`native/common/session/peer_session.{hpp,cpp}`、`apps/android/.../net/{ServerBook,DirectTargetBook,StoredBookCodec}.kt`、
  `apps/desktop_ui/test/{support/expect_keys,controlled_page_test,pairing_page_test,quality_preset_test,settings_page_test}.dart`
- 三问：必须=是（dup 21843 > cap 21526，合并后门禁直接红）；客户需要=否（不改变任何用户可见行为）；缺了达不到要求=是（不抽则 10/10 与交付门禁不成立）

---

## Outcome

dup 从 **21843 / cap 21526（headroom −317）** 降到 **20503 / cap 21571（headroom 1068）**，
四端测试与门禁全绿；行为零变化（纯抽段，未改任何判据、阈值、断言）。

**前后对照（原文）**

```
# 前：main 33dfdf02（worktree 刚建、零改动）
FAIL dup 21843/1435056 (1.52%) cap=21526(1.50%) headroom=-317 [cap 21526 = 1.50% × 总 token（高于地板 5700）, ratio_max 3.00%, 994 files, input 0e980d21f5af]

# 后：rebase 到 d8485635 的 4755f85a（含 186 新增的 ServerPinPolicy/FormDefaults）
PASS dup 20503/1438060 (1.43%) cap=21571(1.50%) headroom=1068 [cap 21571 = 1.50% × 总 token（高于地板 5700）, ratio_max 3.00%, 999 files, input 6d13b02bd131]
```

`native/win_media` LOC：**15047 → 15047**（cap 15100，余量仍 53 行；本批一行没动）。

**逐步账**（每步都是当次实测，digest 各不相同、互不可比）

| 步骤 | dup / cap / headroom | digest |
| --- | --- | --- |
| 起点（33dfdf02） | 21843 / 21526 / **−317** | `0e980d21f5af` |
| ① peer_session 发送日志抽一份 | 21271 / 21523 / 252 | `3061e5eb26c7` |
| ② Kotlin 两个簿共用 StoredBookCodec | 21007 / 21528 / 521 | `d84e8edf63aa` |
| ③ 桌面测试 tapVisible | 20503 / 21523 / 1020 | `d55e475a50ad` |
| ④ 落稿前（foldCase/空行） | 20503 / 21524 / 1021 | `6f69a3c6e399` |
| ⑤ rebase 到 d8485635 后（最终） | 20503 / 21571 / **1068** | `6d13b02bd131` |

`ratchet=stale` 是每步都有、也如实保留：工具说"代码变了、与旧基线不可比，本轮不报警"。
**没有跑 `--update-baseline`、没有改 `rules.toml`、没有动 cap/阈值/断言**（基线由 Captain 合并时刷）。

## 根因

合并后超限不是"哪个提交写坏了"，是**同形代码在合并的一刻被并进同一棵树**：

1. **peer_session 的 14 个 Send\* 各自写了一遍「编码 → 发送 → 失败留一行」**。这段 44 token
   的窗口在一个文件里重复 14 次，dup 覆盖率统计按"被任一重复窗口覆盖的 token 位置"计，
   于是这 14 份在同一文件里就吃掉 **616** 个重复 token；它还与 `viewport_ack_truth_test.cpp`
   里那份测试抄件互相印证（+44）。184/187 之前这一块就存在，只是那时的余量还兜得住。
2. **ServerBook 与 DirectTargetBook 是同一套「表 + 选中项」写了两个文件**（decode/encode/
   upsert/select/remove/edit），各自 284 个重复 token，合计 **568**。
3. **桌面测试把「ensureVisible + pumpAndSettle + tap + pumpAndSettle」手抄了十几处**，
   跨文件互相印证成 40 token 以上的重复块（tapVisible 一步清掉 **504**）。

为什么以前的修法没碰到：dup 是**比例制**（1.5% × 总 token），前几批每加测试就顺手贴一段夹具，
"代码变多 → cap 也变大"把问题盖住了；这次两批测试夹具合进同一棵树，比例没涨、绝对量顶破。

## 逐块处理（按 dup 工具的前十块 + 非前十里收益最大的一块）

| # | 块（原文位置） | 处理 |
| --- | --- | --- |
| 0 | `peer_session.cpp` 内 14×44（非前十块，覆盖率 616） | **抽**：`LogSendFailure(const Status&, const char* what)`（`peer_session.cpp:185`，声明 `peer_session.hpp:422`）。日志格式仍是 `"peer_session: %s send failed (%s)"`，字节输出不变；相机/音频仍走 `channel_.SendMessage` 直发（`SendQueued` 队列口径没动），其余仍走 `SendPayload`。−572 |
| 1 | `FileSenderTest.kt:1` ↔ `FileTransferControllerTest.kt:1`（91） | **不抽**：这块是 Kotlin 的 `import` 列表；两个文件的 `FileTransport` 假实现本来就不同（一个要 `refuseBulk/inputQueued/linkRate` 三个可控量，一个只记录），抽成公共夹具后两边仍要 import 协议/Json/Collections 去断言，import 块不会消失。收益假、风险真。 |
| 2/3 | `socket_linux.cpp:88/:110` ↔ `socket_win.cpp:76/:94`（84/81） | **不抽**（维持 NYCD-181 结论）：两端是 `SO_EXCLUSIVEADDRUSE` vs `SO_REUSEADDR` 的**相反**语义，抽进 common 会把平台差异藏进参数，测试就再也盯不住"哪一端用了哪个选项"。 |
| 4/7 | `client/main.cpp:28/:30` ↔ `client_runner.cpp:15` / `viewport_ack_truth_test.cpp:9`（70/67） | **不抽**：核对过两处都是头文件 `#include` 列表（不是"没人用的重复实现"），删 include 会破坏编译；真正的代码重复在 CLI 胶水（dial lambda、tls_error 打印），属于薄壳的合法重复。 |
| 5 | `upgradehttp_internal_test.go:158` ↔ `w16_test.go:220`（70） | **本批不动**：收益约 140，余量已够；下一批若再吃紧，可把 `registerDevice`/`connectSession` 这类同包 setup 抽成 helper（同 `registry_test.go` 里 `mustHeartbeat` 的先例）。 |
| 6 | `tls_openssl.cpp:992` ↔ `tls_schannel.cpp:442`（69） | **不抽**（维持 NYCD-181 结论）：TLS 抽进 common 会丢掉 Windows 侧用户可见诊断（`SEC_E_*` 文案链）；平台层只允许 OS API。 |
| 8 | `capture_dxgi.cpp:92` ↔ `capture_gdi.cpp:39`（66） | **不抽**：`native/win_media` LOC 余量只有 53 行，抽共用头要新增文件+改两个后端，收益与余量不成比例；本批已用别处收益替代（见上表逐步账）。 |
| 9 | `DirectTargetBook.kt:83` ↔ `ServerBook.kt:80`（65，另有 :112/:153/:64 四块） | **抽**：新增 `StoredBookCodec.kt`（`Row:24`、`open:37`、`selectedOf:55`、`encode:61`、`row/rowWithPin:66/70`、`entry/upsert/select/remove/edit`）。两个 `Entry` 实现 `StoredBookCodec.Row`（`addr/key/lastUsed`），decode/encode/upsert/edit/remove/select 共用同一份骨架；选中项的"只认表里存在的地址"与"直连认 IPv6 大小写、服务器按原样比"用 `foldCase` 区分——这是旧实现里的**两套**行为，没有合并成一套。−264 |
| 10 | `controlled_page_test.dart:1074/:1102` ↔ `pairing_page_test.dart:891/:915` 等（65） | **抽**：`support/expect_keys.dart:18` 加 `tapVisible(tester, key)`，替换 8 处四行手抄（controlled 2、pairing 1、quality 4、settings 1）。`ensureVisible → pumpAndSettle → tap → pumpAndSettle` 顺序与等待时长逐字不变。−504 |

## 验证（本轮实测，全部原文）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**（`grep -c '^PASS' = 10`），dup 行见上 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK**（含 `partial_banner DETECTED`——说明它之前的 MISS 确实是 dup 红的连带，修完 dup 自己回绿，本轮没有为它单独改任何东西） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=25, messages=55, errors=34)` |
| Windows Flutter | `flutter analyze`；`flutter test -j 1` | `No issues found!`；**789 通过 / 2 跳过 / 0 失败** |
| Linux（WSL2 Ubuntu） | `~/flutter/bin/flutter --no-version-check test -j 1` | **789 通过 / 2 跳过 / 0 失败**（同一棵树） |
| MinGW | `cmake --build --preset common-mingw-debug`；`ctest --preset common-mingw-debug -E local_input` | 227/227 构建；**87/87 passed, 0 failed**（149.24 s） |
| Android | `./gradlew --init-script <D:/CapyData/build/nycd188> :app:testDebugUnitTest --rerun-tasks` | **1149 / 0 / 3**（Captain 给的新基线 1149/0/3；本批抽段没增删用例） |
| Go | `go vet ./...`；`go test ./... -race -count=1` | vet 无输出；17 个包全 `ok`，无 FAIL |

**数字口径**：Windows/Linux 基线 782/2 是本任务书给的数；本树实测 789/2，差 7 条正好是
NYCD-187 报告里写的"本批新增 7 条平台感知用例"（760→767→782→789 的链）。本批**没有增删测试用例**。

**rebase 之后的测试归属**：`d8485635` 相对 `33dfdf02` 只改了 `apps/android/**.kt` 与
`reports/NYCD-186-fix.md`。所以：

- `git diff --stat 979e85bc HEAD -- native tests apps/desktop_ui server protocol` 全部为空 →
  上面 MinGW / Flutter（Win+Linux）/ Go 的数字对当前 HEAD **逐字节成立**，未重跑；
- Android 与 Kotlin 共享层受 186 影响 → 在 rebase 后的树上**重跑**，1149/0/3；
- 186 新增的 `ServerBook.withConfirmedPin` 通过 `book.entry/upsert/withPin` 调进来，
  这三个签名抽段后原样保留（`ServerBook.kt:66/117/181`），rebase 无冲突。

## 未验证 / 留口

- **没有**在真机/真桌面上验行为——本批不改行为，证据是四端测试全绿 + 逐字比对日志格式；
  `peer_session` 的错误日志只有失败路径才出现，单测没有覆盖到"通道写失败"这条分支
  （旧实现也没有），要证它得造一个写失败的假通道，属于新测试而不是本轮范围。
- 块 1/5/8 与平台胶水（2/3/6）按上表理由没抽；**余量 1068 已远超本批目标 500**，
  按任务书"做到 headroom ≥ 500 就停"收手。
- Captain 的 WSL 克隆 `~/nycdesk-linux` 现在停在 `979e85bc`（detached HEAD，rebase 前的提交）。
  只做了 fetch + checkout，没动它的分支、没有 prune。
- dup 基线仍是旧 digest，按"不许 `--update-baseline`"的要求没刷——合并时由 Captain 刷。

## PR

无。按任务书与 CREW.md（用户 2026-11-26 明示暂不同步 GitHub）只在本地分支提交，不 push、不开 PR。

## Needs

无阻塞。一条要 Captain 知道的账：本批结果是"抽公共段"而非"新功能"，将来合并时如果
186 之后又有 Android 改动落到 `ServerBook`/`DirectTargetBook`，注意新方法应走
`StoredBookCodec`，别再各写一遍（这正是 568 token 的来源）。

## Cost

- 定位与逐块核对：dupcheck 全量块扫描（331 块）+ 逐文件覆盖率映射，约 15 分钟。
- 抽段 3 处 + rebase + 复测：约 55 分钟。
- 测试：Windows Flutter 2×~2 分钟（含一次 rebase 后复核）、Linux WSL2 ~2.3 分钟、
  MinGW 构建+ctest ~7 分钟、Android 3 次各 ~2-3 分钟、Go ~2.6 分钟、门禁 2 轮各 ~1.5 分钟。

## Lesson

- **dup 的高占比往往不在"两个文件抄一遍"，而在"一个文件自己重复 14 次"**：工具按覆盖位置计，
  同一段 44 token 在一个文件里出现 14 次就是 616。以后先看"单文件覆盖率榜"，比看"两文件配对榜"准。
- **平台的相反语义不能抽**（socket 选项、TLS 诊断）：抽了会把差异藏进参数，测试就盯不住哪一端用的是哪个。
- **测试夹具的收益在"跨文件互相印证"这一层**：8 处 `tapVisible` 去掉四行，看起来只省 200 行，
  实际 dup 掉了 504——因为每一处都在和别的文件互相印证成窗口。
- 拿两个不同 digest 的 dup 数字做比较是无效的（本报告逐步账里每个 digest 都写了，就是防止这个）。

## 结尾

分支 `chore/NYCD-188-dup-again`；代码 head `4755f85a`（报告提交后 head 以 `git log -1` 为准）。
dup：**21843 / cap 21526 / headroom −317 → 20503 / cap 21571 / headroom 1068**。
