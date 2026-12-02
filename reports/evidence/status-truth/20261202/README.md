# 2026-12-02 · STATUS.md 真值核对的本机复跑证据

本目录只回答一件事：`DOC/STATUS.md` §1/§2 里那些数字，是哪一次、在哪棵树上跑出来的。

- 树：`docs/status-truth-pass` 工作树，基于 `main` = **`2dda4613`**（`git log -1` 复核）
- 时间：2026-12-02 11:29–11:45（+08:00）
- 本轮**只改文档**，没有改任何源码/生成物；`gen.py --check` 在改动前后都是 12 文件 up to date。

## 跑了什么

| 项 | 命令 | 结果 | 日志 |
|---|---|---|---|
| 生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` | `gen-check.out` |
| 门禁 | `python tools/ci/runall.py` | **9/9 PASS**（dup 14444/969884、cap 14548、余量 104） | `runall.out` |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **38/38 DETECTED** | `selftest.out` |
| MinGW ctest | `cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --test-dir build/ci/common-mingw-debug` | **58/58 passed**（44.3 s） | `mingw-ctest.log` |
| MSVC ctest | `vcvars64` + `cmake -S native/win_media -B … -G Ninja -DNYCDESK_WIN_MEDIA=ON` + `ctest` | **25/25 passed**，构建 **0 告警**（`/W4 /WX`） | `msvc-ctest.log` |
| Go | `cd server/signaling && go vet ./... && go test ./... -race -count=1` | vet 无输出；19 个包全 `ok` | `go-vet.log` / `go-test.log` |

> MinGW 的 `ctest` 路径是**仓库根**下的 `build/ci/common-mingw-debug`（preset 的输出目录），
> 不是 `native/build/ci/...`。写错路径时 ctest 会以「无法切换工作目录」失败——那是一次路径错误，
> 不是测试红，`mingw-ctest.log` 里是改正后的那一份。

## 同一棵树上的、由其它批次跑过的项（本次没有重跑）

| 项 | 数字 | 来源 |
|---|---|---|
| Flutter `analyze` / `test -j 1` | No issues / **540 通过 2 跳过** | `reports/NYCD-92-host-lifecycle.md`（同 head，日志时间 11:06） |
| Android `:app:testDebugUnitTest --rerun-tasks` | **BUILD SUCCESSFUL**（23 tasks executed） | `verify-quick.log`（11:19，`2dda4613` 之前一个提交，只差文档） |

## 没有验证的（不要当成绿）

1. **GitHub Actions 的远端运行结果**：`origin/main` 已经是 `2dda4613`，但本机没有 `gh`，
   仓库私有、无法从网页查运行历史。所以 CI 行写 `BLOCKED-EXTERNAL`，不写「已绿」。
2. **Linux 全目标构建 / ctest**：WSL 缺 `libva-dev`，本机无 Docker。`native/linux_media/frame_scaler_cpu_test.cpp`
   今天新入仓，**没有在 Linux 上跑过**。
3. **摄像头 e2e**：需要真摄像头，本次未复跑；表里写的是 2026-12-01 那次 300 s 的数字。
4. **真机（Android / W↔W）**：本次未上手机、未起第二台 Windows；表里保留 2026-11-27 的口径并标了日期。
5. **30 min 长稳**：未复跑，仍按 2026-11-26 的 FAIL 记录（`host_rss_drift` 5.64%）。
