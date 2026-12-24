# NYCD-386：清理最后提交早于 2026-12-22 的过期文档

## Outcome

已完成并开 PR **colinqd/NYCDesk#187**（base `main`，分支 `chore/NYCD-386-prune-stale-docs`，代码提交 `126cf6c30`，本报告随后提交）。

### 删除清单（实算，不照抄任务书估算）

判定口径：`git -c core.quotePath=false ls-files` 取全部被跟踪的 `.md` / `.docx` / `.html`，逐个跑
`git log -1 --format=%ad --date=short -- <file>`，最后提交早于 `2026-12-22` 的共 **322** 个。
`git rm` 删除 **317** 个；保留 5 个硬依赖/生成物：
- `CHANGELOG.md`：`tools/ci/changelog_gate.sh` 硬依赖的生成物；
- `docs/release-notes/0.5.4.md`、`0.5.5.md`、`0.6.0.md`：`tools/release/changelog.sh` 生成已打 tag 的历史段时硬依赖它们（删掉后 `changelog.sh --check-suffix` 实测 rc=1，恢复后 rc=0）；
- `DOC/plan/NYCDesk-实机验收清单-2026-12-15.md`：`packaging/windows/build-portable.ps1` 把它打进 portable 包作为 `docs/DEVICE-ACCEPTANCE.md`，`verify-portable-lifecycle.ps1` 硬依赖该文件（删掉后 CI `Windows GUI portable package` 在打包校验步失败，恢复后应转绿）。

| 目录 | 删除数 |
|---|---:|
| `reports/` | 223 |
| `DOC/` | 41 |
| `docs/` | 22 |
| `coord/` | 8 |
| `tests/` | 6 |
| `tools/` | 5 |
| `apps/` | 4 |
| `.workbuddy/` | 4 |
| `server/` | 1 |
| `plans/` | 1 |
| `pki/` | 1 |
| `packaging/` | 1 |
| `CHANGELOG.md` / `docs/release-notes/*` / `DOC/plan/NYCDesk-实机验收清单-2026-12-15.md` | 0（保留） |

保留最后提交 ≥ 2026-12-22 的文档：`README.md`、`DOC/STATUS.md`、`docs/README.md`、`docs/ci.md`、
`docs/contracts.md`、`docs/desktop-ffi-v1.md`、`docs/file-manager.md`、`docs/pin-manifest.md`、
`docs/release.md`、`docs/session-channels.md`、`docs/signaling-upgrade.md`、`docs/android-direct.md`、
`docs/linux-host.md`、`docs/signaling-deploy-runbook.md`、`reports/NYCD-367/372/374/375/376/381/382/383/384.md`、
`reports/NYCD-331.md`、`reports/delivery-2026-12-21.md`、`reports/stage-b-metrics.md`、`coord/status.md` 等。

### 连带修复

- **`docs_drift` 153 → 0**：`docs/README.md` 索引重写为仅列现存 11 份文档；`DOC/STATUS.md` 中指向已删报告/文档的链接改为纯文本标识（顶部加 2026-12-24 清理说明）；`README.md`、`docs/android-direct.md`、`docs/ci.md`、`docs/contracts.md`、`docs/desktop-ffi-v1.md`、`docs/linux-host.md`、`docs/pin-manifest.md`、`docs/release.md`、`docs/session-channels.md`、`docs/signaling-deploy-runbook.md` 中指向已删文档的路径/链接逐处改写，不留死链。
- **`authgate` stale=1 → 0**：`tools/ci/rules.toml` 删除已删 `docs/controlled-mode.md` 的 `[[authgate.allow]]` 条目；`tools/ci/rules.lock.json` 用 `python tools/ci/rules_guard.py --update-lock --why "NYCD-386 清理过期文档：docs/controlled-mode.md 已删除，移除其 authgate 白名单条目（声明点随文件消失，条目过期）"` 重签。
- **其余保留文档的已删引用**：`native/unlock_service/README.md`、`native/win_media/README.md`、`protocol/README.md`、`tools/test/android-control-e2e.md`、`reports/delivery-2026-12-21.md` 改为描述性文字；`coord/status.md` 修掉 2 处 markdown 链接并在顶部加历史记录说明（其余反引号历史引用保留为历史记录）。
- **`reports/stage-b-metrics.md`**：`metrics.py` 重生成（`tools` token 数 26739 → 26735，因 `rules.toml` 删 5 行）。
- **`docs/release-notes/*` 保留**：CI `checks` 首轮红在 `gates.changelog`——`tools/release/changelog.sh` 会按已打 tag 把 `docs/release-notes/<版本>.md` 插进历史段，删掉 0.5.4/0.5.5/0.6.0 三份后 `--check-suffix` 判红；恢复三份后 `GIT_CLIFF=build/ci/tools/git-cliff-2.14.2/git-cliff-2.14.2/git-cliff.exe bash tools/release/changelog.sh --check-suffix` 实测 rc=0。
- **`DOC/plan/NYCDesk-实机验收清单-2026-12-15.md` 保留**：CI `Windows GUI portable package` 在「生成严格要求 GUI 的 portable ZIP 与 SBOM」步失败——`build-portable.ps1` 把该文件拷成包内 `docs/DEVICE-ACCEPTANCE.md`，`verify-portable-lifecycle.ps1` 的必需文件清单硬依赖它；恢复后该步应通过。

### 根因

- 过期文档的判定只能按 git 最后提交日期，不能按文件 mtime（主仓工作区文件 mtime 都是检出时间）。
- 任务书估算约 440 个，实际按 `.md` / `.docx` / `.html` 口径是 322 个；若把 `.txt` 证据/日志也算进来是 434 个，但任务书明确文档文件为 `.md` / `.docx` / `.html`，且 `reports/evidence` 的 `.txt` 是证据不是文档，故未删。
- 删除文档会连带打断三类东西：`docs_drift` 的链接/路径检查、`authgate` 的文档声明白名单、以及保留文档里的引用；三者都在本 PR 内一并修掉。

### 验证数字（最终树）

| 项 | 结果 |
|---|---|
| `python tools/ci/runall.py` | **12/12 PASS**；dup `30212/2031593` ratio `0.014871` cap `30474` **headroom 262**；boundary violations=0；common_sync missing=0 stale=0；authgate declarations=49 allowlisted=49 stale=0；docs_drift files=14 drifts=0 |
| `python tools/ci/runall.py --selftest` | **82/82 DETECTED -> OK** |
| `python tools/ci/docs_drift.py` | **0 drift(s) in 0 file(s), 14 file(s) checked**（schema_rev=35, VERSION=0.6.2） |
| `python protocol/codegen/gen.py --check` | **94 file(s) up to date**（schema_rev=35, messages=82, errors=53） |
| `python -m ruff check tools/ci` | All checks passed |
| `python tools/test/ci_encoding_test.py` | default/gbk/utf-8 三口径均 `gates=12/12`，summary PASS |
| `python tools/test/verify_test.py` | 0 failure |
| `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` | workflow OK（10 jobs, 26 steps） |
| `GIT_CLIFF=build/ci/tools/git-cliff-2.14.2/git-cliff-2.14.2/git-cliff.exe bash tools/release/changelog.sh --check-suffix` | rc=0（历史段与 cliff.toml + 提交历史一致） |

### 未验证 / 说明

- `bash tools/ci/changelog_gate.sh` 整脚本本机运行 121s 超时无输出（疑似下载/自测环节卡住），改用缓存 git-cliff 直接跑 `changelog.sh --check-suffix` 验证通过；CI `checks` 首轮红在 `gates.changelog`，恢复 `docs/release-notes/*` 后应转绿。
- 未跑三端构建/测试（本批只删文档、改文档与 `tools/ci` 配置，未改产品代码）。
- `reports/evidence` 下的 `.txt` / `.log` / `.out` 证据文件未删（不在 `.md` / `.docx` / `.html` 范围）。

## PR

- **colinqd/NYCDesk#187** `https://github.com/colinqd/NYCDesk/pull/187`（base `main`，head `chore/NYCD-386-prune-stale-docs`）
  - 代码提交 `126cf6c30`；本报告随后提交。

## Needs

无阻塞。提示：`CHANGELOG.md` 按「CI 硬依赖的生成物」保留，未按日期删除；若用户要求连它也清掉，需要同时改 `tools/ci/changelog_gate.sh` 与 `tools/release/changelog.sh`，属另一批。

## Cost

单线程；约 35 分钟；工具往返约 45 次；临时目录 `D:\tmp\NYCD-386\` 已清理。

## Lesson

- `git ls-files` 默认 `core.quotePath=true` 会把中文路径转义加引号，按 `.md$` 过滤会漏掉 17 个中文名文档；必须用 `git -c core.quotePath=false ls-files` 或 `-z`。
- 删文档不是纯删除：`docs_drift` 只扫 `docs/**/*.md + README.md + DOC/STATUS.md`，但 `authgate` 的白名单在 `rules.toml` 里锁着文档声明点，删文档会让它报 stale；`rules.lock.json` 必须走 `rules_guard.py --update-lock --why` 重签，不能手改。
- `CHANGELOG.md` 与 `docs/release-notes/<已打 tag 版本>.md` 是 `changelog_gate.sh` / `changelog.sh` 的硬依赖，不能按「最后提交日期」当过期文档删；删文档前先查脚本对它们的读取。
