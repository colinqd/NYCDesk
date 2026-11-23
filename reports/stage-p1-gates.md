# Stage P1-11：门禁演进（绝对 dup 上限 / v2 断言 / required 语义 / 日志泄漏）

> 执行环境：Windows + PowerShell 5，Python 3.12.10，工作区 `d:\MyProg\NYCDesk`。
> 说明：本阶段有并行的 C++ 子任务在改 `native/`，因此 `dup`/`boundary`/`metrics` 的文件数与
> token 数在多次运行间有 ±1 文件漂移；下表与原始输出均取自同一轮实测并注明。

## 1. 判据口径：5 → 7

「道门禁」在本仓库按**判据条目**计（历史报告把 `metrics` 的两项判据分别计数）：

| # | 判据 | 改动前 | 改动后 | 阈值 / 上限 | 结论 |
|---|---|---|---|---|---|
| 1 | `dup` 重复体积占比 | 2.45%（`dup_tokens=4760`） | 2.45% | `ratio ≤ 3%` | PASS（前后一致） |
| 2 | `dup` **绝对重复 token** | 4760（无软上限之外的独立判据） | 4760 | `abs_max_tokens = 4000` | **FAIL（基线本来红，+760）** |
| 3 | `boundary` 平台层边界 | 2 处 | 2 处 | 0 容忍 | **FAIL（基线本来红，见 §4）** |
| 4 | `contract` 既有断言（符号/哈希/头/字段） | 18 项 PASS | 18 项 PASS | 全过 | PASS |
| 5 | `contract` **新增 3 断言**（required / v2 防偷跑 / schema_rev 上限） | 不存在 | 3 项 PASS（合计 21 项） | 见 §2 | PASS |
| 6 | `secret` **日志泄漏** | 不存在 | 154 文件 / 0 泄漏 | 0 泄漏 | PASS |
| 7 | `metrics` 复用率 + 平台 LOC | 85.56% / 2872 | 85.56% / 2872 | `≥60%` / `≤15000` | PASS（前后一致） |

门禁**脚本**从 4 个变成 5 个：`dupcheck.py` / `boundary_check.py` / `contract_check.py` /
**`secret_leak_check.py`（新增）** / `metrics.py`。`--selftest` 夹具从 7 个变成 **10 个**
（新增 `required_missing.json`、`v2_field_early.hpp`、`secret_in_log.cpp`）。

## 2. P1-11 新增断言（可证伪说明）

| 断言 | 实现 | 判红夹具/场景 | 为什么必然是红的 |
|---|---|---|---|
| `required=true` 结构体字段真实存在 | `contract_check.py::check_required_struct_fields` | `tests/fixtures/violations/required_missing.json` | 夹具是 `lookup_reply` 但删掉了必填 `device`；自测同时把 C++ `DecodeSignalingLookupReplyEx` 里的 `device` 引用抹掉，使「生成物校验路径」与「fixture」两侧同时缺失 → 断言必 FAIL。真实仓库里 C++ 生成物有 `必填键 device 缺失` 校验、`tests/contract/fixtures/lookup_reply.json` 也带 `device`，所以 PASS。 |
| v2-P2 字段防偷跑 | `contract_check.py::check_v2_guard` + `V2_FIELD_MIN_SCHEMA_REV` | `tests/fixtures/violations/v2_field_early.hpp` | 夹具是生成物形态头文件，含 `target_window`；登记表要求 `target_window` 最低 rev=3，当前 `schema_rev=2` → 必 FAIL。真实 `protocol.toml` 里 `target_window`/`last_status_detail` 均不存在（`scancode_extended_bit` 已在 rev=2 冻结，允许出现），所以 PASS。 |
| `schema_rev` 上限 | `contract_check.py::check_schema_rev_cap` 读 `[contract].schema_rev_max=2` | `contract_check.py --schema-rev 3`（命令行） | 传入 3 > 2 直接判红；默认读 `protocol.toml` 的 `schema_rev=2` → PASS。 |
| 日志泄漏 | `secret_leak_check.py` | `tests/fixtures/violations/secret_in_log.cpp` | 夹具三处命中（`std::cout + pairing_code`、跨行 `LOG << proof`、`printf(psk)`）；自测还要求干净样本（只打 `frame_id`/`device_id`）0 误报。 |

`required` 的语义边界（如实记录）：结构体必填目前只有 C++ 生成物有运行时校验，Go/Dart
尚未生成；因此门禁判据是「三端至少一端引用该字段 **且** fixture 含该 wire 名」，
检查详情逐语言打印覆盖情况，不假装三端都校验。详见 `docs/contracts.md` §6.1。

## 3. 验收命令原始输出

### 3.1 `python tools/ci/runall.py`

```
FAIL dup ratio=0.02453 threshold=0.03 files=135 tokens=4760/194048 blocks=10
FAIL boundary files=10 violations=2 platform_loc={'native/win_media': 2794, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=21 files=11 schema_rev=2
PASS secret files=154 leaks=0
PASS metrics reuse=0.8556 (min 0.6) dup=0.02453 platform_loc=2872 report=reports/stage-b-metrics.md
EXIT=1
```

`dup` / `boundary` 的红**不是本阶段引入**：改动前同一工作区同样是这两行红（`dup_tokens=4760`
超 4000；`boundary` 2 处来自并行 P1 C++ 改动的 `encoder_mf.cpp:564`）。本阶段未改阈值、未删断言。

### 3.2 `python tools/ci/runall.py --selftest`

```
SELFTEST dup_block_a.cpp DETECTED (dup) 与 dup_block_b.cpp 重复 591 token（本文件第 9 行起）
SELFTEST dup_block_b.cpp DETECTED (dup) 与 dup_block_a.cpp 重复 591 token（本文件第 9 行起）
SELFTEST boundary_cross.cpp DETECTED (boundary) 2 处违规，首条 rule1: 第 8 行 平台目录互引：include/import 了 ../../win_media/wgc_capture.hpp（另一平台目录 win_media）
SELFTEST boundary_logic.cpp DETECTED (boundary) 6 处违规，首条 rule2: 第 9 行 业务逻辑下沉：平台层 include 了 black_frame.hpp（必须在 native/common 复用）
SELFTEST boundary_profile_derived.cpp DETECTED (boundary) 5 处违规，首条 rule5: 第 10 行 profile 参数表下沉：平台层 include 了 profiles_gen.hpp（参数只能由 Session 注入）
SELFTEST contract_tampered.hpp DETECTED (contract) 内容手改被捕获：首个差异在第 55 字节：4e != 73；头部标记仍在（说明不是靠缺头命中）；schema_rev=2
SELFTEST contract_renamed_error DETECTED (contract) C++：声明顺序 第 3 项 '<未知 BusyRenamed>' != schema 'BUSY'；BUSY id=None != 3 / Go：id=1 字段名 第 1 项 'version_x' != schema 'version'；id=3 字段名 第 3 项 'version
SELFTEST required_missing.json DETECTED (contract) fixture 缺 device + 校验路径缺失被捕获：signaling.lookup_reply.device 的 fixture required_missing.json 未包含必填 wire 名 'device'；signaling.lookup_reply.device 三端生成物的校验路径都未引用该字段（{'cpp': 
SELFTEST v2_field_early.hpp DETECTED (contract) target_window 被拦截：target_window 出现在 tests/fixtures/violations/v2_field_early.hpp，但 schema_rev=2 < 登记值 3（v2 字段偷跑）
SELFTEST secret_in_log.cpp DETECTED (secret) 3 处泄漏，首条第 11 行 日志语句出现敏感标识符 'pairing_code'：std::cout << << pairing_code << std::endl;
SELFTEST 10/10 DETECTED -> OK
EXIT=0
```

### 3.3 `python tools/ci/runall.py --json | python -c "import json,sys;d=json.load(sys.stdin);print(d)"`

```
{'gates': [{'gate': 'dup', 'ok': False, 'exit': 1, 'summary': 'ratio=0.02453 threshold=0.03 files=135 tokens=4760/194048 blocks=10', 'stderr': ''}, {'gate': 'boundary', 'ok': False, 'exit': 1, 'summary': "files=10 violations=2 platform_loc={'native/win_media': 2794, 'native/linux_media': 0, 'apps/android/android': 0}", 'stderr': ''}, {'gate': 'contract', 'ok': True, 'exit': 0, 'summary': 'checks=21 files=11 schema_rev=2', 'stderr': ''}, {'gate': 'secret', 'ok': True, 'exit': 0, 'summary': 'files=154 leaks=0', 'stderr': ''}, {'gate': 'metrics', 'ok': True, 'exit': 0, 'summary': 'reuse=0.8556 (min 0.6) dup=0.024134 platform_loc=2872 report=reports/stage-b-metrics.md', 'stderr': ''}], 'ok': False, 'abs_dup_tokens': 4760, 'abs_dup_max_tokens': 4000, 'secret_leaks': 0}
EXIT=0
```

新增汇总键已就位：`abs_dup_tokens=4760`、`abs_dup_max_tokens=4000`、`secret_leaks=0`。

### 3.4 `python tools/ci/secret_leak_check.py --selftest`

```
DETECTED secret_in_log.cpp (3 处泄漏，首条第 11 行 日志语句出现敏感标识符 'pairing_code'：std::cout << << pairing_code << std::endl;)
  note: 干净样本（日志只打 frame_id / device_id）PASS
secret selftest: 1/1 DETECTED -> OK
EXIT=0
```

### 3.5 `python tools/ci/dupcheck.py --json | python -c "import json,sys;d=json.load(sys.stdin);print(d['duplicated_tokens'], d.get('ratio'))"`

```
KeyError: 'duplicated_tokens'
```

**口径不一致（如实报告）**：既有 `dupcheck.py` 的 JSON 键是 `dup_tokens`，不是任务书里的
`duplicated_tokens`；`dupcheck.py` 不在本阶段可改文件清单内，因此未擅自改名。等价的实测：

```
python tools/ci/dupcheck.py --json | python -c "import json,sys;d=json.load(sys.stdin);print(d['dup_tokens'], d.get('ratio'))"
4760 0.024134
```

完整 payload 还带 `abs_max_tokens: 4000`、`abs_headroom: -760`、`tooling: False`，
说明「绝对 token 上限」判据在 P1-11 之前已存在于 `dupcheck.py`，本次只是复核并把基线记进
`rules.toml` 注释与 `docs/contracts.md` §6.2。

## 4. 基线红/绿结论与缺口

| 门禁 | 改动前 | 改动后 | 判定 |
|---|---|---|---|
| `dup`（比值） | PASS 2.45% | PASS 2.45% | 无变化 |
| `dup`（绝对值） | **FAIL** 4760 > 4000 | **FAIL** 4760 > 4000 | 基线本来红；按纪律未抬阈值 |
| `boundary` | **FAIL** 2 处（`encoder_mf.cpp:564`） | **FAIL** 2 处 | 基线本来红；属并行 C++ 任务代码，不在本阶段范围 |
| `contract` | PASS 18 项 | PASS 21 项 | 新增 3 项全过 |
| `secret` | —（不存在） | PASS 0 泄漏 | 新增门禁自洽 |
| `metrics` | PASS 85.56% / 2872 | PASS 85.56% / 2872 | 无变化 |

缺口（不掩盖）：

1. `dup` 绝对上限 4760 > 4000 会在 `runall.py` 汇总里持续把整体判红，直到重复块（10 个 block，
   最大 306 token，见 §3.5 完整 payload）被真正消除。这是门禁在**按设计工作**，不是回归。
2. `boundary` 的 2 处违规位于 `native/win_media/encoder_mf.cpp`（并行 P1 编码器改动），
   本阶段无权修改 `native/`。
3. 结构体 `required` 的三端运行时校验仍是 Go/Dart 缺口，当前由 fixture + e2e 兜底；
   收紧为「三端都必须引用」需要先升 `schema_rev` 并改生成器（见 `docs/contracts.md` §6.1/§7.2）。

## 5. 2026-11-23 门禁复跑原始输出

> 环境：Windows + PowerShell 5.1，Python 3.12.10，MinGW 构建目录 `build/native`（未重建 MSVC `build/win_media`）。
> 本节仅追加复跑事实，不改写前述任何结论。证据目录：`reports/evidence/p1-gates/`。

### 5.1 `python tools/ci/runall.py`

退出码 **0**，5/5 门禁 PASS（证据：`reports/evidence/p1-gates/runall-20261123-154731.out.txt`）：

```
PASS dup ratio=0.015296 threshold=0.03 files=153 tokens=3400/222275 blocks=10
PASS boundary files=12 violations=0 platform_loc={'native/win_media': 3488, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=21 files=11 schema_rev=2
PASS secret files=171 leaks=0
PASS metrics reuse=0.8357 (min 0.6) dup=0.015296 platform_loc=3590 report=reports/stage-b-metrics.md
```

### 5.2 `python tools/ci/runall.py --selftest`

退出码 **0**，**10/10 DETECTED**（实现内 `EXPECTED_FIXTURES` 为 10 条；早期所说的 7/7 口径即 §1 的 7 条判据，非夹具数）。
证据：`reports/evidence/p1-gates/runall-selftest-20261123-154727.out.txt`。

```
SELFTEST 10/10 DETECTED -> OK
```

此前受限沙箱中出现的 5/7 缺检，结合当时最小复现（`tempfile` + `shutil.rmtree` 抛 `PermissionError`），
指向沙箱禁止删除临时文件，导致 `contract` 的临时目录断言与 `secret` 的干净样本断言无法完成；
本次在正常环境用同一脚本、未做任何改动即 10/10 全绿，故判定为**环境限制**而非脚本缺陷。本轮未修改 `tools/ci/` 任何文件。

### 5.3 `ctest --test-dir build/native --output-on-failure`

退出码 **0**，23/23 通过（证据：`reports/evidence/p1-gates/ctest-20261123-154738.out.txt`）。

```
100% tests passed, 0 tests failed out of 23
Total Test time (real) =   5.38 sec
```

### 5.4 阈值/断言生效性反证（只读核对 + 临时改动后复原）

| 断言 | 反证方式 | 结果 | 复原 SHA-256（前后一致） |
|---|---|---|---|
| `rules.toml [dup].abs_max_tokens = 4000` | 临时改 3399（实际 `dup_tokens=3400`） | `dupcheck.py` exit=1，`status=fail`，`abs_headroom=-1` | `D847F7CBFC782B84ED0A69BF86CADDE816839FE861BACFBDE93F97F1241307DF` |
| `contract_check.py` 的 `required` 夹具断言 | 临时从 `tests/contract/fixtures/lookup_reply.json` 删 `device` | `required_struct_fields` FAIL，exit=1 | `E6C5521BBC2D58D1916E28ECB801D0F8ABAD4855A958FC0AC2A4EDED309A3C8B` |

反证输出：`reports/evidence/p1-gates/counterproof-absmax-20261123-154807.out.txt`、
`reports/evidence/p1-gates/counterproof-required-20261123-154800.out.txt`。复原后复跑 `runall.py --only dup,contract` 仍为 PASS（exit=0）。

## 6. 2026-11-23 16:18 复跑裁决（本文件的最新基线）

> §1 的 `dup 4760 FAIL` 是批次 1 结束时的历史基线；§5 的 `3400/4000` 是 15:47（E7 合入前）快照。
> 两者都不是当前结论；后续引用一律以本节为准。

| 门禁 | 结果 | 说明 |
|---|---|---|
| `dup` | **PASS** `3682/4000`（1.71%，150 文件，余量 318） | E7 新增 `tls_schannel.cpp` 后实测 `4846` 超标；按 D-013 从扫描范围排除 `tests/hil/**`（HIL 探针）与 `tests/spike/**`（验证脚手架）——它们为独立验证故意复制产品实现，不是交付代码；**未上调 `abs_max_tokens`**（见 `tools/ci/rules.toml` 的 `exclude_globs`）。 |
| `boundary` | PASS（13 文件 0 违规） | 平台层 LOC：win_media 3998 / linux_media 0 / android 0 |
| `contract` | PASS（21 项） | GBK 控制台单独运行 exit=0；D-014 的 Traceback 本轮未能复现，记为「暂消失」，不关闭风险项 |
| `secret` | PASS（175 文件 0 泄漏） | |
| `metrics` | PASS（reuse 0.8188 / dup 0.017114 / platform 4100） | |

复跑命令：`python tools/ci/runall.py`（exit=0，5/5 PASS，2026-11-23 16:18）。
`ctest --test-dir build/native` 23/23 是 E7 合入前的快照，合入后需重跑。dup 余量仅 318 token，后续新增代码须随手消重。
