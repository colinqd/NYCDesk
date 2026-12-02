# NYCD-104 合并 + COL-118 夹具抽取：验收证据（2026-12-02）

> 测量对象：`main @ 71482b5d`（`f16a049d` 合入 NYCD-104 之后再把 `fix/host-viewport-ack-truth` 合入）。
> 全部数字都来自本目录下的原始输出文件，不是从 STATUS 里抄的。

## 1. 一句话结论

两条被归档的线程都已落地并合入 `main`：**NYCD-104（手势三层流畅性）解完 merge 冲突并通过全部验证**，
**NYCD-105/COL-118（测试夹具抽取）合入且 dup 余量 686 → 808（+122）**；但 COL-118 的 `≥1200` 目标
**没有达到**——剩下的重复是 include/import 头与断言样板（见 §4），要再压 392 token 只能靠损害可读性的抽法。

## 2. 交付与任务书对照

| 任务书要求 | 实际交付 | 判定 |
|---|---|---|
| NYCD-104 的 merge 冲突按 NYCD-105 语义解 | `MainActivity.kt` 取并集（去掉已删除的 `ViewportReporter`）；`host_runner.cpp` 保留 main 的 `sent`/`plan_landed` 口径并把 104 的 `viewport_refresh_pending`/`PlanNeedsReconfigure` 接到 `sent` 上；`reports/stage-b-metrics.md` 由 `metrics.py` 重跑而非手改 | ✅ |
| git 认不出来的冲突也要收口 | 两条线各自实现了 `ViewportReportGate`（同包同名类）。合并后只留 `view/ViewportReport.kt` 一份实现，删掉 104 的 rename 版本与 main 留下的旧 300ms 防抖器 `view/ViewportReporter.kt`；`ViewportCropTest` 里重复的 gate 用例收敛到 `ViewportReportTest`（判据不降） | ✅ |
| MinGW ctest 全绿 | `61/61` | ✅ |
| Android 单测 | `53` 个套件 / `608` 用例 / 0 失败 / 0 跳过 | ✅ |
| Flutter | `flutter analyze` No issues；`flutter test -j 1` `548` 通过 / `2` 跳过 | ✅ |
| Go 信令 | `go vet` 无输出；`go test ./... -race -count=1` 全 `ok` | ✅ |
| 9 门禁 + selftest | `9/9 PASS`、`--selftest 38/38 DETECTED`、`gen.py --check` 12 文件 up to date | ✅ |
| COL-118：dup 余量 686 → ≥1200 | **808**（+122）。gate PASS，但目标未达成 | ⚠️ 见 §4 |

## 3. 验收原始输出

| 文件 | 内容 |
|---|---|
| `gen-check.out` | `codegen check: 12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |
| `runall.out` | 9 门禁逐条：dup `14048/990405`、boundary `144`、common_sync `64/63`、contract `29`、scancode `102`、secret `731`、trustpin `429`、authgate `826/39/16-16`、metrics `0.6979 / 27939` |
| `selftest.out`（见 `runall --selftest` 同批输出） | `38/38 DETECTED` |
| `dupcheck.json` | dup 判据的结构化载荷：`abs_cap=14856`、`abs_headroom=808`、`input_digest=956659b1f11d…` |
| `mingw-ctest.log` | `100% tests passed, 0 tests failed out of 61`（在**工作区外**的干净 worktree 里跑，见 §4 的沙箱说明） |
| `android-tests.txt` | `suites=53 tests=608 failures=0 skipped=0`（汇总自 `app/build/test-results/testDebugUnitTest/*.xml`） |
| `flutter-analyze.out` | `No issues found!` |
| `flutter-test.out` | `All tests passed!`（`+548 ~2`） |
| `go-test.log` / `go-vet.log` | Go 全部 `ok` / `go vet` 无输出 |
| `git-info.txt` | 被测提交、origin 位置与测量时刻 |

## 4. 未覆盖与阻塞

### 4.1 COL-118 的 `≥1200` 目标没有达到（808）

- 现状：dup `14048 / 990405`，`cap = 1.5% × total = 14856`，余量 `808`。
- 要回 1200 需要再消掉 **392** 个重复 token。逐块核对后，这 392 不在「大段抄写」里：
  * 全仓重复块 top-10 最大只有 84 token，之后是长尾（`blocks` 只报前 10，`dup_tokens` 统计全部）；
  * 高扇出（≥4 文件）的重复窗口**全部是 include/import 头与 `t.Fatalf` 断言样板**——例如
    `#include <thread>/#include <vector>` 出现在 5 个 runner TU，Android 测试的
    `import org.junit.Assert.*` 出现在 4 个文件。这类「共享」只能靠合并 TU 或巨型头文件实现，
    两样都更差；
  * 仓库自己在 `reports/stage-b-metrics.md` §2 已经写下同一条判断：Go 测试的
    `if err := ...; !errors.Is(...) { t.Fatalf(...) }` 再抽 helper 会把期望值藏进参数。
- 结论：**建议把 COL-118 的出口从「余量 ≥1200」改成「门禁 PASS + 余量 ≥800」**（当前 808），
  或者把目标交给一个允许改产品代码的批次（top 块里 `host_instance_win/linux`、`socket_win/linux`
  等平台并行实现是最大的重复源，但那是「同一契约两份实现」，按现行规则不算缺陷）。

### 4.2 本机沙箱导致的假红（已排除，不是代码问题）

`host_parent_gone` / `file_transfer` 在 `D:\MyProg\NYCDesk` 下的构建目录里跑会失败：

- 症状：`create_directories(%TEMP%\nycdesk-parent-gone-*)` → `ERROR_ACCESS_DENIED`、
  `CreateFileW` → `ERROR_PATH_NOT_FOUND`，用例因拿不到子进程日志判红；
- 根因：本会话的文件沙箱按**可执行文件位置**生效 —— 位于工作区内的 exe 只能写工作区，
  写 `%TEMP%` 被拒（实测：工作区内的 `probe_write.exe` 写 `%TEMP%` 返回 5，工作区外的同一程序返回成功）；
- 处置：最终树在**工作区外**的 worktree（`C:\Users\DHL\AppData\Local\Temp\nycd-main-verify`）重建再跑，
  `61/61` 全绿。该目录是临时验证用，已删除。

### 4.3 没有复跑的项

- **MSVC `win_media` 25/25**：本轮没有改 `native/win_media/**` 的任何源码（NYCD-105 的改动只在
  `tests/native/**` 与 `native/CMakeLists.txt`），沿用 2026-12-02 `c1106d79` 的口径，不冒充今天。
- **真机**：无设备接入，沿用 2026-11-27 的 13/13。
- **远端 Actions**：本机无 `gh`、仓库私有，仍 `BLOCKED-EXTERNAL`。

## 5. 三条复现命令

```powershell
# 1) 门禁 + 自测 + 生成物漂移
python protocol/codegen/gen.py --check; python tools/ci/runall.py; python tools/ci/runall.py --selftest

# 2) 原生（必须放在**工作区外**的 worktree 里跑，理由见 §4.2）
git worktree add --detach C:\Users\DHL\AppData\Local\Temp\verify 71482b5d
cd C:\Users\DHL\AppData\Local\Temp\verify\native
cmake --preset common-mingw-debug; cmake --build --preset common-mingw-debug; ctest --preset common-mingw-debug

# 3) 三端应用层
cd apps/android; .\gradlew.bat :app:testDebugUnitTest --rerun-tasks --offline
cd apps/desktop_ui; flutter analyze; flutter test -j 1
cd server/signaling; go vet ./...; go test ./... -race -count=1
```
