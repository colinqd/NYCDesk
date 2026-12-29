# NYCD-464 冗余代码/目录/文件清理（逐项验证 + 每项后非全量功能测试）

## Outcome

**完成**：在 `origin/main`（`735b9bf85`，含 #237 死代码清理 + #239 隐私屏）之上逐项清理冗余，共删 **39 个被跟踪文件（3,103,363 B ≈ 2.96 MiB）**、合并 **4 组重复代码块**（Go / C++ / Dart / Linux），并清理主工作区本地 ignored 缓存（约 425 KiB，不入 PR）。dup 门禁从基线 **31139 / 31386（headroom 247）** 降到 **30342 / 31368（headroom 1026，+779）**，input_digest `8d7d68b19748`；`runall` 12/12、`--selftest` 82/82、`gen.py --check` 95 文件、`verify_test` 0 失败、`ruff check tools/ci` 全过。每项清除后均跑了针对受影响面的非全量功能测试（见下逐项记录）。

### 汇总：删 / 留清单

#### 删除（`git rm`，39 文件 / 3,103,363 B）

| # | 项 | 文件数 | 字节 | 判定依据（验证证据） | 清除后非全量功能测试 |
|---|---|---:|---:|---|---|
| 1 | 5 个 `.gitkeep`（`native/common`、`protocol`、`reports`、`server/signaling`、`tests`） | 5 | 5 | 5 个目录均非空（277/13/1025/136/335 个被跟踪文件）；`rg gitkeep` 仅命中 `tools/ci/{rules.toml,rules.lock.json,gatelib.py,dupcheck.py}` 的排除模式/注释，无测试断言其存在 | `python tools/ci/runall.py` → 12/12 PASS；5 目录仍存在 |
| 2 | `DOC/.build_nycdesk/`（3）+ `DOC/.build_store/`（1） | 4 | 402,030 | 旧 DOCX 生成脚本/素材；目标 `DOC/NYCDesk-开发文档-v1.0.docx`、`DOC/NYCDesk-应用商店上架准备清单-v1.0.docx` 已不存在（`git ls-files DOC \| grep docx` 空）；全仓 `rg build_nycdesk\|build_store\|开发文档-v1.0\|应用商店上架` 零命中 | `python tools/ci/docs_drift.py` → 0 drift（17 文件）；`python tools/ci/status_probe.py` rc=0 |
| 3 | `tests/hil/longrun/sample.log.sample` | 1 | 50,526 | 唯一消费者 `tools/hil/longrun_summary.py` 已在 NYCD-461 删除（其解析的 `ladder_switch`/`flags` 事件已无生产者）；全仓 `rg sample.log.sample` 仅剩 NYCD-461 报告与历史日志 `stage-c-scripts.log`；`tests/hil/longrun/` 随之空目录 | `python tools/ci/runall.py` → 12/12 PASS |
| 4 | `tools/hil/gcad0_metrics.sh` | 1 | 3,085 | NYCD-461 删除其唯一调用者 `gcad0_local_accept.sh`（已退役 G-CAD-0 流程）；全仓 `rg gcad0_metrics` 仅剩 `coord/status.md` 历史记录与 NYCD-461 报告；`coord/verify_evidence.py` 直接读 `metrics.tsv`+BMP，不依赖该脚本 | `python coord/verify_evidence.py` → `VERDICT: PASS (evidence recomputes)`；`runall` 12/12 PASS |
| 5 | `tests/qa/`（`pending/qa_test.go.pending` + `software-qa-engineer/{check_reply_fields.py,stage_b_fix_qa.cpp,ws_e2e.sh}`） | 4 | 64,518 | `qa_test.go.pending` 自述「本目录是 QA 临时目录（验证后删除）」；其套件已集成并演进为 `server/signaling/test/qa/qa_test.go`（14 个测试函数）；其余 3 个是 2026-11-23 Stage B QA 自用脚本，全仓零引用；同步从 `tools/ci/affected.json` 的 `gates.selftest` 输入移除失效前缀 `tests/qa/` | `python tools/test/verify_test.py` → 0 failure；`runall` 12/12 PASS |
| 6 | `reports/evidence/g4a/win-desktop/` 同内容截图 15 张 | 15 | 2,449,183 | 三组 sha256 逐字节相同：`script-02-filled.png` 组 8 张（`900b63bfd82b…`）留首张删 7；`auto-00-launch.png` 组 5 张（`87ea222b6292…`，`visual_autoconnect.py` 生成）留 `auto-00-launch.png` 删 4；`auto-06..10.png` 组 5 张（`2e0d34795217…`）留 `coord/status.md` 点名的 `auto-10.png` 删 4。全仓 `rg` 对被删文件名零命中 | `docs_drift` 0 drift；`status_probe` rc=0；`runall` 12/12 PASS |
| 7 | `renders/NYCD-172/controlled-back-direct.png` | 1 | 100,891 | 与 `controlled-direct.png` sha256 相同（`28290327fbd2…`）；`rg controlled-back-direct` 全仓零命中；`renders/` 其余文件被 Captain Drive 报告引用（COL-241/249/254/265、NYCD-127/168/172），故只删重复副本 | `docs_drift` 0 drift；`runall` 12/12 PASS |
| 8 | `reports/evidence/p1-longrun/{p2-b5-30min,p2-b3-smoke}/` | 8 | 33,125 | 与 `reports/evidence/p2-b5-longrun/20261124/`、`p2-b3-metrics/20261124/` 的 4 个文件（client.out/host.out/metrics.json/samples.csv）逐文件 sha256 相同；`rg p1-longrun/p2-b5-30min\|p1-longrun/p2-b3-smoke` 零命中；保留 `p2-*` 归档副本（`coord/status.md` 引用其路径） | `docs_drift` 0 drift；`runall` 12/12 PASS |

#### 重复代码合并（dup 门禁，4 组）

| # | 块 | 原 tokens | 处理 | 清除后非全量功能测试 |
|---|---|---:|---|---|
| 9 | `server/signaling/internal/app/conncap_test.go` ↔ `w16_test.go` | 103 | 抽 `healthz_test_helper_test.go` 的 `waitHookAndFetchHealthz`（等 hook 就绪 + GET /healthz + 状态码/JSON 断言）；两处调用并删未用 import | `go vet ./...` 通过；`go test ./internal/app/ -race -count=1 -v -run 'TestMaxConnsRejectsExcessConnectionAndKeepsHookUsable\|TestHookAddrServesHealthz'` → 两条用例名均出现且 PASS；全量 `go test ./... -race -count=1` 全包 ok（含 `test/qa` 38.2s） |
| 10 | `tests/native/tls_fallback_e2e_test.cpp` ↔ `tls_legacy_e2e_test.cpp` | 89 | `tls_e2e_support.hpp` 新增 `Session` + `StartSession`（关缓冲 + 解析参数 + 打印 usage + 拨号）；两 main 只保留各自断言 | `bash tools/build/build_win_media.sh` → 335 目标零告警（MSVC `/W4 /WX`）；`tls_legacy_e2e_test --host 127.0.0.1 --port 1 --pin 00… --expect-dial-fail` → `dial_status=Timeout`、全部断言通过 rc=0；两二进制无参 → usage rc=2；fallback 错期望 → 断言失败 rc=1（预期） |
| 11 | `apps/desktop_ui/test/session_reconnect_page_test.dart` ↔ `session_reconnect_test.dart` | 75（+68 残留） | `pairing_fakes.dart` 新增 `ReconnectPairingGateway.connectThen` / `.pendingReconnect`；三处挂起用例 + 同步抛错用例改用工厂 | `flutter analyze` → No issues found；`flutter test -j 1 test/session_reconnect_page_test.dart test/session_reconnect_test.dart` → 14 passed |
| 12 | `native/linux_media/device_identity_linux.cpp` ↔ `tls_openssl.cpp` | 81 | `openssl_internal.hpp` 新增 `EnforceOwnerOnly0600(path, info, label, error)`（0600 或 chmod 收窄，文案按 label 保持原样）；两处调用 | WSL Ubuntu-22.04 `NYCDESK_SRC=$PWD NYCDESK_BUILD_DIR=/tmp/nycdesk-linux-media-tls bash native/linux_media/container/run-tls-ci.sh` → 4/4 tests passed、16 用例 0 失败、`TLS-CASES 9/9 required cases present -> PASS`、`TLS-LANE-OK` |

#### 本地 ignored 缓存（只删本地，不入 PR）

| 路径 | 大小 | 验证 | 清除后检查 |
|---|---:|---|---|
| `D:/MyProg/NYCDesk/.ruff_cache` | 10K | `git check-ignore -v` 命中 `.gitignore:15`；内容仅 ruff 缓存 | 删前/删后 `git -C D:/MyProg/NYCDesk status --short` 均为用户 2 个在制改动（` M coord/status.md`、` M tools/hil/android_input_probe.ps1`），`git diff --stat` 均为 `2 files changed, 2 insertions(+), 2 deletions(-)`；`runall` 12/12 PASS |
| `D:/MyProg/NYCDesk/.workbuddy` | 36K | 命中 `.gitignore:85`；仅 2026-11-26/27 旧「每日签到自动化」memory 笔记（NYCD-386 已删其 4 个被跟踪文档） | 同上 |
| `D:/MyProg/NYCDesk/DOC/visual-acceptance/.selftest` | 12K | 命中 `.gitignore` 的 `DOC/visual-acceptance/**/*.png`；仅 `fake-shot.png`/`toolbar-zoom.png` 自测假图 | 同上 |
| `D:/MyProg/NYCDesk/apps/desktop_ui/.idea` | 11K | 命中 `apps/desktop_ui/.gitignore:19`；IDE 本地文件 | 同上 |
| `D:/MyProg/NYCDesk/protocol/codegen/__pycache__`、`tools/ci/__pycache__` | 204K + 152K | 命中 `.gitignore` 的 `__pycache__/` | 同上 |
| 本 worktree `tools/ci/__pycache__` | — | 同上 | 同上 |

#### 保留（逐条理由）

| 路径 / 块 | 保留理由 |
|---|---|
| `reports/evidence` 内其余同内容小日志（50B×12、61B×7、48B×8、53B×7 等，合计 extra ≈ 15 KB） | 同一轮证据的逐步/逐用例日志，文件名承载步骤语义（如 `point0..3.client.out.log`、`key/point/trace.host.err.log`）；删除会破坏证据完整性，收益可忽略 |
| `reports/evidence/realdevice/20261127/screen-loss/{before,before2}/` 两对同内容 PNG | 文件名承载时间点语义（`02-after-resume` vs `03-after-10s` / `02b-after-resume2s`）；字节相同正是「10 秒/2 秒后画面仍未恢复」的证据，删任一张都会丢掉时间维度 |
| `reports/evidence/g4a/window-mode/` 4 张同内容 PNG（extra 32,703 B） | `inspect_window.py` 按窗口状态逐步抓图（hidden-no-window / normal-minimized / normal-restored / normal-visible），`docs/desktop-ffi-v1.md:1097` 引用该目录；32 KB 收益不抵步骤语义 |
| `DOC/visual-acceptance/` 内 3 组同内容小日志（53B×7、114B×2、25B×3，extra 688 B） | 逐轮/逐模式日志（V-D-01..06、click-actual/fill/fit）；目录被 Captain Drive 报告 NYCD-20/126/131 引用，保留历史验收证据 |
| `renders/`（除 NYCD-172 重复副本外） | 被 Captain Drive 报告引用（COL-241/249/254/265、NYCD-127/168/172 等）；仓库内零引用不等于无引用 |
| `apps/android` ↔ `apps/android_server` 的 launcher 图标与 `gradle-wrapper.{jar,sh,bat}` | 两个独立 App / 两个独立 Gradle 工程各自需要自己的资源与 wrapper，不是冗余 |
| `apps/android/app/src/main/assets/endpoint.manifest.json`、`apps/desktop_ui/assets/manifest/endpoint.manifest.json` ↔ `pki/manifest.json` | 随包内置副本；`BundledManifestTest.kt:83-86` 与 `bundled_manifest_test.dart:55-57` 逐字节断言 asset == `pki/manifest.json` |
| `apps/desktop_ui/test/support/manifest_pub.pem` ↔ `pki/manifest-pub.pem` | 测试夹具；`bundled_manifest_test.dart:46-49` 断言夹具与 `pki/manifest-pub.pem` 相同 |
| `CHANGELOG.md`、`docs/release-notes/{0.5.4,0.5.5,0.6.0}.md` | `tools/ci/changelog_gate.sh` / `tools/release/changelog.sh` 硬依赖（NYCD-386 已实测删掉即红） |
| `DOC/plan/NYCDesk-实机验收清单-2026-12-15.md` | `packaging/windows/build-portable.ps1` 打进 portable 包为 `docs/DEVICE-ACCEPTANCE.md`，`verify-portable-lifecycle.ps1` 硬依赖 |
| `DOC/STATUS.md`、`docs/*.md`、`reports/NYCD-*.md`、`coord/`、`pki/deploy/signaling-ca.pem`、`reports/assets/` | 当前状态/文档索引/历史报告/历史板/交付物料；`reports/assets/NYCD-173-icon-preview.png` 是 `tools/icons/make_icons.py` 默认预览输出 |
| 主工作区 ignored 图像：`DOC/visual-acceptance/{band-diag,results-*}/`（≈75 MB）、`reports/evidence/p1-hil/capture/`（16 MB） | 可再生的本地验收图像，但属本地独有证据（未入库）；按「清理成本不对称时一律不清理并记录」保留 |
| dup 其余块：`DebugGestureProbe.kt` debug↔release `attach` 签名（123）、`socket_linux.cpp`↔`socket_win.cpp`（84+81）、`locked_input_router.hpp`↔`input_xtest.hpp`（75）、`FileSenderTest.kt`↔`FileTransferControllerTest.kt`（74）、`client/main.cpp`↔`client_runner.cpp`（72）、`host/main.cpp`↔`viewport_ack_truth_test.cpp`（72）、`upgradehttp_internal_test.go`↔`w16_test.go`（70）、`tls_openssl.cpp`↔`tls_schannel_server.cpp`（65）、`device_identity_linux.cpp`↔`tls_openssl.cpp`（54） | 分别是：debug/release 源集 API 契约（Kotlin override 必须重写签名）；平台 socket 差异（抽公共段仍 >40 token 窗口且需暴露平台类型，核心网络代码风险大于收益）；`InputBackend` override 声明；import/include 块（语言要求逐 TU 重复）；`package app` 白盒测试 vs `package app_test` 外部测试（harness 反向 import app，不能共享）；平台各自身份类型（仅尾部样板相同）；抽 helper 后剩余的 stat/错误文案骨架 |

### 门禁数字（最终树，head=`13786c733` 之上）

- `python tools/ci/runall.py`：**12/12 PASS**
  - dup：`ratio=0.01451 threshold=0.03 files=1468 tokens=30342/2091168 cap=31368(ratio) headroom=1026 blocks=10`（ratchet ok；基线 31139/31386 headroom 247 → **dup −797、headroom +779**；已 `--update-baseline` 并重签 `rules.lock.json`，input_digest `8d7d68b19748`）
  - boundary：`files=251 violations=0`；`native/win_media 16742/16750（余 8）`、`native/linux_media 8313/15100（余 6787，−2 行）`、`apps/android/app/src/main 18464/18520（余 56）`
  - 其余：common_sync `common=101 win=102 excluded=4 missing=0 stale=0`；contract `checks=31 files=94 schema_rev=37`；semantic `pairs=44 drifts=0`；scancode `102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 21 常量 + 97 字符`；secret `files=1600 leaks=0`；trustpin `files=873 violations=0`；authgate `files=1705 declarations=49 allowlisted=49 unlisted=0 stale=0 evidence=16/16`；metrics `reuse=0.7422 dup=0.01451 platform_loc=43519`；rules_guard `files=6 keys=116 changed=0 added=0 removed=0`；docs_drift `files=17 drifts=0`
- `python tools/ci/runall.py --selftest`：**82/82 DETECTED -> OK**（rc=0）
- `python protocol/codegen/gen.py --check`：`95 file(s) up to date (schema_rev=37, messages=83, errors=53)`
- `python tools/test/verify_test.py`：`SUMMARY failures=0 platform=win32`（`verify-selftest: 0 failure(s)`）
- `ruff check tools/ci`：All checks passed
- `python coord/verify_evidence.py`：`VERDICT: PASS (evidence recomputes)`
- 非全量功能测试：Go（`go vet ./...` + 定向 2 用例 + 全量 `go test ./... -race -count=1` 全包 ok；rebase 后定向重跑 PASS）；C++（win_media MSVC `/W4 /WX` 335 目标零告警 + TLS e2e 两二进制实跑）；Dart（`flutter analyze` 0 issue + 重连两测试文件 14 passed，`-j 1`）；Linux（WSL Ubuntu-22.04 linux-media TLS 车道 4/4 tests、16 用例 0 失败、TLS-CASES 9/9 PASS、TLS-LANE-OK）

### 合入 integration #241（NYCD-463）后的复验（merge `620d1ba7b`）

`origin/integration` 在 PR #242 开出后合入 #241（`17aaa5ade`，隐私屏第一批，schema_rev 38），本分支 `git merge origin/integration`：
- 冲突 3 个生成物（`reports/stage-b-metrics.md`、`tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json`）：先取 integration 版，再按流程重生成——`dupcheck.py --update-baseline` → `rules_guard.py --update-lock --why "NYCD-464 冗余清理（合入 integration #241 后）…"` → `runall.py` 重生成 metrics 报告。
- 复验数字（含 #241 的树）：`runall` **12/12 PASS**；dup **30342 / 2098022，cap 31470，headroom 1128**（input `bbf0234fc303`）；boundary `win_media 16336/16750（余 414）`、`linux_media 8313/15100`、`android 18464/18520`；contract `schema_rev=38`；secret 1604/0；trustpin 877/0；authgate 1709；metrics reuse 0.7444 platform_loc 43113；docs_drift 17/0。
- 合入后复跑：`flutter analyze` 0 issue + 重连两测试 14 passed（`-j 1`）；win_media MSVC 重建零告警 + `tls_legacy_e2e_test --expect-dial-fail` rc=0 / `tls_fallback_e2e_test` 无参 rc=2；Go `go vet` + 定向 2 用例 PASS。
- 注：PR #242 在旧 head `16d582f94` 上跑过一轮全量 CI 全绿；merge `620d1ba7b` 因用户重启电脑暂未 push，重启后 push 并盯新一轮 CI。

### 未验证 / 备注

- 按用户「每次清除后非全量功能测试」口径，未跑全量 `flutter test` / 全量 ctest / Android 单测（本轮未改 Android 代码与 Flutter 产品代码，只改 Dart 测试夹具与测试文件；Dart 受影响面已跑 analyze + 定向 14 用例）。
- `native/linux_media/container/run-ci.sh`（transport 车道）未跑：本轮未改 `socket_linux.cpp` / `net_bsd.*`；Linux 改动只在 TLS 车道编译的 `tls_openssl.cpp` / `device_identity_linux.cpp` / `openssl_internal.hpp`，已由 `run-tls-ci.sh` 覆盖。
- 全量 Go 测试在 rebase 前（旧 main `6fde73054`）跑过一次全包 ok；rebase 到 `735b9bf85` 后 `server/signaling` 源码与那次逐字节相同（#239 未改该目录），并重跑了 `go vet` + 定向 2 用例 PASS。
- 主工作区 `D:/MyProg/NYCDesk` 的 2 个用户在制改动（`coord/status.md`、`tools/hil/android_input_probe.ps1`）全程未碰；删本地缓存前后 `git status --short` 与 `git diff --stat` 完全一致。
- 临时目录 `D:/tmp/nyredundant/` 已清理。

## PR

- https://github.com/colinqd/NYCDesk/pull/242 （base=`integration`；分支 `chore/nycd-464-redundant-cleanup`，基于 `origin/main` `735b9bf85`；代码/基线提交 `13786c733`，报告提交 `ebcee6cb2` 之后追加本行）

## Needs

- 无阻塞。合并链由 Captain 走（PR base=integration）。

## Cost

- 2026-12-29 13:30 → 15:10（+08，含设备死机重连等待约 9 分钟）。主要耗时：runall 多次 36–48s、Go 全量 `-race` 62s、win_media 构建 90s+38s、flutter analyze+定向测试 55s、WSL TLS 车道 34s。

## Lesson

- 删证据/文档前先查「目录级引用」与 Captain Drive 报告：`renders/` 在仓库内零引用，但被 Drive 报告（COL-241/249/254/265、NYCD-127/168/172）点名，不能整目录删；`DOC/visual-acceptance` 同理（NYCD-20/126/131）。
- 删 `tests/qa/` 这类「零引用目录」时，`tools/ci/affected.json` 里可能还留着它的输入前缀（`gates.selftest`），要同步移除并跑 `verify_test.py`。
- 合并重复块要按「跨文件」口径看：把工厂抽到同一文件后，同文件内两段相同代码不计 dup，但跨文件残留（如 `session_reconnect_test.dart` 的第三处）会立刻以新 match 冒出来，需一次收干净。
- 设备死机重连后先核对 `git status`/`git log` 再继续；rebase 到新 main 时 `reports/stage-b-metrics.md`（runall 生成物）会逐提交冲突，统一取上游版本、最后跑一次 runall 重生成即可。
