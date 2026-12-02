# 2026-12-02 · STATUS.md 真值核对的本机复跑证据

本目录只回答一件事：`DOC/STATUS.md` §1/§2 里那些数字，是哪一次、在哪棵树上跑出来的。

- 树：`docs/status-truth-pass`，已合并 main `e91e2510`（两次合并提交见 `git log`）
- 时间：2026-12-02 11:29–12:00（+08:00）
- 本轮**只改文档**（外加本目录的日志），没有改源码/生成物；`gen.py --check` 在改动前后都是 12 文件 up to date。

## 跑了什么（串行跑，日志就是下面这些文件）

| 项 | 命令 | 结果 | 日志 |
|---|---|---|---|
| 生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` | `gen-check.out` |
| 门禁 | `python tools/ci/runall.py` | **9/9 PASS**：dup 14099/970779 cap 14562 余量 463、boundary 144/0、common_sync 63 vs 62、contract 29、scancode 102、secret 714/0、trustpin 426/0、authgate 808/38/16-16、metrics 0.6969、platform_loc 27804 | `runall.out` |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **38/38 DETECTED** | `selftest.out` |
| MinGW ctest | `cmake --build --preset common-mingw-debug` + `ctest --test-dir build/ci/common-mingw-debug` | **58/58 passed**（39.9 s） | `mingw-ctest.log` |
| MSVC ctest | `vcvars64` + `cmake -S native/win_media … -DNYCDESK_WIN_MEDIA=ON` + `ctest` | **25/25 passed**（103 s），构建 **0 告警**（`/W4 /WX`） | `msvc-ctest.log`（跑在合并 `d21d9771` 的树上；随后并入的 `e91e2510` 只动 `native/host` 与 `native/linux_media`，`win_media` 源码零改动） |
| Go | `cd server/signaling && go vet ./... && go test ./... -race -count=1` | vet 无输出；14 个包 `ok`、0 FAIL（10 个包无测试文件） | `go-vet.log` / `go-test.log` |
| 门禁编码稳定性 | `python tools/test/ci_encoding_test.py` | **FAIL**（三种编码口径都是）：脚本断言 `len(gates) == 5`，而 runall 已是 9 道。JSON 可解析、`exit=0` —— 测试过期，不是门禁红 | 见报告 §"发现" |

> MinGW 的 `ctest` 路径是**仓库根**下的 `build/ci/common-mingw-debug`（preset 的输出目录），
> 不是 `native/build/ci/...`。写错路径时 ctest 会以「无法切换工作目录」失败——那是路径错误，不是测试红。

## 一次必须记住的假红（本次真撞到）

在同时跑 MinGW ctest、MSVC 构建+ctest、门禁的情况下，出现了两条**环境型失败**：

- `adaptive_rate` → `Exit code 0xc000012d`（`STATUS_COMMITMENT_LIMIT`，提交内存耗尽）
- `session_recovery` → `Exit code 0xc0000409`（fastfail）

**串行重跑后两条都 PASS**（`session_recovery` 单跑 26.85 s PASS，MinGW 全量 58/58）。
所以这两条是并发把机器内存压爆导致的，不是产品缺陷。教训：**这台机器上 ctest 要串行跑**，
看到 `0xc000012d` 先看内存，不要先怀疑代码。

## 同一棵树上的、由其它批次跑过的项（本次没有重跑）

| 项 | 数字 | 来源 |
|---|---|---|
| Flutter `analyze` / `test -j 1` | No issues / **540 通过 2 跳过** | `reports/NYCD-92-host-lifecycle.md`（日志 11:06，head `7af1db23`；此后只有文档提交） |
| Android `:app:testDebugUnitTest --rerun-tasks` | **BUILD SUCCESSFUL**（23 tasks executed） | 本机 11:19 的一次运行；**用例数由 D 批（`chore/android-baseline-20261202`）落定** |

## 没有验证的（不要当成绿）

1. **GitHub Actions 的远端运行结果**：`origin/main` 已推到 `2dda4613`（`git ls-remote` 实测），但本机没有 `gh`、
   仓库私有，查不到 run 历史 → CI 行写 `BLOCKED-EXTERNAL`。
2. **Linux 全目标构建 / ctest**：WSL 缺 `libva-dev`，本机无 Docker。`native/linux_media/frame_scaler_cpu_test.cpp`
   今天新入仓，**没有在 Linux 上跑过**。
3. **摄像头 e2e**：需要真摄像头，本次未复跑；表里是 2026-12-01 那次 300 s 的数字。
4. **真机（Android / W↔W）**：本次未上手机、未起第二台 Windows；表里保留 2026-11-27 的口径并标了日期。
5. **30 min 长稳**：未复跑，仍按 2026-11-26 的 FAIL 记录（`host_rss_drift` 5.64%）。
