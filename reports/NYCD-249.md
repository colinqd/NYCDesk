# NYCD-249：0.6.2 发布面（版本号 + CHANGELOG + v0.6.2 tag + dup 重锚）

- PR：https://github.com/colinqd/NYCDesk/pull/34（base `main`）
- 基线：`origin/main` = `912b012a`（0.6.1 + NYCD-243 间接显示自证 + NYCD-248 远程解锁 + NYCD-250 会话预算根修）
- **不改功能代码**，只做发布面

## 1. 结论

0.6.2 的发布面已落地并通过本地全部门禁：

| 提交 | 内容 |
|---|---|
| `6a05424` | 版本 0.6.1 → 0.6.2（`versionCode 602` 由 Gradle 从 `VERSION` 推导） |
| `v0.6.2`（注解 tag → `6a05424`） | 先推 origin，早于任何 CI 门禁 |
| `bfcb615` | 0.6.2 的 CHANGELOG 段（git-cliff 2.14.2 全量重生成） |
| dup 基线 | **无需新提交**：rebase 后 `--update-baseline` 的产出与 main 上 NYCD-250 那次逐字节相同（见 §2.2） |

`v0.6.2` 指向 `6a05424`，是 PR head 的祖先，所以 CI 的 changelog 门禁走**全文件比对**
（不是 `--check-suffix`），本版段不会被「干净检出里没有 tag」掩盖。

### 1.1 rebase 与 tag 移动

PR 首轮 CI 红在 `native-msvc`（`p2p_tls`），根因是**会话建立预算**的结构缺陷，与发布面无关。
Captain 用 `GITHUB_ACTIONS_TOKEN` 取了 job 日志，定了口径并派线程修：`912b012a`
（`fix(transport): 可靠流回答本会话的打洞探测包（NYCD-250 的 CI 真根因）`）已合入 main，
`native-msvc` 在同一 workflow 上由红转绿。

本分支随后 rebase 到 `912b012a`。rebase 重写了提交 SHA，因此：

- `v0.6.2` 的 tag **必须跟着移到新的版本提交**（`4f7f6a2` → `6a05424`）。不移动的话这个 tag
  在 rebase 后不可达，`changelog.sh` 会按「只枚举 HEAD 可达 tag」把它排除，0.6.2 段会整段消失
  —— 这正是 0.6.1 那次踩过的坑的反面。
- tag 是**还没进 main 的自家 tag**（没有 release 产物、没人依赖它），所以移动是安全的；
  路径是 `git tag -f -a` + `git push --force origin refs/tags/v0.6.2`，注解 tag 的性质保持不变。

## 2. 改动

### 2.1 版本号（单源 `VERSION`）

| 文件 | 改动 |
|---|---|
| `VERSION` | `0.6.1` → `0.6.2` |
| `apps/desktop_ui/pubspec.yaml:19` | `0.6.1+601` → `0.6.2+602` |
| `apps/desktop_ui/lib/src/shell/app_info.dart:12` | `kAppVersion` → `'0.6.2'` |
| `apps/desktop_ui/test/app_shell_test.dart:155-156` | 断言 `v0.6.2`，注释同步 |
| `apps/android/app/build.gradle.kts:14` | 文件头注释里的手写版本（`versionName`/`versionCode` 仍由 `VERSION` 推导） |
| `docs/README.md:18`、`docs/contracts.md:13`、`docs/release.md:26`、`docs/signaling-upgrade.md:152` | 「当前版本」→ 0.6.2 |

`schema_rev` 保持 **30**，`protocol/gen/` 未动。

### 2.2 dup

rebase 后按规程跑 `python tools/ci/dupcheck.py --update-baseline`，产出与 main 上
NYCD-250 那次**逐字节相同**，所以没有新提交：

| 项 | 值 |
|---|---|
| dup tokens | **25104** |
| total tokens | 1677969 |
| cap | **25170**（1.50% × 总 token，高于地板 5700） |
| headroom | **66（YELLOW < 200）** |
| files | 1189 |
| input_digest | `e4198d73099c…` |

- 0.6.2 首次重锚（rebase 前）是 dup 25022 / cap 25129 / headroom 107；差值来自 NYCD-250 那三个提交。
- `rules.toml` 的 `ratio_max=0.03`、`abs_cap_ratio=0.015`、`window_tokens=40`、
  `min_tokens_per_file=120` **一律未动**；`rules_guard` 复跑 PASS（2 文件 / 52 key，
  changed=0 added=0 removed=0）。
- **headroom 66 是 YELLOW**：下一批动代码前先抽公共段，不抬 cap。

### 2.3 CHANGELOG

1. `git tag -a v0.6.2 -m "NYCDesk 0.6.2（versionCode 602）" 6a05424`；
2. `git push origin refs/tags/v0.6.2`；
3. `GIT_CLIFF=… bash tools/release/changelog.sh`（无参数 = 按已有 tag 全量重生成）→
   `已生成 CHANGELOG.md（9 个版本段）`。

0.6.2 段的区间是 `v0.6.1..v0.6.2`，`end` 取 tag 而不是 `HEAD`，所以写 CHANGELOG 的提交
不进自己那一版。rebase 之后区间里多了 main 上的 NYCD-250 两条修复
（`fix(session): 四个会话建立窗口统一由单一预算派生`、`fix(transport): 可靠流回答本会话的打洞探测包`），
这正是 0.6.2 该带的条目。

## 3. 门禁数字（本机串行跑，未并行）

| 检查 | 结果 |
|---|---|
| `python tools/ci/runall.py --gate-lines` | **`GATES 11/11 PASS`** |
| `runall.py --selftest` | **`SELFTEST 57/57 DETECTED -> OK`** |
| `tools/test/ci_encoding_test.py` | `summary: PASS (0 failure)` |
| `tools/test/verify_test.py` | `verify-selftest: 0 failure(s)` |
| `python tools/ci/docs_drift.py` | `0 drift(s)`，37 文件，`VERSION=0.6.2` |
| `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=30, messages=64, errors=42)` |
| `ruff check tools/ci` | `All checks passed!` |
| `bash tools/lint/run_kotlin_lint.sh` | detekt 1.23.8 0 新告警 / ktlint 1.4.1 0 违规 |
| `go vet ./...` + `go test ./... -race -count=1` | 全 `ok` |
| MinGW `ctest --preset common-mingw-debug` | **99/99**（172.85 s） |
| MSVC `bash tools/build/build_win_media.sh` | `/W4 /WX` **0 告警** |
| MSVC `ctest --test-dir build/win_media` | **35/35**（134.98 s） |
| Android `:app:testDebugUnitTest --rerun-tasks --no-daemon` | **1547 用例 / 0 失败 / 3 跳过**（173 个测试类） |
| `flutter analyze` | `No issues found!` |
| `flutter test -j 1` | **887 通过 / 2 跳过**，`All tests passed!` |

`bash tools/ci/changelog_gate.sh`（带 `GIT_CLIFF` 指向本机 2.14.2）：
`changelog.sh --check exit=0` / 「CHANGELOG.md 与 cliff.toml + 提交历史一致」。

不带 `GIT_CLIFF` 时脚本会去 GitHub Releases 下载 2.14.2，本机 HTTPS 断 → 重试到超时；
那不是门禁红，是「本机取不到工具」，本地复跑这道门禁必须显式给 `GIT_CLIFF`。

`runall` 会重写 `reports/stage-b-metrics.md`，已 `git restore`；提交前 `git status --porcelain` 为 0 行。

## 4. 三问

1. **必须 = ？** 「发出去的 0.6.2 能自证身份」：`VERSION`/`versionCode`/pubspec/状态栏四处同值且
   `docs_drift` 为 0；`v0.6.2` tag 在 origin 且指向版本提交；`CHANGELOG.md` 的 0.6.2 段能由
   `cliff.toml` + 提交历史逐字节复现。
2. **客户需要 = ？** 「升级前知道该不该升」。0.6.2 段有 9 条实质条目（间接显示拓扑自证、锁屏安全桌面
   画面与输入、会话通道 TLS 收口、宿主提示条编码、0 活动输出不再请求 `QueryDisplayConfig`、
   以及 NYCD-250 的两条会话建立预算修复），每条带短 sha，能对回 `git log`。
3. **缺了达不到要求 = ？** 版本号不同步 → `docs_drift` 与 Flutter 用例红；tag 后置或不可达 →
   CI 的 changelog 门禁退化成 `--check-suffix`，本版段无人守；dup 不重锚 → 棘轮在 digest 变化后判 stale，
   门禁红在与本轮无关的地方。

## 5. 未完成 / 未验证

- **出包与安装没做**：portable/MSIX/APK、桌面两份安装目录、测试手机都不在本 PR 范围，按 `delivery`
  技能另跑（`-Version "$(cat VERSION)"` 显式传 0.6.2）。
- `docs/release-notes/0.6.2.md`（用户视角「交付要点」）没写：本版没有需要解释的前后对比数字。
- `DOC/STATUS.md` 未改：该文件没有一处写当前版本号（37 文件 0 drift 已证明），§2 的「当前数字」表
  回填证据属于另一批活。
- Capy 自动评审在 PR 上三次都因**组织额度用尽**失败（`No findings were recorded`），本 PR 没有自动评审结论。
- **CI 首轮的 `native-msvc` 红不是发布面**：`p2p_tls` 打洞探测包被可靠流丢弃（`udp_punch_wire.hpp`），
  一端凑不满 ack、四个会话建立窗口又各自写死（20s/9s/15s/20s）—— 由 NYCD-250 / PR #35 根因修掉
  （`912b012a`），不是当时放过了红。
