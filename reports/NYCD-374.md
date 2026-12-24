# NYCD-374 修掉 docs/*.md 的 7 处 docs_drift 历史漂移

## Outcome

**已完成（PR #175）。** `python tools/ci/docs_drift.py` 从 main 上的 7 drift / 5 文件清零到 **0 drift**（39 文件检查，schema_rev=35, VERSION=0.6.2）；只改文档，未改代码、未动运行中进程（壳 15824 / 宿主 28440 / 解锁服务 28748）。

### 改了什么（file:line）

- `docs/README.md:16-17`：`schema_rev=31` → `schema_rev=35`（两处）。
- `docs/README.md:19`：版本示例 `0.6.0` / `600` → `0.6.2` / `602`（与 VERSION 一致）。
- `docs/contracts.md:13`：`schema_rev=31` → `schema_rev=35`。
- `docs/contracts.md:20`：`schema_rev=31` → `schema_rev=35`；会话消息 49 条（id 1–49）→ 67 条（id 1–67）。
- `docs/contracts.md:22`：信令消息 14 条（id 101–114）→ 15 条（id 101–115）。
- `docs/contracts.md:25`：错误码 42 条 → 53 条。
- `docs/file-manager.md:7`：`schema_rev=31` → `schema_rev=35`（`（rev 31）` 是 handoff 契约自身版本，保留）。
- `docs/session-channels.md:13`：`schema_rev=31` → `schema_rev=35`；会话消息 49 条（id 1–49）→ 67 条（id 1–67）。
- `docs/release.md:211-213`：`packaging/evidence/portable-lifecycle/portable-lifecycle.json` 不存在——实查是 `verify-portable-lifecycle.ps1` 的运行产物（脚本第 13 行 `$evidenceDir` 指向 `packaging\evidence\portable-lifecycle`），从未入库；入库证据是 `packaging/evidence/20261125/portable-lifecycle.json`（脚本在 `e1133c3a7` 原写 `20261125`，`e578e6fe2` 改到 `portable-lifecycle` 并同步改了文档，但新目录未提交）。改为指向入库证据，并保留运行产物路径说明（非反引号，避免 docs_drift 把未入库产物当仓库路径）。

### 实查真值

- `protocol/schema/protocol.toml` `[meta]`：`protocol_version=2`、`schema_rev=35`。
- `python protocol/codegen/gen.py --check` → `94 file(s) up to date (schema_rev=35, messages=82, errors=53)`。
- 会话消息 67 条（id 1–67）、信令消息 15 条（id 101–115）、错误码 53 条（`protocol/schema/errors.toml` 的 `[error]` 53 项）。
- `VERSION=0.6.2`，`versionCode=602`（`apps/android/app/build.gradle.kts` 推导）。

### 验证

- `python tools/ci/docs_drift.py` → `docs_drift: 0 drift(s) in 0 file(s), 39 file(s) checked (schema_rev=35, VERSION=0.6.2)`，exit 0。
- `python tools/ci/docs_drift.py --selftest` → `8/8 PASS`。
- `python tools/ci/runall.py` → **11/11 PASS**；dup `29619/2001452` ratio `0.014799` cap `30022` headroom `403` input_digest `ab05c3045623e793db7ec482f7b475d6daf3aba6f5d6c56a1392e0ae405d801e`；boundary violations=0；contract checks=31 files=93 schema_rev=35；semantic pairs=44 drifts=0；secret leaks=0；trustpin violations=0；authgate 52/52 evidence=16/16；rules_guard changed=0。
- `python tools/ci/runall.py --selftest` → **71/71 DETECTED -> OK**。
- `python protocol/codegen/gen.py --check` → 94 files up to date。

### 评估：把 docs_drift.py 加进 runall.py

**本轮不接入，建议另开一批适配。** 实测：

- `python tools/ci/docs_drift.py --root . --json` → `docs_drift.py: error: unrecognized arguments: --root`（exit 2）；`runall._run_gate` 固定传 `--root <root> --json`。
- `docs_drift.py --json` 输出只有 `truth/scope/files_checked/drift_count/files_with_drift/drifts`，没有 `runall.run_all` 判绿要求的 `status: "pass"`。
- `runall._summarise` 没有 `docs_drift` 分支（会落到 `(unknown gate)`）；`runall --selftest` 的 `SELFTEST_GATES` / `EXPECTED_FIXTURES` 也没有它（docs_drift 的 `--selftest` 不支持 `--json`）。
- 接入会改变门禁计数：`docs/ci.md:9,447,518`、`README.md:65`、`.github/workflows/ci.yml:67` 都写着 11 道 / 11/11；`docs/ci.md:426` 还明确写着 docs_drift 是「候选第 12 道门禁……本轮只评估、不接入」。
- 结论：需要先给 docs_drift 加 `--root`、`status` 字段、JSON 自测输出，再改 runall 摘要/夹具与上述文档/CI 步骤名；改动不小，按任务书「会牵动门禁计数/文档就只写建议」处理。

### 顺手发现但未改（不在本批 7 处内）

- `docs/contracts.md:19` 与 `docs/desktop-ffi-v1.md:19-20` 仍写 FFI `v1.25` / `0x00010019`，实际 `native/ffi/nycdesk_ffi.h:30,69` 是 `NYCDESK_FFI_VERSION_MINOR 27` / `NYCDESK_FFI_ABI 0x0001001B`（v1.26 文件通道暂停/继续、v1.27 剪贴板导出）；`docs/desktop-ffi-v1.md` 不在本任务列出的 5 个文件内，未动。
- `docs/ci.md:447` 写 `selftest 49/49`，本机实测 `runall.py --selftest` 为 `71/71`；不在本任务文件内，未动。

## PR

- colinqd/NYCDesk#175（base `main`，head `docs/NYCD-374-docs-drift`）。
- 文档提交 `668228d77`；报告提交为本文件所在提交。
- 待 CI / 评审 / 合并结果回填。

## Needs

- 无阻塞。建议另开一批：① 给 docs_drift 加 `--root`/`status`/JSON 自测后接入 runall（第 12 道门禁）；② 同步 `docs/desktop-ffi-v1.md` 与 `docs/contracts.md:19` 的 FFI v1.26/v1.27 口径；③ 修 `docs/ci.md:447` 的 49/49 → 71/71。

## Cost

- 约 20 分钟（实查 + 改文档 + 门禁 + 报告）。

## Lesson

- **「文档里引用的路径」要分清入库证据与运行产物**：`verify-portable-lifecycle.ps1` 在 `e578e6fe2` 把输出从 `packaging/evidence/20261125/` 改到 `packaging/evidence/portable-lifecycle/`，文档同步改了，但新目录从未提交；`docs_drift.py` 只认仓库里存在的路径，于是把运行产物报成漂移。写运行产物路径时不要放进反引号（或先把它登记进 artifact 目录），入库证据要指真实文件。
- **更新 schema_rev 时同句计数一起换**：`docs/contracts.md` 与 `docs/session-channels.md` 的「会话消息 49 条 / 信令 14 条 / 错误码 42 条」都是 schema_rev 31 时代的数字，docs_drift 只查 `schema_rev=N`，不查计数；按 `66da41ecf` 的既有口径一并改成实测值（67 / 15 / 53）。
- **docs_drift 不在门禁里**：它不在 `runall.py` 的 11 道里，也不在 CI；这次是单独跑才发现 7 处漂移。接入前要先解决 `--root` 与 `status` 契约，否则直接加会红。
