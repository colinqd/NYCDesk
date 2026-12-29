# NYCD-461 死代码清理 + build-portable SHA256SUMS 行尾修复

## Outcome

**完成**：删掉 1 个零引用 Dart typedef 与 7 个零引用/坏掉/被取代脚本；`packaging/windows/build-portable.ps1` 的 `SHA256SUMS.txt` 改为统一 LF（含末行）并加字节自检与 `-SelfTestSums` 自检；刷新 dup 基线并重签 `rules.lock.json`。本地门禁全绿（runall 12/12、selftest 82/82、gen --check、flutter analyze 0、ruff、Kotlin lint）。

### 删 / 留清单（逐条一句话理由）

#### 删除（`git rm`，全仓 `rg` 零引用）

| 路径 | 三问结论 / 删除理由 |
|---|---|
| `apps/desktop_ui/lib/native/ffi.dart:490-491` `InputCallbackNative` | 全仓仅定义处 1 次命中；`flutter analyze` 0 issue。 |
| `apps/android/verify-release-signing.sh` | 零引用；NYCD-163 一次性验签脚本，硬编码 `versionCode='400'`/`versionName='0.4.0'`（VERSION=0.6.2，versionCode 由 semver 推导为 602）与 `D:/CapyData/keys/keystore.properties`，已过时且非任何操作入口。 |
| `apps/android_server/scripts/build_native.sh` | 零引用；Gradle `:app:buildGoBinaries`（`preBuild` 依赖）是同一组 4 个 Go 二进制/两套 ABI 的真实构建入口（且注入 `-X main.version`），此脚本只是排障重复入口。 |
| `tools/test/longrun_rss_selftest.ps1` | 零引用、无 CI/文档引用；非操作入口（删前实跑 10/10 PASS；`longrun_rss.ps1` 本身保留，被 `longrun-video.ps1`/`longrun_matrix.ps1` 使用）。 |
| `tools/hil/gcad0_local_accept.sh` | 坏掉：向 `win_capture_probe.exe` 传 `--wake`，该开关已在 843ff26d4（2026-11-30）删除；实测 `win_capture_probe.exe --selftest --wake` → `未知或不完整的参数：--wake`，rc=1。 |
| `tools/hil/longrun_summary.py` | 被取代/过时：解析的 C3 NDJSON 事件（`ladder_switch`/`flags`）当前代码已不再产出（`rg ladder_switch native` 零命中），字段文档 `tests/hil/longrun/{README,log_schema}.md` 已在 NYCD-386 删除；现行长稳由 `longrun-video.ps1`/`longrun_matrix.ps1` + `longrun_rss.ps1` 覆盖。 |
| `tools/test/smoke-signaling-tls.sh` | 被取代：薄壳 `exec bash smoke-signaling.sh --tls`，`smoke-signaling.sh` 自身用法已写明 `--tls`，零引用。 |
| `tools/test/e2e/relay-dual-e2e.sh` | 坏掉：实跑 rc=1，场景 1a 期望 `session_link=relay`，但客户端 `configure_udp_punch()` 先于中继执行（`native/client/main.cpp:1584`、`client_runner.cpp:1898`），同机 LAN 打洞成功走 `p2p_path=udp_punched` / `session_link=udp`，`--via-relay` 不再强制中继。 |

#### 保留（逐条理由）

| 路径 | 保留理由 |
|---|---|
| `native/unlock_service/scripts/uninstall-service.cmd` | 解锁服务卸载的唯一脚本入口（与产品代码引用的 `install-service.cmd` 成对；README 登记 `scripts/*.cmd` 为管理员安装/卸载入口）。 |
| `packaging/linux/nycdesk-stun.service` | STUN 响应器（`server/signaling/cmd/stun` 存在，`-addr` 匹配）的唯一 Linux systemd 部署模板。 |
| `tools/deploy/aws-ubuntu22/test-connect-string.sh` | `install-signaling.sh` 连接串/二维码输出的唯一回归测试，实跑 14/14 PASS。 |
| `tools/diag/find_input_injectors.ps1` | 只读枚举本机可注入输入进程/构建物的唯一诊断脚本（不注入、不改系统），实跑 rc=0。 |
| `tools/hil/power_request_check.ps1` | G-Screen-0「会话期间阻止睡眠」的唯一客观取证脚本（解析 `powercfg /requests`），`-SelfTest` 6/6 PASS。 |
| `tools/test/e2e/parent-pid-linux-e2e.sh` | Linux 真投递 e2e（Xvfb+XTest 验父进程消失后目标窗口收到 KeyRelease）；引用的 `x11_key_sink.c`、host/client 旗标与日志串均在现行代码中（Windows 上不可运行，未实跑）。 |
| `tools/test/e2e/video_bitrate_cap_e2e.sh` | 码率硬上限端到端人工 runbook，实跑 PASS（15 个窗口全部 ≤ 9200 kbps）。 |
| `tools/test/wsl-linux-check.sh` | Linux/WSL 手工验收 runbook（A 信令 / B linux_media 调现行 `run-ci.sh` / C 跨平台）；语法与依赖路径核对通过，缺 `build/aws` 产物时如实 SKIP。 |
| `tools/test/matrix/loopback.sh` | `peer --both` 自连回环人工 runbook，实跑 PASS（rc=0，`handshake ok`）。 |
| `tools/test/matrix/run_matrix.ps1` | w-w 矩阵人工 runbook（`docs/release.md:289`、`rules.toml` authgate allow 引用），实跑 `-Direction w-w` ALL PASS（connect/video/reconnect/clean_exit 4 段）。 |

### CRLF 修复证据（`packaging/windows/build-portable.ps1`）

- **根因**：`Set-Content -Value ($sums -join "`n")` 行间 LF、末行被 Windows 补 CRLF；`sha256sum -c` 把末行 `\r` 当文件名一部分。
- **修**：新增 `Write-Sha256SumsFile`，用 `[System.IO.File]::WriteAllText(..., ASCII)` 写 `($Lines -join "`n") + "`n"`，并读回字节断言无 `\r` 且以 `\n` 结尾；加 `-SelfTestSums` 自检（临时目录造 3 个文件 → 同一写盘函数 → `sha256sum -c`）。
- **红（旧逻辑复现，`D:/tmp/nydeadcode/red`）**：`od -c` 末行 `...tools.zip \r \n`；`sha256sum -c SHA256SUMS.txt` → 前两行 OK、末行 `'nycdesk-0.6.3-win-x64-tools.zip'$'\r': No such file or directory`，rc=1。
- **绿（`-SelfTestSums`）**：`powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1 -SelfTestSums` → 3 行 `: OK`，`PASS: SHA256SUMS 自检 3/3 OK（全 LF）`，rc=0；临时目录已自清。
- **端到端（真实打包路径）**：`build-portable.ps1 -Version 0.6.2 -OutDir D:/tmp/nydeadcode/portable-out`（本 worktree 无桌面壳、无 py7zr，走 legacy CLI-only，2 产物）→ `SHA256SUMS.txt` 末字节 `\n`、无 `\r`；`sha256sum -c` 2/2 OK，rc=0。

### 门禁数字（本 worktree，head=74cb7556f）

- `python tools/ci/runall.py`：**12/12 PASS**
  - dup：`ratio=0.014839 threshold=0.03 files=1465 tokens=30926/2084165 cap=31262 headroom=336 blocks=10 input_digest=9910c7d9a248`（ratchet ok；已 `--update-baseline` 并重签 `rules.lock.json`）
  - boundary：`files=251 violations=0`；`native/win_media 16742/16750（余 8）`、`native/linux_media 8315/15100（余 6785）`、`apps/android/app/src/main 18464/18520（余 56）`
  - 其余：common_sync `common=101 win=102 excluded=4 missing=0 stale=0`；contract `checks=31 files=94 schema_rev=37`；semantic `pairs=44 drifts=0`；scancode PASS；secret `files=1596 leaks=0`；trustpin `files=872 violations=0`；authgate `files=1704 declarations=49 allowlisted=49 unlisted=0 stale=0 evidence=16/16`；metrics `reuse=0.7413 dup=0.014839 platform_loc=43521`；rules_guard `files=6 keys=116 changed=0 added=0 removed=0`；docs_drift `files=17 drifts=0`。
- `python tools/ci/runall.py --selftest`：**82/82 DETECTED → OK**（rc=0）。
- `python protocol/codegen/gen.py --check`：`95 file(s) up to date (schema_rev=37, messages=83, errors=53)`。
- `cd apps/desktop_ui && flutter analyze`：`No issues found!`（rc=0）。
- `ruff check tools/ci`：All checks passed；`bash tools/lint/run_kotlin_lint.sh`：0 新告警（detekt baseline 218 = 棘轮 218）。
- 辅助验证：`bash tools/build/build_win_media.sh` 零告警（用于跑脚本）；`loopback.sh` PASS；`run_matrix.ps1 -Direction w-w` ALL PASS；`video_bitrate_cap_e2e.sh` PASS；`test-connect-string.sh` 14/14 PASS；`power_request_check.ps1 -SelfTest` 6/6 PASS；`find_input_injectors.ps1` rc=0；`relay-dual-e2e.sh` rc=1（删除依据）；`win_capture_probe.exe --selftest --wake` rc=1（删除依据）。

### 未验证 / 备注

- `tools/test/e2e/parent-pid-linux-e2e.sh` 与 `tools/test/wsl-linux-check.sh` 只能在 Linux/WSL 跑，本机（Windows）未实跑；已核对语法、引用文件与 host/client 旗标/日志串。
- `build-portable.ps1` 完整桌面打包（`-RequireDesktop` + py7zr 三产物）未在本 worktree 重跑（无桌面构建产物、无 py7zr）；已跑真实脚本的 legacy 路径与 `-SelfTestSums` 三行自检。
- 删 `tools/hil/gcad0_local_accept.sh` 后 `tools/hil/gcad0_metrics.sh` 变为零引用（原仅被它调用，同属已退役 G-CAD-0 流程）；删 `tools/hil/longrun_summary.py` 后 `tests/hil/longrun/sample.log.sample` 变为零引用。两者不在任务清单内未动，建议下一批处理。
- Capy 自动评审因组织额度用尽未跑（`This organization is out of credits`），已按 `review-pr` skill 自审并在 PR 回帖。
- 临时目录 `D:/tmp/nydeadcode/` 已清理；worktree 保留待评审/合并（分支 `chore/nycd-461-deadcode-sums-lf` 已推送）。

## PR

- https://github.com/colinqd/NYCDesk/pull/237 （base=`integration`；代码提交 `74cb7556f565b3c896a6b2ccd2183fd6420a7f87`，本报告随后的提交追加到同一 PR）

## Needs

- 无阻塞。合并链由 Captain 走（PR base=integration，不触发 CI）。

## Cost

- 2026-12-29 10:37 → 11:05（+08）。win_media 构建 61s；runall 两次 57s+46s；selftest 23s；flutter analyze 46s；Kotlin lint 22s；脚本实测（loopback 10s、run_matrix 41s、bitrate 27s、relay-dual 41s、connect-string 7s）。

## Lesson

- `Set-Content -Value ($lines -join "`n")` 在 Windows 上必然给末行补 CRLF（行间 LF、末行 CRLF），`sha256sum -c` 只对末行报 `No such file`；写校验清单要用 `[System.IO.File]::WriteAllText` 显式控制字节。
- 删脚本前先实跑：`relay-dual-e2e.sh` 因后来加入的 UDP 打洞优先于中继而失效（`--via-relay` 不再强制中继），`gcad0_local_accept.sh` 因探针删掉 `--wake` 而失效——两者只看引用数看不出来。
- 删文件会同时改变 dup 的 `total_tokens`/`cap`/`input_digest`，需按仓库约定 `--update-baseline` + `rules_guard --update-lock --why` 重签，否则 ratchet 停在 stale。
