# NYCD-375 修掉 docs 剩余 3 处漂移 + 顺手扫出的 7 处数字漂移

## Outcome

**已完成（PR #176）。** 修掉 NYCD-374 报告列出但未改的 3 处漂移（FFI v1.25 → v1.27 / `0x00010019` → `0x0001001B`、`docs/ci.md` selftest `49/49` → `71/71`），并顺手修掉 7 处可实查证实的同类数字/步骤漂移。只改文档，未改代码、未改门禁阈值、未动运行中进程（壳 15824 / 宿主 28440 / 解锁服务 28748）。

### 改了什么（file:line）

- `docs/contracts.md:19`：ABI 号 `0x00010019` → `0x0001001B`；补 v1.26 文件通道暂停/继续（`nycdesk_transfer_pause` / `nycdesk_transfer_resume`）、v1.27 剪贴板延迟渲染（`nycdesk_clipboard_*`）；`v1.25 = 25 / 0x00010019` → `v1.27 = 27 / 0x0001001B`。
- `docs/desktop-ffi-v1.md:19-20`：`NYCDESK_FFI_VERSION_MINOR = 25` → `27`；`NYCDESK_FFI_ABI = 0x00010019`（v1.25）→ `0x0001001B`（v1.27）；版本沿革补 v1.26 / v1.27（并修掉 v1.25 句尾多出的一个 `）`）。
- `docs/ci.md:447`：selftest `49/49 detected OK` → `71/71 detected OK`。
- `docs/ci.md:20`：`checks` job 步骤清单补上 `verify-selftest`（steps.json 的 `gates.verify_test`）。
- `docs/ci.md:448`：`msvc-ctest` `failed=0/33` → `failed=0/38`；Skipped 清单去掉已不存在的 `inject_gate`（实测只跳过 `session_control_win` / `d3d_scale`）。
- `docs/ci.md:450`：`flutter-test` 的 `passed=809 skipped=2` → 日志 summary `1164 tests passed, 4 skipped`。
- `docs/ci.md:761`：`codeql_annotate.py --selftest` `12/12` → `17/17`。
- `docs/README.md:35`：`docs_drift.py --selftest` `5 条“必红输入”+ 2 条反向检查` → `6 条“必红输入”+ 2 条反向检查`（实测 6 DETECTED + 2 PASS = 8/8）。
- `docs/pin-manifest.md:478,502`：`trust_pin_check.py --selftest` `3 个违规夹具 / 3/3` → `5 个违规夹具 / 5/5`。

### 实查真值

- FFI：`native/ffi/nycdesk_ffi.h:30` `#define NYCDESK_FFI_VERSION_MINOR 27`、`:69` `#define NYCDESK_FFI_ABI 0x0001001B`；`native/win_media/tests/ffi_smoke_test.cpp:439,443` 断言 `NYCDESK_FFI_ABI == 0x0001001B` 与 `version == "1.27.0"`。
- selftest：`python tools/ci/runall.py --selftest` → `SELFTEST 71/71 DETECTED -> OK`；CI run `51468442042`（main `08e38e9105`）`checks` 日志 `GATE selftest=PASS detail=71/71 detected OK`。
- msvc-ctest：同一 CI run `native-msvc` 日志 `GATE msvc-ctest=PASS detail=100% passed failed=0/38 skipped=2 reason=no-hardware-gpu`，跳过项为 `session_control_win` / `d3d_scale`；`native/win_media/CMakeLists.txt` 共 38 个 `add_test`。
- flutter-test：同一 CI run `flutter-desktop` 日志 `🎉 1164 tests passed, 4 skipped.`。
- 其余自测：`docs_drift.py --selftest` 8/8 PASS（6 DETECTED + 2 PASS）；`codeql_annotate.py --selftest` 17/17 PASS；`trust_pin_check.py --selftest` 5/5 DETECTED；`run_kotlin_lint.sh --selftest` 6/6 PASS（文档里 6 个用例本来是对的）。
- `tools/ci/steps.json` 的 `gates` job 共 7 步：`workflow_sync` / `gen` / `runall` / `selftest` / `encoding` / `verify_test`（gate `verify-selftest`）/ `changelog`。

### 验证（本机在 head `0495cb319` 上复跑）

- `python tools/ci/docs_drift.py` → `docs_drift: 0 drift(s) in 0 file(s), 39 file(s) checked (schema_rev=35, VERSION=0.6.2)`，exit 0。
- `python tools/ci/runall.py --gate-lines` → `GATES 11/11 PASS`，exit 0；dup `29619/2001452` ratio `0.014799` cap `30022` headroom `403` input_digest `ab05c3045623e793db7ec482f7b475d6daf3aba6f5d6c56a1392e0ae405d801e`；boundary violations=0；contract checks=31 files=93 schema_rev=35；semantic pairs=44 drifts=0；secret leaks=0；trustpin violations=0；authgate 52/52 evidence=16/16；rules_guard changed=0。
- `python tools/ci/runall.py --selftest` → `71/71 DETECTED -> OK`。
- `python protocol/codegen/gen.py --check` → `94 file(s) up to date (schema_rev=35, messages=82, errors=53)`。

### 顺手发现但未改

- `tools/ci/ci_step.py` 的 `flutter_test` 明细解析在 `-j 1` 日志里会误抓测试名里的 `U+007F`（`+007`），CI GATE 行实际显示 `passed=007 skipped=0 failed=0`；本轮只改文档，未动工具脚本，建议另开一批修解析（应读 `N tests passed, M skipped` summary 行）。
- `docs/desktop-ffi-v1.md` §3 函数表只逐项写到 v1.20，v1.21–v1.27 的导出/事件没有章节；本轮只修版本号与沿革行，未补章节。
- `docs/ci.md:470` 的「19 个步骤，本机实测 987 秒」是 2026-12-10 的历史测量（当时 `steps.json` 确为 19 步；现为 25 步），保留历史口径未改。

## PR

- **colinqd/NYCDesk#176** `https://github.com/colinqd/NYCDesk/pull/176`（base `main`，head `docs/NYCD-375-docs-drift-2`）
  - 文档提交 `0495cb319`（5 个 docs 文件）；报告提交见 PR head。
  - 合并与 CI 结果见 Capy Drive 报告（合并后补 merge sha）。

## Needs

- 无阻塞。建议另开一批：① 修 `ci_step.py` 的 `flutter_test` 明细解析（当前 CI GATE 行 `passed=007`）；② 给 `docs_drift.py` 加 FFI ABI / selftest 计数 / steps.json 步骤清单的机核，避免同类漂移再靠人扫；③ 补 `docs/desktop-ffi-v1.md` §3 的 v1.21–v1.27 导出章节。

## Cost

- 墙钟约 20 分钟（02:24–02:44 UTC）；未调用付费评审。

## Lesson

- **`docs_drift.py` 只机核路径/schema/版本/行号/常量/冲突标记，不核自测计数、FFI ABI 号、steps.json 步骤清单**——这些数字只能靠人顺手扫；扫的时候要拿「本机实跑输出 + CI 日志」双证，不能只信文档里的旧数字。
- **CI 的 GATE 明细行不一定可信**：`flutter_test` 解析器在 `-j 1` 日志里抓到了测试名里的 `U+007F`（`+007`），GATE 行显示 `passed=007 skipped=0 failed=0`，而真正的 summary 行是 `1164 tests passed, 4 skipped`。核对测试数要看 summary 行，不要只看 GATE 明细。
- **历史测量不要跟着改**：`docs/ci.md` §9 的「19 个步骤 / 987 秒」在 2026-12-10 的 `steps.json` 上是对的（`git show 14b12d452a:tools/ci/steps.json` 19 步），今天 25 步不代表当时写错；只改「当前状态」口径的数字。
