# COL-247 追加：Kotlin lint 红（PR #1 的 `Kotlin detekt + ktlint`）

分支 `fix/col-247-lint`（基线 = PR head `abe6c316`）｜只动 Kotlin 与 CI 触发器，未 push。
起因：PR colinqd/NYCDesk#1 的 lint job 红，最初被归因到 COL-247 新加的 `LaunchOrientationTest.kt`。

## 1. 事实：新文件没有被告警

`bash tools/lint/run_kotlin_lint.sh`（detekt 1.23.8 + ktlint 1.4.1，pin 未动）在同一棵树上报的是 3 条**既有代码**：

```
.../MainActivity.kt:4522:13         This condition is too complex (5). ... '4' [ComplexCondition]
.../net/CursorChannel.kt:29:7       Class 'CursorChannel' with '11' functions detected. ... '11' [TooManyFunctions]
.../net/PunchLoopTest.kt:39:28      The function peerAnswers(...) has too many parameters. ... '6'. [LongParameterList]

Analysis failed with 3 weighted issues.
== ktlint 1.4.1（历史豁免见 .editorconfig，其余规则 0 违规）
```

`LaunchOrientationTest.kt` / `OrientationStateTest.kt` 一条都没有。

## 2. 根因

`.github/workflows/lint.yml` 的触发原先只有 `on: pull_request`。这个仓库此前一直**直推 main**，
所以 detekt/klint 从来没在 main 上跑过：三条基线条目随着代码改动（`rect.height` 换成局部 `height`、
`onFallback` 新增、`peerAnswers` 加参数）**ID 失效**而没人发现，第一个 PR 跑 lint 时才一起露头。

「只在 PR 上跑」= 直推路径上没有这道闸。修触发器比修这三条更重要。

## 3. 改了什么

| 文件:位置 | 改动 |
|---|---|
| `MainActivity.kt`（相机小窗 `placeCameraPanel`） | 五个「布局没变就返回」的条件收成 `samePanelLayout(params, rect, height, top)`：条件本身就是一个判据 |
| `net/CursorChannel.kt`（原 `onFallback`/`setCursorBaked`） | 并成一个 `setCursorBaked(baked: Boolean, lastSeq: Long = -1L)`：两个 wire 消息（`session.start.cursor_baked` / `session.cursor_fallback`）是同一次状态转移，合进一个锁里反而不会被一条 cursor 插队。调用点 3 处（MainActivity ×1、CursorChannelTest ×2） |
| `net/PunchLoopTest.kt` | `peerAnswers` 的 9 个具名参数收成 `Reply` 值对象 + 默认值；8 个调用点只改形状，断言未动 |
| `.github/workflows/lint.yml` | `on:` 加 `push: branches: [main]` |
| `docs/ci.md §9.1` | 纠正 `curl: (23)` 的归因（见 §5） |

试过但**回滚**的方案：删 `CursorChannel.enabled`（它是 `!cursorBaked` 的派生读数）。detekt 的
TooManyFunctions 不数表达式 getter，删了函数数仍是 11 —— 说明这个方向本身错，已原样还原，
6 条用例断言与公开读数都没动。

## 4. 验证

| 项 | 结果 |
|---|---|
| `bash tools/lint/run_kotlin_lint.sh` | **3 条 → 0 条**（detekt 无输出、ktlint 0 违规，脚本 exit 0） |
| `./gradlew :app:testDebugUnitTest --rerun-tasks --offline` | **1406 通过 / 0 失败 / 3 跳过**（与改前同数，重构保持行为） |
| 四个被改动的测试类单独跑（`--tests "*LaunchOrientationTest" --tests "*OrientationStateTest" --tests "*PunchLoopTest" --tests "*CursorChannelTest"`） | BUILD SUCCESSFUL —— 我的 4 条新用例不依赖执行顺序/时间（两个文件里没有 `Thread`/`sleep`/`Timer`/`@Before`/静态状态，`LaunchOrientationTest` 只读一个文件） |
| `python tools/ci/runall.py` | **11/11 PASS**；dup `ratio=0.014767`、`22784/1542886`、cap 23143、**headroom 359**、digest `a30f6c554e85`（`ratchet[stale]`，合并时 `--update-baseline` 重签）；boundary `apps/android/app/src/main` **14465/15100** |
| `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` | `workflow OK: 8 jobs, 20 steps`（lint.yml 不进 steps.json，触发器改动不影响这条） |
| `python -m ruff check tools/ci` | All checks passed |

## 5. 附带发现：`run_kotlin_lint.sh` 在本机 `curl: (23)` 的真因

不是磁盘：本机的 shell 设了 `MSYS_NO_PATHCONV=1` 与 `MSYS2_ARG_CONV_EXCL=*`，脚本里
`curl -fsSL -o "$jar"` 拿到的是 `/c/Users/...`，原生 curl 会照字面写到 `C:\c\Users\...` → 写失败。
不动 pin 的绕法（实测可用）：`NYCDESK_LINT_CACHE="C:/Users/<name>/.cache/nycdesk-lint" bash tools/lint/run_kotlin_lint.sh`。
根治是在脚本那一行 `-o` 上套一层 `to_native_path`（脚本归 COL-237，本轮未改，只写进 `docs/ci.md`）。
