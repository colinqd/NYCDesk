# NYCD-382：NYCD-356 剩余 P2/P3 + 锁屏红线 + docs_drift 第 12 道门禁

## Outcome

已完成并开 PR **colinqd/NYCDesk#178**（base `main`，分支 `fix/NYCD-382-tools-ci-p2p3`，代码提交 `677f2bcfc`，本报告随后提交）。按任务书逐条核对 NYCD-356 Findings 表：F-04…F-11 已由 #164 修掉，本次只修仍未修的 F-12…F-22（F-20 按报告最低要求补文档，ACL 收紧未做，理由见下），并完成两条 follow-up。

### NYCD-356 Findings 逐条状态

| 编号 | 级别 | 状态 | 本次处置 / 证据 |
|---|---|---|---|
| F-04 | P2 | 已修（#164） | `tools/ci/runall.py:268-299` 的 `_collect_selftest` 同时校验退出码、`all_detected`、夹具清单一致性；`EXPECTED_FIXTURES` 含 `rules_guard_tls_case_deleted`。本次核对未改。 |
| F-05 | P2 | 已修（#164） | `tools/ci/trust_pin_check.py:88-89` 改为 `BASE64_RUN_RE` 按行提取 base64 片段；单行/同行拼接夹具在 `tests/fixtures/violations/`。本次核对未改。 |
| F-06 | P2 | 已修（#164） | `tools/ci/ci_step.py` 后台读线程 + deadline + 杀进程树；`ci_step --selftest` 的 `timeout_kills_process_tree` 在本次 `runall --selftest` 中仍 DETECTED。 |
| F-07 | P2 | 已修（#164）+ 本次补漏 | `build_android_probe.ps1` / `android_wifi_control_test.sh` 已删唤醒/解锁/改息屏/kill-server；本次删掉 `tools/hil/android_input_probe.ps1:131-134` 的 `KEYCODE_WAKEUP`/`dismiss-keyguard`/`svc power stayon`/`screen_off_timeout`，改为 `dumpsys power/window` 前置检查（`tools/hil/android_input_probe.ps1:108-122`）。 |
| F-08 | P2 | 已修（#164） | `tools/test/e2e/w_w_input_e2e.ps1:313-318` 发现同名进程直接报错退出，收尾只 `Stop-Process -Id` 自起 PID。本次核对未改。 |
| F-09 | P2 | 已修（#164） | `tools/deploy/aws-ubuntu22/install-signaling.sh:483-492` 用 `mktemp -d` 私有目录 + trap 清理，healthz 写 `$TMP_DIR/health.json`。本次核对未改。 |
| F-10 | P2 | 已修（#164） | `tools/hil/collect_env.ps1:26,64-77` 默认脱敏，`-IncludeIdentifiers` 才输出原始值。本次核对未改。 |
| F-11 | P2 | 已修（#164） | `tools/test/e2e/linux_host_matrix_e2e.sh` 去掉 DHL/旧 jam 路径，默认从脚本位置推导仓根，临时目录用 `mktemp -d`。本次核对未改。 |
| F-12 | P3 | 未修→本次修 | 4 个 workflow 的 `uses:` 全部 pin 到 commit SHA（保留 `# v4/v5` 注释）；16 处 `actions/checkout` 全部加 `persist-credentials: false`。`rg "uses: .*@v[0-9]" .github/workflows/` 无命中。 |
| F-13 | P3 | 未修→本次修 | `packaging/android/build-apk.ps1:44-67` 不再把 `storePassword`/`keyPassword` 放进 `-P` 命令行，改走 `ORG_GRADLE_PROJECT_*` 环境变量并在 `finally` 恢复；`rg -- "-Pnycdesk\.(storePassword|keyPassword)"` 无命中。 |
| F-14 | P3 | 未修→本次修 | `tools/ci/docs_drift.py:69,261` 新增 `MD_IMAGE_RE` 并检查图片链接；注释改为「图片同样可能被搬走」；`--selftest` 新增 `docs_drift_image` 必红夹具（禁用 `MD_IMAGE_RE` 时红、恢复后绿，实测见下）。 |
| F-15 | P3 | 未修→本次修 | `packaging/windows/install-autostart.ps1:38-43,99` 用 `[System.Security.SecurityElement]::Escape()` 转义 `$Exe`/`$User`/`$TaskName`，并在写盘前 `[xml]$xml` 校验；同时补 UTF-8 BOM（原文件无 BOM，PowerShell 5.1 解析报 4 个语法错，`powershell -File` 无法运行）。 |
| F-16 | P3 | 未修→本次修 | `tools/ci/codeql_annotate.py:202-211` 缺 `security-severity` 且 `result.level=error` 时发 `::error`；`file=` 用 `_escape_prop(uri)` 转义；自测新增「无 severity 的 error 发 error」「uri 属性转义」两条，17→19。 |
| F-17 | P3 | 未修→本次修 | `tools/deploy/aws-ubuntu22/install-signaling.sh:234-263` 校验 `--relay-addr`（主机名/IPv4/IPv6，拒绝换行）与 `--relay-secret-env`（`^[A-Za-z_][A-Za-z0-9_]*$`，拒绝换行），防止 sed 模板注入。 |
| F-18 | P3 | 未修→本次修 | `tools/deploy/aws-ubuntu22/gen-server-cert.sh:45-49,61-92` 校验 `--hosts`/`--host` 为合法 DNS/IP（拒绝引号/空格/换行），`--out` 父目录自动 `mkdir -p`。 |
| F-19 | P3 | 已不存在（前批已修） | `tools/bench/run_floor_sweep.sh:18` 默认目录改为 `${TMPDIR:-/tmp}/nycdesk-floor-sweep`，可用 `NYCDESK_FLOOR_SWEEP_WORK` 覆盖；`rg "nycd-128|\.capy/work"` 无命中。 |
| F-20 | P3 | 部分修复（文档） | 按报告最低要求补文档：`docs/release.md:236-239`、`packaging/windows/README-autostart.md:38-39`、`packaging/windows/install-wer-dumps.ps1:12-16,42` 写明共享目录 `BUILTIN\Users` 修改权限的假设与 minidump 可能含配对码/TLS 会话材料的风险。**ACL 收紧/改每用户目录未做**：WER 以崩溃进程用户身份写盘并按 `DumpCount` 轮转，收紧 ACL 可能破坏轮转；本机非管理员、无法在不改系统 WER 的前提下验证，属产品决策，按任务书「风险太大/需要产品决策跳过并写明理由」处理。 |
| F-21 | P3 | 未修→本次修 | 删除 `[metrics].platform_loc_max` 重复阈值：`tools/ci/metrics.py:130` 只保留从 `[boundary].platform_max_loc` 派生的 `platform_loc_limit`；`tools/ci/rules.toml:573` 删除该键；`tools/ci/gatelib.py:61` 兜底同步删除；`tools/ci/rules.lock.json` 按理由重签（`rules_guard --update-lock --why ...`）。 |
| F-22 | P3 | 未修→本次修 | `tools/ci/common_source_sync.py:49` 在匹配 `.cpp` 前 `split("#", 1)[0]` 剥掉行尾注释；新增 `--selftest` 夹具 `common_sync_inline_comment` 并接入 `runall --selftest`（`tools/ci/runall.py:107,200-211`）。 |

### 两条 follow-up

1. **锁屏红线**：`tools/hil/android_input_probe.ps1` 删除 4 条注入（`KEYCODE_WAKEUP` / `dismiss-keyguard` / `svc power stayon true` / `settings put system screen_off_timeout`），改为 `dumpsys power`/`dumpsys window` 前置检查（`tools/hil/android_input_probe.ps1:108-122`）；不满足时明确报错退出 2，不替用户动设备。`rg "KEYCODE_WAKEUP|dismiss-keyguard|stayon|screen_off_timeout|kill-server"` 只剩错误提示文案与注释。
2. **docs_drift 纳入第 12 道门禁**：
   - `tools/ci/docs_drift.py`：新增 `--root`（`512`）、单行 `--json` 带 `gate`/`status: pass|fail`（`543`）、`--selftest --json` 9 条夹具（`406-500`，含 `docs_drift_image` 必红输入与 `docs_drift_clean`/`docs_drift_archive` 反向检查）；`load_truth`/`load_pair_truth`/`resolve_path`/`check_file`/`collect_files` 全部接受 `root`；补 `_configure_utf8_output`（`48`）保证 GBK 控制台不炸。
   - `tools/ci/runall.py`：`GATES` 追加 `("docs_drift", "docs_drift.py")`（`72`）；`SELFTEST_GATES` 加 `common_sync`/`docs_drift`（`200-211`）；`EXPECTED_FIXTURES` 加 1 条 common_sync + 9 条 docs_drift（`107,169-177`）；`_summarise` 加 `docs_drift` 分支（`397`）。
   - 文档/CI 口径：`docs/ci.md:9,426-430,448,519,702,763`、`README.md:65`、`docs/README.md:35`、`.github/workflows/ci.yml:68` 同步为 12 道 / 12/12 / selftest 82/82 / codeql selftest 19/19。

### 根因

- 这批 finding 来自只读复审：F-04…F-11 是门禁/脚本的共享设备与安全卫生问题，已在 #164 修掉；剩余 F-12…F-22 是「没有测试盯着的脚本边界」——XML/JSON 字符串插值、shell 参数进 sed 模板、PowerShell 口令进命令行、workflow action 可变 tag、`metrics` 阈值两份拷贝、`common_sync` 行尾注释。它们平时不触发，所以既有的门禁/单测不会红。
- `docs_drift.py` 之前没进门禁，是因为接口与 `runall` 不兼容（无 `--root`、`--json` 多行且无 `status`、`--selftest` 无 JSON），且文档改坏是否允许合并没有定论；本次按任务书把它对齐成第 12 道门禁，并补图片链接检查（F-14 的注释与实现相反，正是没有夹具盯着的表现）。
- `android_input_probe.ps1` 的锁屏注入是 #164 清理 F-07 时漏掉的同类路径（任务书当时只列了 `build_android_probe.ps1` 与 `android_wifi_control_test.sh`）。

### 红 → 绿证据

- **F-14 图片链接**：把 `MD_IMAGE_RE` 替换成永不匹配的正则 → `check_file` 对 `![坏图](definitely-missing.png)` 返回 `[]`；恢复后返回 `['图片链接目标不存在：definitely-missing.png']`。
- **F-16 codeql**：`score=0.0, result.level=error` 旧逻辑 `level=warning`，新逻辑 `level=error`；`codeql_annotate.py --selftest` 17→19 全过。
- **F-22 common_sync**：同一段 `add_library` 文本，旧解析 `['a.cpp', 'b.cpp']`（把行尾注释里的 `b.cpp` 当必需源），新解析 `['a.cpp']`；`common_source_sync.py --selftest` 1/1。
- **F-15 XML**：旧插值 `<Task><Command>C:\A&B\nycdesk.exe</Command></Task>` 用 `[xml]` 解析报错；修后 `install-autostart.ps1 -Exe "D:\tmp\NYCD-382\nycdesk&test.exe" -TaskName "NYCDesk&Test" -WhatIf` 通过（exit 0）。
- **F-17/F-18 注入**：`install-signaling.sh --relay-addr 'bad|addr'` / `--relay-secret-env 'BAD-NAME'` / 含换行输入均 exit 2；`gen-server-cert.sh --hosts 'good.example.com,bad"host'` / `--host 'bad host'` / 含换行输入均 exit 2；`--out` 父目录自动创建。
- **F-12**：`rg "uses: .*@v[0-9]" .github/workflows/` 无命中；16 个 checkout 全部有 `persist-credentials: false`。
- **F-13**：`rg -- "-Pnycdesk\.(storePassword|keyPassword)" packaging/android/build-apk.ps1` 无命中；PowerShell Parser 0 错误。
- **F-21**：`rules_guard.py --json` → `pass [] [] []`；`rg "platform_loc_max" tools/ci/` 只剩 `rules.lock.json` 历史 why 文本。
- **锁屏红线**：`rg "KEYCODE_WAKEUP|dismiss-keyguard|stayon|screen_off_timeout|kill-server" tools/hil/android_input_probe.ps1` 只剩错误提示/注释；PowerShell Parser 0 错误。

### 验证数字（最终树）

| 项 | 结果 |
|---|---|
| `python tools/ci/runall.py --gate-lines` | **GATES 12/12 PASS**；dup `29619/2001452` ratio `0.014799` cap `30022` **headroom 403** `input_digest=ab05c3045623`；boundary violations=0（win_media 16588/16600、linux_media 7975/15100、android 18263/18400）；common_sync missing=0 stale=0；docs_drift files=39 drifts=0 |
| `python tools/ci/runall.py --selftest` | **82/82 DETECTED -> OK** |
| `python tools/ci/docs_drift.py` | **0 drift(s) in 0 file(s), 39 file(s) checked**（schema_rev=35, VERSION=0.6.2） |
| `python tools/ci/docs_drift.py --selftest` | **9/9 DETECTED -> OK** |
| `python protocol/codegen/gen.py --check` | **94 file(s) up to date**（schema_rev=35, messages=82, errors=53） |
| `ruff check tools/ci` | All checks passed |
| `python tools/test/ci_encoding_test.py` | default/gbk/utf-8 三口径均 `gates=12/12`，summary PASS |
| `python tools/test/verify_test.py` | 0 failure |
| `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` | workflow OK（10 jobs, 26 steps） |
| `bash -n` | `install-signaling.sh` / `gen-server-cert.sh` 通过 |
| PowerShell Parser | 4 个修改的 `.ps1` 均 0 错误 |

### 未验证 / 后续

- 真机/root/管理员环境未实跑：`install-signaling.sh`、`gen-server-cert.sh`、`install-wer-dumps.ps1`（ACL 收紧未做）、`android_input_probe.ps1` 真机流程；只做了语法/非法输入/离线验证。
- `packaging/android/build-apk.ps1` 的 release 签名路径仍是 DEFERRED（`app/build.gradle.kts` 无 signingConfigs），本次只改口令传递方式，未实际跑 release 构建。
- F-20 的 ACL 收紧/每用户转储目录需要产品决策与管理员实机验证，本次按报告最低要求补文档。

## PR

- **colinqd/NYCDesk#178** `https://github.com/colinqd/NYCDesk/pull/178`（base `main`，head `fix/NYCD-382-tools-ci-p2p3`）
  - 代码提交 `677f2bcfc`；本报告随后提交。
  - Capy 自动评审额度用尽，按 `skills/review-pr` 做人审并回帖。

## Needs

无阻塞。提示：F-20 的 ACL 收紧/每用户目录需产品决策；`install-autostart.ps1` 补 BOM 后 `uninstall-autostart.ps1` 仍无 BOM（不在本批范围）。

## Cost

单线程；约 45 分钟；工具往返约 60 次；未跑构建/三端测试（本批只改 tools/ci、workflow 与脚本；门禁、编码稳定性、脚本语法/非法输入已覆盖）；临时目录 `D:\tmp\NYCD-382\` 已清理。

## Lesson

- 脚本类修复也要有「坏输入必红」的实跑：XML 转义用 `&` 路径、shell 参数用 `|`/引号/换行、PowerShell 口令看命令行参数——这些边界没有测试盯着就会一直留在仓库里。
- 门禁接入前先对齐接口契约：`--root`、单行 JSON、`status`、`--selftest --json` 的 `detected/expected/all_detected` 缺一不可；`docs_drift` 之前 `--json` 还是多行 `indent=2`，`runall._run_gate` 根本解析不到。
- PowerShell 5.1 对无 BOM 的 UTF-8 中文脚本会按 ANSI 解码并报语法错；`install-autostart.ps1` 的 F-15 修复必须同时补 BOM 才能在文档写的 `powershell -File` 路径上生效。
