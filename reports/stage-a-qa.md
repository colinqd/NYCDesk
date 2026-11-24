# Stage A 独立 QA 验证报告（A1–A5）

> 验证者：QA（严过关）。立场：**证伪**——不采信工程师自验报告中的任何数字，全部自行重算/重跑。
> 环境：Windows 10/11 + Git Bash；Python 3.13.14、Go 1.26.3、g++ 16.1.0 (MinGW-w64 UCRT)、CMake/Ninja 可用；
> **无 Dart/Flutter SDK、无 MSVC/Windows SDK、无 git 仓库**（`git rev-parse` → `fatal: not a git repository`）。
> 约束遵守：未修改任何产品代码 / 生成物 / 门禁脚本；临时夹具建在 `tests/qa/` 与 `native/win_media/_qa_*.cpp`，
> 验证后**全部删除**，删除后复跑门禁并比对哈希回到基线（见 §6）。

## 0. 结论

```
QA VERDICT: PASS-WITH-ISSUES
```

- 任务书 §1 A1–A5 的 **9 项指定验证全部按预期通过**（含 5 条门禁对抗测试），未发现阻断性缺陷。
- 发现 **2 类共 5 条问题，全部为 P2/P3（门禁硬化项）**，不影响 Stage A 验收结论，但其中 3 条会在
  Stage B/C 真实代码落地后**降低门禁的防护力**，建议在 Stage B 开工前或并行修掉。
- `reports/stage-a-metrics.md` 的 "reuse 100%" 与 "dup 扫描 0 文件" 两个数字经审查确认**当前无判别力**，
  属"指标未生效"而非缺陷，Stage B 必须重跑。

| 严重度 | 数量 | 摘要 |
|---|---|---|
| P0 | 0 | — |
| P1 | 0 | — |
| P2 | 3 | ①复用率/重复率指标当前无判别力；②boundary 规则③只认字面 `cad/office`，等价 profile 分支漏检；③contract 的"独立断言"只覆盖计数与消息 ID，C++ 错误码仅比条目数（改名漏检）、字段名/json tag 变更漏检 |
| P3 | 2 | ④contract `--selftest` 近乎恒真，未验证 `manifest_hashes` 逻辑；⑤`manifest_hashes` 失败信息把两侧哈希都截断到 12 字符，改末位时打印 `x != x` 误导 |

## 1. 九项验证结果总表

| # | 验证项 | 我用的命令（可复现） | 实际结果 | 判定 |
|---|---|---|---|---|
| 1 | Schema 完整性 | 自写 `tests/qa/verify_schema.py`（只用 tomllib，不 import model.py） | **43/43 断言通过**：session 10 + signaling 7 = 17；ID 1..10 / 101..107 连续无空洞无重复；包头 offset 集合 = **[0,1,2,4,8,10,12]**、16 字节全覆盖、无重叠、累计宽度 16；errors 13 条 id 1..13、新增恰 4 条 `added=true`；office/cad 各 **11** 字段名与任务书逐一相等 | PASS |
| 2 | 三语言生成物一致性 | 自写 `tests/qa/verify_generated.py`（三语言类型映射在脚本内**独立重写**，不复用 model.py） | **527/527 断言通过**：当时 17 条 × 3 语言的 字段名集合/数量/逐字段类型映射 全等；枚举 11 个 × 3 语言的 wire 值**及顺序**全等；常量 8 个 × 3 语言全等；`Candidate` 在 Go/C++/Dart 均存在且 5 字段一致；`ProfileNames` = `[...]string{"office","cad"}`（不是结构体变量）；Go `MessageID()` 与 C++ `kMessageId` 均指回自身（防串号）；Dart 顶层类型名与 dart:core 黑名单**零冲突**，`Error`→`ProtocolError`、`ProtocolErrorCode` | PASS |
| 3 | codegen 幂等 + 防篡改（换目标） | ①`printf '\n// QA TAMPER\n' >> apps/desktop_ui/lib/protocol/gen/errors_gen.dart && python protocol/codegen/gen.py --check`；②改 `protocol/gen/manifest.json` 里一个 sha256 的**最后一个**十六进制位 → `--check` | ①exit **1**，`changed  apps/desktop_ui/lib/protocol/gen/errors_gen.dart`；②exit **1**，`changed  protocol/gen/manifest.json`；还原后 `--check` exit **0**。另加做 `gen.py --out tests/qa/_out` → **11 个文件与仓库逐字节相同**（幂等的强证明） | PASS |
| 4 | `--check` 假阴性 | ①`rm native/common/include/nycdesk/errors_gen.hpp && gen.py --check`；②把 schema 里 `device_name` 改名 `device_title` → `--check`；③把 `enums_gen.go` 整体改 CRLF → `--check` | ①exit **1** `missing  .../errors_gen.hpp`；②exit **1** 且**同时报 4 个文件**（Go/C++/Dart 三语言 + manifest）⇒ 说明它检的是"与 schema 的同步性"，不是只看文件存在；③exit **1** `changed .../enums_gen.go`（Windows 换行变质也能抓）；三次还原后 `--check` 均 exit **0** | PASS |
| 5 | 门禁对抗（自造夹具，不复用仓库 fixture） | 见 §5 明细；每条都用 `python tools/ci/runall.py --only <gate>` | **5/5 全部符合预期**：a) dup 命中且比例 0.00%→**49.68%**（exit 1）；b) 平台互引命中 rule1（exit 1）；c) 业务下沉命中 rule2（exit 1）；d) profile 分支命中 rule3（exit 1）；e) 合法平台代码**零误报**（exit 0，files=1/LOC=38 证明确实被扫描） | PASS |
| 6 | contract 真实有效性 | ①只改 manifest 一个 sha256（不动生成物）→ `contract_check.py`；②改 schema 不重新生成 → `contract_check.py` | ①exit **1**，`[FAIL] manifest_hashes: ... sha256 e4dde1622670 != e4dde1622670`（**确实比对实际字节，不是只看存在性**）；②exit **1** 且 `[FAIL] gen_check: exit=1 ... changed 4 file(s)`，而 `manifest_hashes` 仍 `[ok]` ⇒ **"生成物与 schema 不同步"是靠 `gen.py --check` 这一支发现的，manifest 哈希只负责"文件被手改"**。两条能力都在，但分工要说清楚 | PASS（附 P2 ③、P3 ④⑤） |
| 7 | Go/C++ 编译面 | `cd server/signaling && go vet ./... ; go build ./...`；`gofmt -l server/signaling/`；三个生成头 `g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -fsyntax-only`；自写 `tests/qa/media_header_qa.cpp` 编译运行 | vet exit **0** 无输出；build exit **0**；`gofmt -l` 列出 **0** 个文件（并用故意坏格式的临时文件反证 gofmt 有判别力）；三头 + 联合编译链接 **零警告**（`-Werror`）；自写包头测试 **5 组全过**：逐字节偏移/显式小端、0xFF 极端值往返、越界 15/0/空指针/out=nullptr 全部返回 `false` 且**不写 out**、非对齐缓冲区可解析、`sizeof(MediaHeader)==16` | PASS |
| 8 | 指标口径审查 | `python tools/ci/metrics.py --no-write --json` | reuse = **1.0**（shared 2720 / platform **0**）；dup = **0.0**（**0 个文件** / 0 token）。两者都是**分母为 0 的退化值**，当前不可能判红 ⇒ **无判别力**，Stage B 必须重跑（定量结论见 §8） | PASS（结论：指标未生效） |
| 9 | 文件清单核对 | 脚本枚举任务书 §4 + §1 A1/A5 涉及文件共 52 项，并对 4 个分组计数 | **52/52 全部存在，0 缺失**；生成物 **11**（10 代码 + manifest）、codegen **7**、CI **9**（6 py + rules.toml + .gitkeep + ci_selftest.sh）、夹具 **5**，与任务书数字**逐一相等**；清单外文件仅 `reports/.gitkeep`（属 A5 明列），**无多余产物** | PASS |

补充独立复跑（非工程师命令的直接照抄，但为交叉确认）：`runall.py --selftest` → `5/5 DETECTED -> OK`；`bash tools/test/ci_selftest.sh` → `结果：PASS`；`runall.py` 连续 3 次输出**逐字相同**（无 flaky）。

## 2. 我用什么方式独立（而不是复跑他的命令）

| 做法 | 目的 |
|---|---|
| 两个验证脚本**不 import** `protocol/codegen/*`，期望值全部用 `tomllib` 从 TOML 重算，三语言类型映射在脚本里**重写一遍** | 防「生成器写错 → 契约测试跟着错」的自证循环 |
| Dart 的消息归属**从类文档注释 `对应 session.hello（both）` 反推**，不依赖命名规则 | 独立于 `model.camel/type_name` 的实现选择 |
| 消息 ID 的「自指」检查：Go `MessageID()`、C++ `kMessageId`、Dart `messageId` 必须各自指回本类 | 抓复制粘贴串号（工程师返工记录里就是这类问题） |
| 门禁对抗**自造夹具**（4 个 `_qa_*.cpp` + 2 个 dup 探针），不复用 `tests/fixtures/**` | 排除「夹具是为门禁量身定做」的可能 |
| 每条 PASS 都配一个**反证**（如 `gofmt` 用坏格式文件反证、`--check` 用 CRLF 反证、dup 用我的夹具把比例从 0 抬到 49.68%） | 防「检查本身是空转」的假绿 |
| 每次临时改动后比对 sha256 与 `manifest.source_hashes` | 证明我没有污染仓库 |

## 3. 门禁对抗测试明细（P0 关键项）

夹具全部自造，位置：`tests/qa/dup_probe_{a,b}.cpp`、`native/win_media/_qa_*.cpp`（验证后删除）。

| # | 夹具内容 | 命令 | 实际输出（节选） | 退出码 | 判定 |
|---|---|---|---|---|---|
| a | 两个文件各含**同一个 >60 token 的完全一致函数**，各自另有独有代码（各自 >120 token，绕开 `min_tokens_per_file`） | `python tools/ci/runall.py --only dup` | 基线 `ratio=0.0 files=0 tokens=0/0` → 加夹具后 **`FAIL dup ratio=0.49676 files=2 tokens=230/463 blocks=1`** | 1 | 命中，比例**上升** |
| b | `native/win_media/_qa_cross_platform.cpp` 内 `#include "../../linux_media/x11_capture.hpp"` | `runall.py --only boundary` + `boundary_check.py` | `FAIL boundary files=1 violations=1`<br>`rule1 native/win_media/_qa_cross_platform.cpp:4 平台目录互引：include/import 了 ../../linux_media/x11_capture.hpp（另一平台目录 linux_media）` | 1 | 命中规则① |
| c | 同目录 `_qa_logic_sink.cpp` 内 `#include "nycdesk/common/black_frame.hpp"` | 同上 | `rule2 ...:4 业务逻辑下沉：平台层 include 了 black_frame.hpp（必须在 native/common 复用）` | 1 | 命中规则② |
| d | 同目录 `_qa_profile_branch.cpp` 内 `if (profile == "cad") { return 12000; }` | 同上 | `rule3 ...:8 profile 代码分支：if (profile == "cad") {（profile 必须是配置数据）` | 1 | 命中规则③ |
| e | 同目录 `_qa_legit_backend.cpp`：仅 `<windows.h>/<d3d11.h>` + `GetClientRect`/`ShowCursor`/`ProcessIdToSessionId` 等 OS API 与平台自有类 | 同上 | **`PASS boundary files=1 violations=0 platform_loc={'native/win_media': 38,...}`** | 0 | **无误报**，且 `files=1 / LOC=38` 证明文件真的被扫到了（不是没扫） |

补充探针（不算 5 条之内，但必须披露）：把**等价**的 profile 分支写成
`if (chroma == Chroma::Yuv444) { return 12000; }`（不出现 cad/office 字样）→ **`PASS`，漏检**。
即规则③只拦"字面写了 cad/office"的分支，见缺陷 P2-②。

清理后复跑：`PASS dup ratio=0.0 ... files=0`、`PASS boundary files=0 violations=0`，回到基线。

## 4. 缺陷清单

### P2-① 复用率 / 重复率两个指标当前无判别力（**不是代码缺陷，是口径未生效**）

- **复现**：`python tools/ci/metrics.py --no-write --json` → `{'reuse_ratio': 1.0, 'shared_loc': 2720, 'platform_loc': 0, 'dup_ratio': 0.0, ...}`。
- **期望 vs 实际**：期望指标能区分"是否复用"；实际 `platform_loc == 0` → reuse 数学上恒为 100%；
  dup 门禁口径实际扫描 **0 个文件**（Stage A 的 C++/Go/Dart 全是生成物，按 `rules.toml` 排除；平台目录为空）。
- **定量结论**：按 `reuse_min = 0.60`，平台层代码可以增长到 **≈1813 行**（2720/0.6 − 2720）之前复用率**始终是绿的**；
  再加上"每平台 ≤15000 行"上限，这两个阈值组合**无法发现"平台层抄了一份 800 行逻辑"**——它只能发现"平台层体量远大于共享层"。
- **建议**：Stage B 首次落地 `native/common` 手写代码 + `internal/registry` 后重跑并把基线写进 `reports/stage-b-*.md`；
  真正防复制的判据应依赖 dup 的 3% + boundary 的零容忍规则，不要依赖 reuse 比例。

### P2-② boundary 规则③ 存在等价分支盲区

- **复现**：在 `native/win_media/` 放 `if (chroma == nycdesk::protocol::Chroma::Yuv444) { return 12000; }` → `python tools/ci/boundary_check.py` → **PASS**。
- **期望 vs 实际**：纪律文本是「profile 差异必须是配置数据，不能是代码分支」；实现只匹配字面 `cad|office`
  （`PROFILE_WORD_RE = \b(?:cad|office)[a-z0-9_]*`）。按 profile 派生字段（`chroma` / `input_mode` / 硬编码 12000 这类码率常数）分支的写法全部漏检。
- **建议修复位置**：`tools/ci/boundary_check.py:32,131`。最小改法：在平台层额外禁止出现
  `Yuv444` / `Relative` / `12000`（CAD 特征常数）等 profile 派生字面量，或禁止 `#include "nycdesk/profiles_gen.hpp"` 于平台层。
  归 Stage B 开工前处理（真实平台代码一落地，这条最可能被绕过）。

### P2-③ contract 的"独立断言"覆盖面不足（计数能过，内容错了也能过）

- **复现 A（C++ 错误码改名）**：把 `native/common/include/nycdesk/errors_gen.hpp` 里 `Busy = 3,` 改成 `BusyRenamed = 3,`（条目数仍 13），
  用 `contract_check.check_symbols()` 跑临时根 → 6 项全 `[ok]`，其中 `cpp_error_codes: C++ 13 条 / schema 13 条`。
- **复现 B（Go 字段 json tag 改名）**：把 `messages_gen.go` 里 `json:"frame_gap_p95_ms"` 改成 `json:"frame_gap_p95_ms_RENAMED"` → 符号检查仍全 `[ok]`。
- **期望 vs 实际**：`contract_check` 的 docstring 明确写「故意不 import model.py，契约测试要独立于生成器实现」，
  但实际独立断言的只有「消息 ID 集合」和「错误码**条数**」；字段名/类型/枚举顺序的一致性**只由 `gen.py --check` 保证**，
  即仍是生成器自证。一旦生成器有 bug，两个门禁会一起绿。
  （本次实测中 `gen_check` 会兜住上面两种篡改，所以**当前不构成漏网风险**，是纵深防御的缺口。）
- **建议修复位置**：`tools/ci/contract_check.py:221-228`（`cpp_error_codes` 只比 `len()`）；新增"三语言字段名集合 vs TOML"一项。
  证明可行：我的 `verify_generated.py` 用同样思路做了 **527 条断言**，全部通过，实现成本约 100 行。

### P3-④ contract 的 `--selftest` 近乎恒真

- **复现（读码 + 逻辑推导）**：`tools/ci/contract_check.py:264-282` 的断言是
  `sha256(夹具) != manifest["files"][".../errors_gen.hpp"]`。只要夹具与真实生成物有任何一字节差别就恒成立
  ——它**没有**执行 `check_manifest()` 的任何路径。所以 `SELFTEST contract_tampered.hpp DETECTED` 并不能证明
  「manifest 哈希比对逻辑有效」。（该逻辑本身确实有效，由我 §1 第 6 项①的实测独立证明。）
- **建议**：`_selftest` 改为在临时目录里复制 1 个生成物 + 其 manifest，改一字节后调用 `check_manifest(root,...)`，断言 `manifest_hashes.ok is False`。

### P3-⑤ `manifest_hashes` 失败提示把差异抹平了

- **复现**：只把 manifest 里某个 sha256 的**最后一位**改成 `…5a1` → 输出
  `[FAIL] manifest_hashes: server/signaling/internal/protocol/messages_gen.go sha256 e4dde1622670 != e4dde1622670`
  ——两侧截断到 12 字符后**显示完全相同**，运维会以为门禁报错了。
- **建议修复位置**：`tools/ci/contract_check.py:150`。改为打印完整哈希，或"前 8 + 后 8"。

## 5. 未覆盖 / 无法验证项（如实登记）

| 项 | 原因 | 现有替代证据 | 风险 |
|---|---|---|---|
| **Dart 生成物编译** | 本机 `which dart` / `which flutter` 均 **NOT FOUND** | 我做了 527 条结构级断言（字段/类型/枚举/JSON 键/MtD 命名冲突）+ 花括号配对；`ProtocolError`/`ProtocolErrorCode` 已避开 dart:core | **P1**：首次 `dart analyze` 仍可能报类型错误（如 `List<int>` 与 `Uint8List` 互操作、const 构造里的默认值） |
| C++ 侧 JSON 编解码 | 按 D3 决策延到 P1 | 仅 struct/enum/常量 + 包头 Pack/Unpack 已实测 | P2，设计已声明 |
| 平台层真实代码的边界规则 | `native/win_media`/`linux_media` BLOCKED；`apps/android/android` 未创建 | 只有我的临时夹具在跑 | P2，见 P2-② |
| `go test -race` / 覆盖率 | Stage B 才引入测试 | — | — |
| 两个平台 README 的 BLOCKED 声明 | 我只核对了文件存在与 `grep -c BLOCKED`（2/3 处命中），未逐字评审文档质量 | — | P3，文档类 |
| `--selftest` 对"门禁 Crash 但打印空 JSON"的鲁棒性 | `runall.py:137` `del code` 丢弃了子进程退出码，只依赖 payload | — | P3，未构造用例 |
| git 历史 / `.gitattributes` | 仓库未 `git init`（A1 允许可选） | `.editorconfig` + 生成器强制 LF 已实测有效（CRLF 变质能被 `--check` 抓到） | P3 |

## 6. 环境与仓库状态复原证明

我做过的所有篡改都已还原，用**独立哈希**证明（不是靠门禁自己说 ok）：

```
# schema 三个源 vs manifest.source_hashes
[ok  ] protocol/profiles.toml 一致
[ok  ] protocol/schema/errors.toml 一致
[ok  ] protocol/schema/protocol.toml 一致
# 10 个生成物 vs manifest.files
生成物全部与 manifest 一致
# 关键单文件哈希（与开工前基线逐一相同）
c9249971…b17c  protocol/schema/protocol.toml
9185c508…9a79  protocol/schema/errors.toml
6f35249b…f2bb  protocol/profiles.toml
f8126d37…acd9  protocol/gen/manifest.json
d4e57765…efdb  apps/desktop_ui/lib/protocol/gen/errors_gen.dart
4406ef26…e5dc  native/common/include/nycdesk/errors_gen.hpp
35ec68e9…483f  server/signaling/internal/protocol/enums_gen.go
702711f2…b2db  reports/stage-a-metrics.md   ← 与开工前基线完全相同（证明我引入的临时文件未污染报告）
```

最终全量门禁（清理临时夹具后）：

```
PASS dup ratio=0.0 threshold=0.03 files=0 tokens=0/0 blocks=0
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=11 files=10 schema_rev=1
PASS metrics reuse=1.0 (min 0.6) dup=0.0 platform_loc=0 report=reports/stage-a-metrics.md
EXIT=0
```

`tests/qa/` 临时脚本与夹具已按约定删除（现仅 `tests/.gitkeep` + 5 个原有 fixture）。

## 7. 对 Stage B 的放行意见

```
放行（有条件）
```

Stage A 的交付物可用于 Stage B 的输入：协议事实源、三语言生成物、四条门禁的**机制**都已验证有效
（门禁对抗 5/5 命中、`--check` 无假阴性、编译面零警告、幂等逐字节可复现）。

**进入 Stage B 前/并行必须满足的 3 个条件**（都不阻塞 Stage B 写代码，但阻塞"Stage B 验收"）：

1. **P2-②**：给 boundary 规则③ 补"profile 派生字面量"判据（`Yuv444`/`Relative`/CAD 码率常数，或禁止平台层 include `profiles_gen.hpp`）。
   否则 Stage B 之后平台层真实代码落地，这条零容忍规则形同虚设。
2. **P2-③**：给 `contract_check` 增加"三语言字段名集合 vs TOML"独立断言（我已证明 527 条断言可全绿，成本约 100 行）。
   否则"生成器改错字段名"两个门禁会一起绿。
3. **P2-①**：Stage B 结束时**必须重跑** `metrics.py` 并把真实基线写入 `reports/stage-b-*.md`；**不得**再用 reuse=100% 作为"复用达标"的证据。

另外建议（非阻塞）：
- 修 P3-④/⑤（selftest 恒真 + 哈希提示被截断），属于"门禁可信度"问题，越晚修成本越高。
- Stage B 引入 Dart 侧任何改动时，第一时间在有 SDK 的机器跑 `dart analyze`（本机无法验证，是当前最大的 P1 盲区）。
- 建议对 `internal/registry` 与 `native/common` 落地后**立刻**跑一次 `--only dup,boundary`，用真实代码而非夹具验证门禁（届时 dump 一次 `dupcheck --json` 的 `files` 数，确认 >0）。

## 8. 附：验证方法与断言数

| 脚本（临时，已删除） | 断言数 | 覆盖 |
|---|---|---|
| `tests/qa/verify_schema.py` | 43 | 消息数/ID 连续性/direction/encoding/包头 offset 与字节覆盖/错误码/新增标注/profile 11 字段/三份 schema_rev 一致/Candidate 定义 |
| `tests/qa/verify_generated.py` | 527 | 17 消息 × 3 语言字段集合与逐字段类型、ID 自指、11 枚举 × 3 语言 wire 值与顺序、8 常量 × 3 语言、Candidate × 3 语言、ProfileNames 类型、profile 参数值 × 3 语言、Dart 命名冲突、生成物头 |
| `tests/qa/media_header_qa.cpp` | 5 组 33 个断言 | 逐字节小端偏移、0xFF 极端值往返、越界/空指针返回 false 且不改 out、非对齐缓冲区、sizeof==16 |

合计 **约 600 条独立断言**，与工程师报告的结论一致但数字全部由我重算（例如他报 "C++ ProfileParams" 未提，
我核出 C++ 是 **12 个成员** = 11 逻辑字段 + `codec_pref_count`，属生成物注释已声明的**有意设计**，不算缺陷）。
