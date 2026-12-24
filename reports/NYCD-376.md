# NYCD-376 —— 修 ci_step.py flutter_test 解析 bug + 补 docs/desktop-ffi-v1.md §3 v1.21–v1.27

## Outcome

**已完成（PR #177）。** 修掉 NYCD-375 报告列出但未改的两处：

1. **`tools/ci/ci_step.py` 的 `flutter_test` 明细解析**：根因是 GitHub Actions 上 `flutter test` 默认走 `github` reporter（`test_core` 的 `reporters.dart`：`inGithubContext ? 'github'`），日志里没有 compact reporter 的 `+N ~M -K` 进度行，只有每用例一行（`✅/❎/❌`）和末尾 summary 行 `🎉 1164 tests passed, 4 skipped.` / `::error::1160 tests passed, 4 failed, 2 skipped.`。旧正则 `\+(?P<passed>\d+)...` 不锚定行首、满日志找 `+数字`，抓到测试名 `拒绝「...」—— 控制字符 U+007F（DEL）：必须拒` 里的 `+007`，GATE 行写成 `passed=007 skipped=0 failed=0`。修法：先解析 github reporter 的 summary 行；没有 summary 时回退到锚定行首的 `MM:SS +N[ ~M][ -K]:` 进度行（先剥 ANSI 转义）；不再满日志匹配 `+数字`。
2. **`docs/desktop-ffi-v1.md` §3 函数表**：按 `native/ffi/nycdesk_ffi.h` 实查补齐 v1.16/v1.17/v1.21–v1.27 缺失的导出与事件章节（头文件 98 个导出，§9 对照表逐项对齐）。

### 改了什么（file:line）

- `tools/ci/ci_step.py:127-154`：`flutter_test` 明细解析改为「github reporter summary 行优先 + 锚定行首的 compact/expanded 进度行回退」。
- `tools/ci/ci_step.py:369-432`：`_selftest()` 新增反例夹具 `flutter_test_detail_ignores_test_name`（github 成功/失败形态 + compact 测试名带 `U+007F` 的形态），`expected` 1 → 2。
- `tools/ci/runall.py:167-169`：`EXPECTED_FIXTURES` 登记 `("ci_step", "flutter_test_detail_ignores_test_name")`；`_run_ci_step_selftest` 文档串同步。
- `docs/ci.md:447`：`selftest` 期望 `71/71` → `72/72`（新增 1 条夹具）。
- `docs/desktop-ffi-v1.md`：
  - §1 版本沿革补 v1.21 / v1.22；
  - §2.1 事件表补 8–16（`FILE_*` / `CAMERA_*` / `AUDIO_STATE` / `HOST_AUDIO_STATE` / `FILE_OP` / `CLIPBOARD_STATE`）与 payload 生命周期说明；
  - §3.2.1 光标状态快照（v1.22：`nycdesk_cursor_state` / `nycdesk_cursor_pixels` + `NycdeskCursorState`）；
  - §3.3.1 监听认证方式（v1.17：`nycdesk_listen_auth` / `nycdesk_listen_tls_auth`，老监听恒拒绝）；
  - §3.3.2 经信令服务器连接（v1.21：`nycdesk_connect_via_signaling` + `NycdeskSignalingInfo` / `nycdesk_signaling_info|server|endpoint`）；
  - §3.3.3 信令服务器身份探测（v1.23：`nycdesk_probe_signaling_pin`）；
  - §3.9 文件互传（v1.16 + v1.26 暂停/继续 `nycdesk_transfer_pause` / `resume`、`NycdeskTransferInfo.rate_bps/paused`）；
  - §3.10 文件管理写操作（v1.24：`nycdesk_file_*` + `NYCDESK_EVENT_FILE_OP`）；
  - §3.11 声音与静音（v1.22：`nycdesk_audio_*` / `nycdesk_host_audio_*`）；
  - §3.12 剪贴板延迟渲染（v1.27：`nycdesk_clipboard_*` + `NycdeskClipboardStatus`）；
  - §5 字符串所有权补新增的线程私有字符串查询；§9 对照表补全并改为 98 个导出。
- `reports/stage-b-metrics.md`：`runall.py` 的 metrics 门禁自动刷新（`tools` 诊断口径 token 26509 → 26556；门禁口径 dup 数字未变）。

### 先证伪看红再恢复

- 先只加夹具、不修解析：`python tools/ci/ci_step.py --selftest` → `ci_step selftest: 1/2 DETECTED -> MISS`（exit 1）。
- 旧 `_detail` 对三条反例的实际输出：github 成功形态 `passed=007 skipped=0 failed=0`（与 CI GATE 行一致）、github 失败形态 `exit=0`、compact 测试名带 `U+007F` 形态 `passed=007 skipped=0 failed=0`。
- 修解析后：`ci_step.py --selftest` → `2/2 DETECTED -> OK`；`runall.py --selftest` → `72/72 DETECTED -> OK`。

### 实查真值

- 头文件：`native/ffi/nycdesk_ffi.h` 共 98 个 `NYCDESK_FFI_API` 导出、17 个 `NYCDESK_EVENT_*` 事件；脚本比对 `docs/desktop-ffi-v1.md` §9 表 98/98 一一对应，事件 17/17 均在文档中出现。
- 版本口径：`NYCDESK_FFI_VERSION_MINOR = 27`、`NYCDESK_FFI_ABI = 0x0001001B`；文件管理写操作按头文件顶部注释 / `ffi_smoke_test.cpp` / `docs/contracts.md` 记为 v1.24（头文件 §3.x 小节注释里的「v1.23」是笔误，未改头文件）。
- `flutter test` reporter：`test_core-0.6.8/lib/src/runner/configuration/reporters.dart` 的 `inGithubContext ? 'github'`；`github.dart` 的 summary 行格式 `🎉 N tests passed[, M failed][, K skipped].` / `::error::...`；测试名 `U+007F` 来自 `tests/fixtures/paircode_vectors.json` → `apps/desktop_ui/test/connect_string_test.dart`。

### 验证（本机在 head `30f307c02` 上复跑）

- `python tools/ci/runall.py` → **11/11 PASS**；dup `29619/2001452` ratio `0.014799` cap `30022` headroom `403` input_digest `ab05c3045623`；boundary violations=0（`native/win_media` 16588/16600 余 12、`native/linux_media` 7975/15100、`apps/android/app/src/main` 18263/18400 余 137）；contract 31 项 / 93 文件 / schema_rev=35；semantic 44 组 0 drift；secret 0；trustpin 0；authgate 52/52；rules_guard changed=0。
- `python tools/ci/runall.py --selftest` → **72/72 DETECTED -> OK**。
- `python tools/ci/docs_drift.py` → `docs_drift: 0 drift(s) in 0 file(s), 39 file(s) checked (schema_rev=35, VERSION=0.6.2)`。
- `python protocol/codegen/gen.py --check` → `94 file(s) up to date (schema_rev=35, messages=82, errors=53)`。
- `ruff check tools/ci` → `All checks passed!`。

## PR

- **colinqd/NYCDesk#177** `https://github.com/colinqd/NYCDesk/pull/177`（base `main`，head `fix/NYCD-376-ci-step-ffi-doc`）
  - 代码/文档提交 `30f307c02`；报告提交见本文件所在提交。
  - 合并判据：8 个必需 check 绿 + 无 open finding + 无冲突；达判据后按任务书直接合并。

## Needs

- 无阻塞。后续建议（不在本批）：给 `docs_drift.py` 加 FFI 导出/事件与头文件的机核（当前 §9 对照表只能靠人/脚本扫），避免下次加导出再漂移。

## Cost

- 墙钟约 18 分钟（02:49–03:07 UTC）；未调用付费评审。

## Lesson

- **CI 上 `flutter test` 的默认 reporter 与本地不同**：GitHub Actions 走 `github` reporter（没有 `+N` 进度行，只有每用例一行 + summary 行），本地走 compact/expanded。解析器必须按 reporter 的真实输出形态写，不能假设 `+N` 一定存在；任何「满日志找 `+数字`」的正则都会被测试名里的 `U+007F` 这类文本带偏。
- **反例自测要先证伪**：先加夹具跑出 `1/2 MISS` 并记录旧解析的 `passed=007`，再修解析看 `2/2 OK`；否则「一上来就绿」无法证明夹具真的在检查东西。
- **新增夹具要同步计数**：`runall.py` 的 `EXPECTED_FIXTURES` 与 `docs/ci.md` 的 `--selftest` 期望数一起改（71 → 72），否则 `--selftest` 会报未登记夹具或文档漂移。
