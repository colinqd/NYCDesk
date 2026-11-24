# Stage A 门禁与自验报告（A1–A5）

> 执行环境：Windows 10/11 + Git Bash；Python 3.13.14（仅 stdlib）、Go 1.26.3（仅 stdlib）、Ninja 1.13.2、
> g++ 16.1.0 (MinGW-w64 UCRT)、CMake 4.3.1。**无 Flutter/Dart、无 MSVC/Windows SDK、无 Linux/X11。**
> 所有数字与退出码均为本机**实际执行**结果，命令可在仓库根复现。

## 0. 结论

| 项 | 结果 |
|---|---|
| A1 目录骨架 / 工程元数据 | ✅ 11 个交付目录齐全；两个平台 README 首段即 `BLOCKED` |
| A2 三份 TOML 事实源 | ✅ 消息 17 条（10 会话 + 7 信令，A2 当时口径；现为 22 条，见 `protocol/README.md`）、13 条错误码（9 原有 + 4 新增）、2×11 profile 字段；`validate()` 零问题 |
| A3 codegen（幂等 / --check / --out） | ✅ 二次生成 sha256 完全一致；手改生成物 `--check` exit 1 |
| A4 生成物落位（Go/C++/Dart + manifest） | ✅ 11 个文件（10 生成物 + manifest）；`gofmt` 干净、`go vet`/`go build` 通过、C++ `-Wall -Wextra -Wpedantic` 零警告 |
| A5 四道门禁 + 5 夹具自测 | ✅ `runall.py` 四行 PASS；`--selftest` 5/5 DETECTED；`--json` 可解析 |
| **Stage A 总判定** | **PASS（可进入 Stage B）**，遗留风险见 §7 |

## 1. 自验清单（逐条退出码）

| # | 命令 | 实际退出码 | 关键输出 |
|---|---|---|---|
| 1 | `python protocol/codegen/gen.py` | **0** | `codegen: wrote 0, unchanged 11, total 11 (schema_rev=1)` |
| 1 | `python protocol/codegen/gen.py --check` | **0** | `codegen check: 11 file(s) up to date (schema_rev=1, messages=17, errors=13)` |
| 2 | 连续两次 `gen.py` 后比对 sha256 | **0** | `generated_files=11 identical_after_second_run=True`（11 个哈希见 §2） |
| 3 | 手改生成物（向 `consts_gen.go` 追加一行）→ `--check` | **1**（符合预期） | `codegen drift detected (1 file(s)): changed server/signaling/internal/protocol/consts_gen.go` |
| 3 | 还原（`gen.py`）→ `--check` | **0** | `wrote 1, unchanged 10` → `11 file(s) up to date` |
| 4 | `cd server/signaling && go vet ./...` | **0** | 无输出（零告警） |
| 4 | `cd server/signaling && go build ./...` | **0** | 无输出 |
| 5 | `g++ -std=c++17 -Wall -Wextra -Wpedantic -Inative/common/include -fsyntax-only -x c++ - <<< '#include "nycdesk/protocol_gen.hpp"'` | **0** | 无警告 |
| 5+ | 追加编译执行 pack/unpack 冒烟（媒体包头往返 + 越界） | **0** | `ok=1 small=0 frame=01020304 frag=5/9 ts=123456 size=16`；`profile office fps=30 bitrate=8000 codec0=h264 chroma=Yuv444` |
| 6 | `python tools/ci/runall.py` | **0** | 四行 PASS（见 §3） |
| 6 | `python tools/ci/runall.py --selftest` | **0** | `SELFTEST 5/5 DETECTED -> OK` |
| 7 | `python tools/ci/runall.py --json` | **0** | `json.load` 成功：`keys=['gates','ok'] ok=True`，4 个 gate 全 `true` |
| 7 | `python tools/ci/runall.py --selftest --json` | **0** | `detected=5 expected=5 ok=True rows=5` |

补充验收（任务书 §1 A1/A2）：

| 命令 | 结果 |
|---|---|
| `ls -d protocol native/common native/win_media native/linux_media server/signaling apps/desktop_ui apps/android tools/ci tests reports` | 11 个目录全部存在 |
| `grep -c BLOCKED native/win_media/README.md native/linux_media/README.md` | `2` / `3`（均 ≥1） |
| `python -c "import tomllib; ..."` 三份 TOML | 均可解析；消息总数断言 17 |
| `bash tools/test/ci_selftest.sh` | **0**（自测 + 门禁双绿，末尾打印 `结果：PASS`） |

## 2. 生成物 sha256（第二次生成后，与第一次逐字节一致）

```
d4e57765ab6d11cbb4c7310da7a75fe6b3ed72795453b0e61f9f29318caeefdb  apps/desktop_ui/lib/protocol/gen/errors_gen.dart
b50c465cd48673943e4ffc8afa6d22e3ae750956f6cb965724ecec0c3bd7c1a6  apps/desktop_ui/lib/protocol/gen/messages_gen.dart
96c4044515a637046c4bc581364e89889ac7b57e3bfb2d82346a556bd20fec18  apps/desktop_ui/lib/protocol/gen/profiles_gen.dart
4406ef2626273109e9a190738236702e7415f0ca82c45572e665d486ebbfe5dc  native/common/include/nycdesk/errors_gen.hpp
63a92dbd2bb049eccdd946896082062c069ec56d589c2f10bfc08fb4b0e325b6  native/common/include/nycdesk/profiles_gen.hpp
a91bca2c0a514ad4284390af53e83cf2beb63097c40bbd31ebe60b437f81d933  native/common/include/nycdesk/protocol_gen.hpp
f8126d37d218d9d494371bd9da75b110211494986a619d1cd62f8db0cf79acd9  protocol/gen/manifest.json
fe01541523faa2fa188fb7f9864971e8ad783d7cf0bbaea8c94d6da4fb90b2cc  server/signaling/internal/protocol/consts_gen.go
35ec68e9074746170334cf065b7f807bb7295bf1f86da0a4ed94536de359483f  server/signaling/internal/protocol/enums_gen.go
307908533168af5457f546543074142cfade42cadb461395493463e9df0cf427  server/signaling/internal/protocol/errors_gen.go
e4dde1622670750fbc21ecb0b10e952df00215679b54b7132fa218b5e99775a0  server/signaling/internal/protocol/messages_gen.go
```

## 3. 四道门禁输出（原文）

```
PASS dup ratio=0.0 threshold=0.03 files=0 tokens=0/0 blocks=0
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=11 files=10 schema_rev=1
PASS metrics reuse=1.0 (min 0.6) dup=0.0 platform_loc=0 report=reports/stage-a-metrics.md
```

`contract` 的 11 项子检查全部 `ok`：

```
[ok] gen_check: exit=0 codegen check: 11 file(s) up to date (schema_rev=1, messages=17, errors=13)
[ok] manifest_schema_rev: manifest=1 toml=1
[ok] manifest_hashes: 10 个文件
[ok] manifest_coverage: 集合一致
[ok] generated_header: 全部含 Code generated 头
[ok] go_message_ids: Go 17 条 / schema 17 条
[ok] go_error_codes: Go 13 条 / schema 13 条
[ok] cpp_message_ids: C++ 17 条 / schema 17 条
[ok] cpp_error_codes: C++ 13 条 / schema 13 条
[ok] dart_message_ids: Dart 17 条 / schema 17 条
[ok] dart_error_codes: Dart 13 条 / schema 13 条
```

### 门禁口径必须说清楚的两点（不算通过，但必须披露）

1. **dup 门禁口径下当前扫描 0 个文件**：A5 的 3% 判定对象是 C++/Dart/Go/Kotlin **手写产品源码**，而 Stage A
   的 C++/Go/Dart 代码**全部是生成物**（按 `rules.toml` 排除），平台目录为空（BLOCKED）。门禁本身的有效性由
   `--selftest` 的 5 个夹具证明（见 §4），从 Stage B 落地 `native/common` 与 `internal/registry` 后才有真实样本。
2. **Python 工具链重复率 10.06%（诊断项，不参与判定）**：已从 **15.98% → 10.06%** 降下来（抽出
   `tools/ci/gatelib.py`、`model.py` 三语言类型映射 / `banner_lines` / `required_fields`、媒体包头读写表驱动化）。
   剩余重复集中在 `emit_go/emit_cpp/emit_dart` 三个模块的**同构遍历循环**（同一 schema 走三遍、只是输出格式不同），
   进一步下降需要模板驱动生成器，收益有限且牺牲可读性，P0 不做。详见 `reports/stage-a-metrics.md` §2。

## 4. 门禁自测命中日志（`runall.py --selftest` 原文）

```
SELFTEST dup_block_a.cpp DETECTED (dup) 与 dup_block_b.cpp 重复 591 token（本文件第 9 行起）
SELFTEST dup_block_b.cpp DETECTED (dup) 与 dup_block_a.cpp 重复 591 token（本文件第 9 行起）
SELFTEST boundary_cross.cpp DETECTED (boundary) 2 处违规，首条 rule1: 第 8 行 平台目录互引：include/import 了 ../../win_media/wgc_capture.hpp（另一平台目录 win_media）
SELFTEST boundary_logic.cpp DETECTED (boundary) 5 处违规，首条 rule2: 第 9 行 业务逻辑下沉：平台层 include 了 black_frame.hpp（必须在 native/common 复用）
SELFTEST contract_tampered.hpp DETECTED (contract) manifest(native/common/include/nycdesk/errors_gen.hpp) sha256=4406ef262627… 夹具实际=9416a4aefe7e…；头部标记=有（说明是内容手改而非缺头）
SELFTEST 5/5 DETECTED -> OK
```

`boundary_logic.cpp` 的 5 处命中分布：规则 ②（`black_frame.hpp`、`capture_ladder.hpp`）2 处、
规则 ③（`if (options.cad_mode)` profile 分支 1 处 + `json_payload` 2 处），命中行号 9 / 10 / 21 / 30 / 31。

> ⚠ 本节是 Stage A 首版的自测日志（当时 5 个夹具）。QA 提出 4 个门禁缺陷后夹具增至 7 个，
> 最新日志与三项复现见 **§8**，以 §8 为准。

## 5. 实施过程中的真实返工记录（不隐瞒）

| # | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | `gofmt -l` 列出全部 4 个 Go 生成物 | Python `Path.write_text` 在 Windows 上把 `\n` 转成 CRLF | 改为 `write_bytes(text.encode("utf-8"))`，统一 LF |
| 2 | `go vet` 报 `MediaHeaderSize redeclared` | `consts_gen.go` 与 `messages_gen.go` 各声明一次 | 只在 `consts_gen.go` 声明，`messages_gen.go` 引用 |
| 3 | `go vet` 报 `undefined: Candidate` | `[struct.Candidate]` 未生成 | 在 `messages_gen.go` 输出公共结构体 |
| 4 | `go vet` 报 `cannot use ProfileOffice ... as string` | `ProfileNames` 误填结构体变量 | 改为填字符串名 |
| 5 | `gofmt -l` 仍报 3 个文件 | map/struct 字面量需按 gofmt 规则做列对齐 | 新增 `_aligned_rows` / `_aligned_map_rows`，按「补齐到最宽 + 1 空格」输出 |
| 6 | `ErrorAUTHFAILED` 之类的常量名 | `camel()` 把全大写下划线名拍平 | `camel()` 对全大写片段做 `Auth` 式转换 → `ErrorAuthFailed` |
| 7 | `_go_type` 产出 `[]string[]` | list wrapper 前后缀都写了 | Go 后缀改为空串 |
| 8 | 首跑 dup 门禁 **15.98% FAIL** | CI 四个脚本各抄一份 argparse/rules/输出；三个 emit 模块各写一份类型映射 | 抽 `gatelib.py`、`model.py` 类型映射/banner/required_fields、媒体表驱动；降到 10.06%（工具链诊断口径），门禁口径见 §3 说明 |
| 9 | `_media_line` 缩进靠字符串前缀判断 | 临时实现，可读性差 | 改为显式 `indent` 参数 |

## 6. 交付文件（52 个，不含 `DOC/`）

| 分组 | 数量 | 说明 |
|---|---|---|
| 仓库元数据 | 4 | `README.md`、`.gitignore`、`.editorconfig`、`docs/contracts.md` |
| 协议事实源与说明 | 5 | `protocol/schema/{protocol,errors}.toml`、`protocol/profiles.toml`、`protocol/README.md`、`protocol/.gitkeep` |
| codegen | 7 | `gen/model/emit_go/emit_cpp/emit_dart/emit_profiles.py` + `README.md` |
| 生成物 | 11 | Go 4 + C++ 3 + Dart 3 + `protocol/gen/manifest.json`（sha256 见 §2） |
| Go 工程 | 2 | `server/signaling/go.mod`（`module nycdesk/signaling` / `go 1.22`，`go` 工具链未改写该行）、`server/signaling/.gitkeep` |
| CI 门禁 | 9 | `runall/dupcheck/boundary_check/contract_check/metrics/gatelib.py` + `rules.toml` + `tools/ci/.gitkeep` + `tools/test/ci_selftest.sh` |
| 违规夹具 | 5 | `tests/fixtures/violations/{dup_block_a,dup_block_b,boundary_cross,boundary_logic}.cpp`、`contract_tampered.hpp` |
| 目录说明 / 占位 | 8 | `native/win_media|linux_media/README.md`、`apps/desktop_ui|android/README.md`、`reports/README.md`、`native/common/.gitkeep`、`tests/.gitkeep`、`reports/.gitkeep` |
| 报告 | 2 | `reports/stage-a-gates.md`（本文件）、`reports/stage-a-metrics.md`（脚本生成） |
| **合计** | **53** | 不含 `DOC/` 与 `.workbuddy/` |

## 7. 遗留问题与风险（如实登记）

1. **Dart 生成物无编译校验**（本机无 Dart SDK）：只做了符号级断言（17 个 `messageId`、13 个 `ProtocolErrorCode`）。
   已刻意规避 Dart 3 独占语法与 `dart:core` 名称冲突（`Error`→`ProtocolError`），风险仍在 P1 首次 `dart analyze`。
2. **C++ 侧无 JSON 编解码**（评审 D3）：Go/Dart 有 `fromJson/toJson`，C++ 只有 struct/enum/常量 + 媒体包头
   `Pack/Unpack`（已实测小端与越界行为正确）。C++ 的 JSON 层延到 P1 传输层，届时只能有一份实现。
3. **平台目录仍为空**：`native/win_media`、`native/linux_media` 本机不可编译（BLOCKED），`apps/android/android`
   未创建。boundary 的四条规则当前只有夹具在跑，真实平台代码落地后需重跑并确认零违规。
4. **复用率 100% 是退化值**：分母（平台 LOC）为 0，且共享 LOC 目前全部是生成物。该指标从 Stage B/P1 起才有区分度，
   已在 `stage-a-metrics.md` 中显式标注。
5. **重复率双口径**：门禁口径 0.00%（无手写产品源码可扫），工具链诊断口径 ≈10.1%（当前 10.06%，随工具链改动浮动）。若后续要求工具链也进 3% 门禁，
   需要把三个 emit 模块重写为模板驱动（预估 1–2 人日），当前未做。
6. **`go.mod` 的 `go 1.22` 未被本机 1.26.3 改写**（`go vet`/`go build` 均未触碰该文件），后续若引入依赖需重新确认。
7. **Git 未初始化**：任务书 A1 允许可选，本阶段未 `git init`，因此没有提交历史与 `.gitattributes`（换行统一靠
   `.editorconfig` + 生成器强制 LF）。

## 8. QA 复现回归（P2-② / P2-③ / P3-④ / P3-⑤）

Stage A 验收结论为 **PASS-WITH-ISSUES**，QA 指出 4 个门禁缺陷。本节记录：每条复现命令、
修复前后行为对照、以及复现已固化为永久夹具（`runall.py --selftest` 从 5/5 增至 7/7）。

### 8.1 缺陷与修复一览

| 编号 | 缺陷 | 根因 | 修复 |
|---|---|---|---|
| P2-② | boundary 门禁对「profile 派生值下沉」全盲 | 只拦 `include` 跨平台目录、业务头文件、`cad_mode` 分支与 JSON 串；`Chroma::Yuv444` / `12000` 这类**值**不在判据里 | 新增规则 ⑤，三小条：(a) 平台目录禁止 `include profiles_gen.hpp`；(b) 禁止 `ProfileId::` / `Chroma::` / `InputMode::` / `ProfileParams*` / `kProfile*` 限定名；(c) 禁止 profile 派生字面量（`Yuv444`/`Yuv420`/`Relative`/`1440`/`12000`，清单在 `rules.toml` 可配） |
| P2-③ | contract 只比「消息 ID 个数」「错误码条目数」 | 断言粒度停在计数，改名不改数量即漏检 | 重写为**字段级**断言：17 消息 × 82 字段的「名字/数量/顺序/类型」、11 枚举 × 37 取值的「wire 值/顺序」（C++ 另比数值 == 下标）、8 常量的名字与值、13 错误码的「名字/id/retryable/added」逐项比对，共 18 项检查 |
| P3-④ | contract 自测恒真 | 只断言「夹具哈希 != 生成物哈希」，这个不等式与门禁逻辑无关，等于没测 | 自测改为真正调用 `check_manifest`：临时 manifest + 临时文件 → 干净副本必须全 ok → 翻掉**最后一个字节**必须 `manifest_hashes` FAIL → 去掉头部必须 `generated_header` FAIL → 多出未登记文件必须 `manifest_coverage` FAIL。四段断言全过才算命中 |
| P3-⑤ | 哈希差异被截断到 12 字符，看不出改了哪 | 输出层为省宽度截断 | 完整 64 位十六进制照原样输出，并给出「首个差异在第 N 字节：xx != yy」 |

### 8.2 三条复现命令（现在跑 = 门禁必须判红）

**复现 1（P2-②）：把 QA 的 `Chroma::Yuv444` 片段放进真实平台目录**

```bash
cp tests/fixtures/violations/boundary_profile_derived.cpp native/win_media/probe_profile.cpp
python tools/ci/boundary_check.py            # 修复前：PASS files=1 violations=0（全盲）
rm native/win_media/probe_profile.cpp        # 修复后：FAIL exit=1，5 处 rule5
```

修复后实际输出（原文）：

```
FAIL boundary files=1 violations=5 platform_loc={'native/win_media': 13, ...}
  rule5 native/win_media/probe_profile.cpp:10 profile 参数表下沉：平台层 include 了 profiles_gen.hpp（参数只能由 Session 注入）
  rule5 native/win_media/probe_profile.cpp:16 profile 限定名 Chroma::：if (chroma == Chroma::Yuv444) {（平台层不得感知 profile）
  rule5 native/win_media/probe_profile.cpp:16 profile 派生字面量 'Yuv444'：if (chroma == Chroma::Yuv444) {（魔法值必须来自注入配置）
  rule5 native/win_media/probe_profile.cpp:17 profile 派生字面量 '12000'：return 12000;（魔法值必须来自注入配置）
  rule5 native/win_media/probe_profile.cpp:24 profile 限定名 kProfileCad：return kProfileCad.max_width;（平台层不得感知 profile）
```

**复现 2（P2-③）：改 C++ 错误码名 + 改 Go json 标签，数量都不变**

```bash
tmp=$(mktemp -d) && cp -r tools protocol server native apps "$tmp"/
sed -i 's/  Busy = 3,/  BusyRenamed = 3,/' "$tmp/native/common/include/nycdesk/errors_gen.hpp"
sed -i 's/`json:"version"`/`json:"version_x"`/' "$tmp/server/signaling/internal/protocol/messages_gen.go"
python tools/ci/contract_check.py --root "$tmp"     # 修复前：18 项全 [ok]；修复后：exit=1
```

修复后 `cpp_errors` / `go_messages` 的报错要点（来自 `--selftest`，同一逻辑）：
`声明顺序 第 3 项 '<未知 BusyRenamed>' != schema 'BUSY'`、`BUSY id=None != 3`、
`id=1 字段名 第 1 项 'version_x' != schema 'version'`。

> 注意一个容易自我安慰的点：`gen.py --check` 也会判红，但它只能证明「生成物 == 生成器的输出」，
> 证明不了「生成器的输出 == 协议」。生成器本身写错时 `--check` 是绿的，字段级断言才是第二条独立裁判。
> 也正因如此，断言脚本刻意**不 import** `model.py` / `emit_*.py`，自带一份 TOML→三语言的类型映射。

**复现 3（P3-⑤）：只改生成物的最后一个字节**

```bash
python tools/ci/contract_check.py --selftest   # note 行会打印首个差异字节位置
```

修复后输出（原文节选）：

```
  note: check_manifest 往返断言：OK - 4 段断言全过（尾部字节改动 首个差异在第 6095 字节：0b != 0a）
```

手工改真实生成物时，`manifest_hashes` 打印的是**完整 64 位**哈希，不做任何截断：

```
[FAIL] manifest_hashes: native/common/include/nycdesk/errors_gen.hpp（6103 字节）
       sha256 实际=692d61f055915ab899eaec2c7c112933759db42e496ee713b3f41ac4c31c3355
              声明=4406ef2626273109e9a190738236702e7415f0ca82c45572e665d486ebbfe5dc
```

### 8.3 修复后的门禁输出（原文）

```
PASS dup ratio=0.0 threshold=0.03 files=0 tokens=0/0 blocks=0
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=1.0 (min 0.6) dup=0.0 platform_loc=0 report=reports/stage-a-metrics.md
```

`python tools/ci/runall.py` exit=0；`python tools/ci/runall.py --selftest` exit=0：

```
SELFTEST dup_block_a.cpp DETECTED (dup) 与 dup_block_b.cpp 重复 591 token（本文件第 9 行起）
SELFTEST dup_block_b.cpp DETECTED (dup) 与 dup_block_a.cpp 重复 591 token（本文件第 9 行起）
SELFTEST boundary_cross.cpp DETECTED (boundary) 2 处违规，首条 rule1: 第 8 行 平台目录互引...
SELFTEST boundary_logic.cpp DETECTED (boundary) 6 处违规，首条 rule2: 第 9 行 业务逻辑下沉...
SELFTEST boundary_profile_derived.cpp DETECTED (boundary) 5 处违规，首条 rule5: 第 10 行 profile 参数表下沉...
SELFTEST contract_tampered.hpp DETECTED (contract) 内容手改被捕获：首个差异在第 55 字节：4e != 73；头部标记仍在...
SELFTEST contract_renamed_error DETECTED (contract) C++：声明顺序 第 3 项 '<未知 BusyRenamed>' != schema 'BUSY'...
SELFTEST 7/7 DETECTED -> OK
```

### 8.4 contract 门禁的 18 项检查（当前全 [ok]）

| # | 检查 | 断言内容 |
|---|---|---|
| 1 | `gen_check` | `gen.py --check` exit=0，11 份生成物与 TOML 一致 |
| 2 | `manifest_schema_rev` | manifest 的 schema_rev == TOML |
| 3 | `manifest_hashes` | 每文件 sha256 逐字节匹配（完整 64 位，不截断） |
| 4 | `manifest_coverage` | 磁盘生成物集合 == manifest 声明集合 |
| 5 | `generated_header` | 全部含 `Code generated by protocol/codegen; DO NOT EDIT.` |
| 6-8 | `{go,cpp,dart}_constants` | 8 个常量的名字（归一化后）与值，含 list 型常量 |
| 9-11 | `{go,cpp,dart}_enums` | 11 枚举 × 37 取值的顺序与 wire 值；C++ 另比数值 == 下标 |
| 12 | `go_messages` | 17 消息 × 82 字段：名字/顺序/类型 |
| 13 | `go_message_meta` | 17 条运行时 meta 表（名/命名空间/方向/编码） |
| 14 | `cpp_messages` | 17 消息 × 82 字段：名字/顺序/类型 |
| 15 | `dart_messages` | 17 消息 × 82 字段：wire 名/顺序/类型 |
| 16 | `go_errors` | 13 错误码：wire 名/顺序/retryable/added（`errorAdded` 是稀疏表，缺失按 false 解释） |
| 17 | `cpp_errors` | 13 错误码：wire 名/id/retryable/added |
| 18 | `dart_errors` | 13 错误码：wire 名/顺序/retryable/added |

### 8.5 仍未解决的（不隐瞒）

1. `dup` 门禁当前 `files=0`：Stage A 全部 C++/Dart/Go 都是生成物（被 `exclude_globs` 排除），
   没有任何手写产品源码可扫，所以 0.00% 是「无样本」而非「很干净」。Stage B 落地 `native/common`
   与 `internal/*` 后才会变成真实扫描，届时在 `reports/stage-b-metrics.md` 重算。
2. `metrics` 的复用率 100% 仍是退化值（平台 LOC 分母为 0），同 Stage B 处理。
3. 规则 ⑤(c) 的派生字面量是**清单式**拦截（目前 5 个值）。新增 profile 若引入新魔法数
   （例如 4K 的 `3840`），需要在 `rules.toml` 补一条，否则仍可能漏。这是有意的取舍：
   宁可清单可见、可评审，也不做「猜数字」的模糊匹配——那会误杀正常代码并让门禁失去可信度。

---

## 9. Stage B 落地后的门禁口径修正（承接 §8.5）

Stage B 写出第一批手写产品代码（`native/common`、`server/signaling/internal`）之后，§8.5 里预告的两个
退化指标按计划修正，**没有放宽任何阈值**：

| 问题 | Stage A 实测 | Stage B 修正后 | 处置 |
|---|---|---|---|
| `dup` 门禁无样本 | `files=0`，ratio=0.00%（退化） | `files=45`，ratio=**1.8810%**（PASS） | 首次真实扫描即 5.31% FAIL → 按「消除重复」处理：cmd 薄壳收进 `app.Main`、测试夹具抽到 `test/harness`、wire 关闭/写帧抽 `closer`/`writeFully`、wire 测试样板抽 `writeAll`/`readMsg`。阈值仍是 3%，未改。 |
| `metrics` 复用率 100% | `reuse=1.0`（平台 LOC=0，分母为零） | `reuse=n/a（平台层 LOC=0，不可度量）` | 不再用 100% 冒充达标：`reuse_ratio` 改为可空，报告写 `n/a` + 原因，并移出 PASS/FAIL 判定；`shared_loc` 绝对值（6,635 行）保留作趋势基线。等 P1 平台层落地、`platform_loc > 0` 后恢复判定。 |

当前四道门禁（`python tools/ci/runall.py`，exit 0）：

```
PASS dup ratio=0.01881 threshold=0.03 files=45 tokens=846/44975 blocks=10
PASS boundary files=0 violations=0 platform_loc={'native/win_media': 0, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=n/a(平台层 0 行,不可度量) (min 0.6) dup=0.01881 platform_loc=0 report=reports/stage-b-metrics.md
```

`python tools/ci/runall.py --selftest` 仍是 **7/7 DETECTED -> OK**（`ci_selftest.sh` 汇总 `结果：PASS`），
`contract` 门禁在 Stage B 新增 17 个 Go/C++ 文件后依然 18/18 `[ok]`（生成物未手改，manifest 哈希全部匹配）。

详细数字见 `reports/stage-b-metrics.md`（由脚本生成）、`reports/stage-b-native.md`、`reports/stage-b-signaling.md`。

### 9.1 在「真实生成物」上重跑 QA 的三条复现（本轮最终回归）

夹具和自测能证明门禁会响，但 QA 最初是在**真实文件**上复现的，所以这里再在真实文件上跑一遍，
跑完即恢复，并确认 restore 后门禁回到 PASS。

**(1) P2-② 平台层写 profile 派生分支** —— 把 QA 原样代码（`tests/fixtures/violations/boundary_profile_derived.cpp`）
复制成 `native/win_media/probe_profile.cpp`：

```
$ cp tests/fixtures/violations/boundary_profile_derived.cpp native/win_media/probe_profile.cpp
$ python tools/ci/boundary_check.py
FAIL boundary files=1 violations=5 platform_loc={'native/win_media': 13, ...}
  rule5 native/win_media/probe_profile.cpp:10 profile 参数表下沉：平台层 include 了 profiles_gen.hpp（参数只能由 Session 注入）
  rule5 native/win_media/probe_profile.cpp:16 profile 限定名 Chroma::：if (chroma == Chroma::Yuv444) {（平台层不得感知 profile）
  rule5 native/win_media/probe_profile.cpp:16 profile 派生字面量 'Yuv444'：if (chroma == Chroma::Yuv444) {（魔法值必须来自注入配置）
  rule5 native/win_media/probe_profile.cpp:17 profile 派生字面量 '12000'：return 12000;（魔法值必须来自注入配置）
  rule5 native/win_media/probe_profile.cpp:24 profile 限定名 kProfileCad：return kProfileCad.max_width;（平台层不得感知 profile）
$ rm native/win_media/probe_profile.cpp && python tools/ci/boundary_check.py
PASS boundary files=0 violations=0
```

修复前这条复现是 **PASS**（规则 ②③ 只查头文件与关键词，不认 `Chroma::Yuv444` / `12000` 这类派生值）。

**(2) P2-③ 只改名字/编排不计数** —— 在真实生成物上分别改 C++ 枚举名与 Go json tag：

```
# C++：errors_gen.hpp 里 Busy = 3, → BusyRenamed = 3,
FAIL contract checks=18 ...
  [FAIL] gen_check: exit=1 codegen drift detected (1 file(s)): changed native/common/include/nycdesk/errors_gen.hpp
  [FAIL] manifest_hashes: native/common/include/nycdesk/errors_gen.hpp（6103 字节）
         sha256 实际=692d61f0...c3355 声明=4406ef26...fe5dc
  [FAIL] cpp_errors: 声明顺序 第 3 项 '<未知 BusyRenamed>' != schema 'BUSY'；BUSY id=None != 3

# Go：messages_gen.go 里 Version uint16 `json:"version"` → `json:"version_x"`
FAIL contract checks=18 ...
  [FAIL] go_messages: id=1 字段名 第 1 项 'version_x' != schema 'version'
```

修复前这两种改动都只会让「字段数」变化 0，因此全部打印 `[ok]`——这正是 QA 说的「契约门禁形同虚设」。
恢复文件后 `python tools/ci/contract_check.py` 立即回到 exit 0（18/18 `[ok]`）。

**(3) P3-⑤ 哈希被截断** —— 现在 `manifest_hashes` 打印**完整 64 位** sha256 与字节数，
`contract_tampered.hpp` 的命中信息给出「首个差异在第 55 字节：4e != 73」（见 §8.2）；
把差异换到文件末尾时（selftest 的 manifest 往返断言）给出「首个差异在第 6095 字节：0b != 0a」，
也就是说「只改最后一个字节」同样可见，不再被 12 字符截断藏住。
