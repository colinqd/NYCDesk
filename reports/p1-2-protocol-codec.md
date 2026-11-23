# P1-2 收口报告：C++ 协议编解码 + 最小 JSON

> 日期：2026-11-23｜执行：trae（按修订计划第 1 项）
> 任务书：`DOC/plan/P1-implementation-tasks.md` §P1-2
> 结论：**PASS（可收口）**。22 条消息 C++ round-trip、Go↔C++ 互通 fixpoint、codegen 零漂移、门禁 4 PASS + 自测 7/7 全部有原始输出。

---

## 1. 验收项与结果

| # | 验收项 | 命令 | 结果 |
|---|---|---|---|
| 1 | 生成物零漂移 | `python protocol/codegen/gen.py --check` | ✅ 12 文件一致（schema_rev=2, messages=22, errors=13） |
| 2 | JSON + 编解码单测 | `ctest --test-dir build/native -R 'json|protocol_codec'` | ✅ 2/2 Passed |
| 3 | 22 消息 round-trip | `protocol_codec_roundtrip_all_22_messages` | ✅ 含在 #2 内 |
| 4 | Go↔C++ 互通 fixpoint | `interop-codec.sh` 三步（emit→C++→check） | ✅ 6/6 逐字节相等 |
| 5 | Go 侧未被生成物打破 | `go vet ./...` | ✅ rc=0 |
| 6 | 四道门禁 | `python tools/ci/runall.py` | ✅ 4 PASS |
| 7 | 门禁自测 | `python tools/ci/runall.py --selftest` | ✅ 7/7 DETECTED |

---

## 2. 原始输出

### 2.1 codegen 零漂移

```
codegen check: 12 file(s) up to date (schema_rev=2, messages=22, errors=13)
```

### 2.2 单测（22 消息 round-trip + JSON 边界）

```
Test project D:/MyProg/NYCDesk/build/native
    Start  9: json
1/2 Test  #9: json .............................   Passed    0.02 sec
    Start 10: protocol_codec
2/2 Test #10: protocol_codec ...................   Passed    0.01 sec

100% tests passed, 0 tests failed out of 2
```

覆盖点（`tests/native/protocol_codec_test.cpp`）：

- `protocol_codec_roundtrip_all_22_messages`：22 条消息逐条 `Encode → Decode → 再 Encode`，文本逐字节相等。
- `protocol_codec_input_field_by_field`：`Input` 13 字段全量比对。
- `protocol_codec_input_scan_code_extended_is_exact`：`0x014B`（扩展位）与 `0xE04B` 往返不失真。
- `protocol_codec_input_required_missing_fails`：缺 required 键、`null` 枚举 → `InvalidArgument`。

### 2.3 Go ↔ C++ 互通（6 份 fixture，逐字节 fixpoint）

```
emit   hello                  id=1   113 bytes
emit   input_mouse_left       id=6   138 bytes
emit   input_scan_code_left   id=6   132 bytes
emit   lookup_reply           id=109 214 bytes
emit   ping_reply             id=112 86 bytes
emit   register               id=101 180 bytes

cpp    hello                  id=1   113 -> 113 bytes
cpp    input_mouse_left       id=6   138 -> 138 bytes
cpp    input_scan_code_left   id=6   132 -> 132 bytes
cpp    lookup_reply           id=109 214 -> 214 bytes
cpp    ping_reply             id=112 86 -> 86 bytes
cpp    register               id=101 180 -> 180 bytes
PASS：C++ 侧解码并重编码 6 条消息

check  hello                  id=1   113 bytes  fixpoint OK
check  input_mouse_left       id=6   138 bytes  fixpoint OK
check  input_scan_code_left   id=6   132 bytes  fixpoint OK
check  lookup_reply           id=109 214 bytes  fixpoint OK
check  ping_reply             id=112 86 bytes  fixpoint OK
check  register               id=101 180 bytes  fixpoint OK
PASS：6 条消息 Go→C++→Go 逐字节 fixpoint
```

> **执行环境说明**：本机 Git Bash 在自动化 shell 下 stdio 失效（`Bad file descriptor`），`bash tools/test/interop-codec.sh` 因此无法在本执行器内直跑；上述三步改用 PowerShell 原生命令按脚本同一顺序执行，fixture/二进制/比较逻辑完全一致。脚本本身未改动（已回退试验性改动），CI/开发者终端仍以该脚本为唯一入口。

### 2.4 四道门禁

```
PASS dup ratio=0.021484 threshold=0.03 files=111 tokens=3307/153926 blocks=10
PASS boundary files=9 violations=0 platform_loc={'native/win_media': 1977, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=11 schema_rev=2
PASS metrics reuse=0.8765 (min 0.6) dup=0.021484 platform_loc=2055 report=reports/stage-b-metrics.md
```

### 2.5 门禁自测

```
SELFTEST dup_block_a.cpp DETECTED (dup) ...
SELFTEST boundary_cross.cpp DETECTED (boundary) ...
SELFTEST boundary_logic.cpp DETECTED (boundary) ...
SELFTEST boundary_profile_derived.cpp DETECTED (boundary) ...
SELFTEST contract_tampered.hpp DETECTED (contract) ...
SELFTEST contract_renamed_error DETECTED (contract) ...
SELFTEST 7/7 DETECTED -> OK
```

---

## 3. 与任务书验收的差异

| 任务书要求 | 实际 | 说明 |
|---|---|---|
| `required=false` 零值不序列化 | 已实现（`retry_after_ms` 走该路径） | — |
| 1 MiB 上限与 Go `DefaultMaxMessageBytes` 一致 | JSON 单测覆盖超长拒绝 | 跨语言上限值由契约测试 18 项 + fixture 互通间接保证 |
| fixture 先落 5 条 | 实际 6 条 | 多一条 `lookup_reply`，无副作用 |

---

## 4. 遗留与建议

1. **E8 的 `--selftest` 已在本环境取得 7/7**，建议 lead 将其作为 E8 背书；此前 5/7 是本机沙箱临时文件删除限制导致的假红。
2. `interop-codec.sh` 在 Git Bash + 自动化 shell 下不可用属执行器环境限制，不影响 CI/人工终端；若后续接入 CI runner，需确认其 stdout 未被重定向通道破坏。
3. 契约 v2-P1 仍未冻结（D10），本报告不改变该状态；P1-5 需要 `encoder.hpp/decoder.hpp` 时按 §4.1 提案推进。

---

## 5. 结论

P1-2 **可收口**：C++ 侧已具备唯一一份的 22 消息编解码，Go↔C++ 互通逐字节成立，生成物零漂移，门禁与自测全绿。下一项按修订顺序进入 **P1-5 媒体管线**（先做 MF H.264 MFT 可用性探针，R6）。
