# P2-B1 Windows/Linux CI —— 交付证据（2026-11-24）

## 1. 结论

P2-B1 的交付物已落库：`.github/workflows/ci.yml`（门禁 / Linux GCC·Clang / Windows MinGW·MSVC / Go / Flutter 六个 job）、
`native/CMakePresets.json`（common + 单测三套 preset）、`native/win_media/CMakePresets.json`（MSVC win_media），
以及测试报告 artifact 上传（CTest JUnit XML + 各步骤日志）。

本机按 workflow 的每条命令逐项复跑，结果全部通过：

| 验证项 | 结果 |
|---|---|
| 协议生成无漂移 | 12 文件一致（schema_rev=3、23 消息、17 错误码） |
| 五道门禁 | 5/5 PASS（dup 3786/4000、contract 28、secret 0、metrics 0.8349） |
| 门禁自测 | 17/17 DETECTED |
| 门禁编码稳定性 | PASS（default / GBK / UTF-8 三口径） |
| Windows MinGW（ctest preset） | 28/28，零告警（`NYCDESK_WERROR=ON`） |
| Windows MSVC（win_media preset） | 53/53 目标构建，`/W4 /WX` 零告警 |
| Linux GCC 11.4（WSL，ctest preset） | 28/28 |
| Linux Clang 14（WSL，ctest preset） | 28/28，零告警 |
| Go 信令服务器 | `go test ./...` 全部 ok（app/registry/secure/devcert/wire/e2e/qa） |
| Flutter | analyze 0 issue、test 6/6、Windows Debug 构建成功 |

**边界**：GitHub Actions 本身未执行（本仓库当前无 remote / 无 runner 凭据），workflow 只做了语法解析与本机等价命令验证。
CI 的首次真实运行结果必须另行取证，不能把本报告当作「Actions 已绿」。

## 2. 对照（交付物 ↔ 任务卡）

| 任务卡 P2-B1 要求 | 交付/证据 |
|---|---|
| CI workflow | `.github/workflows/ci.yml`：`gates`、`native-linux`（gcc/clang 矩阵）、`native-windows-mingw`、`native-windows-msvc`、`go`、`flutter` |
| CMake Presets | `native/CMakePresets.json`（`common-mingw-debug` / `common-gcc-debug` / `common-clang-debug`，`NYCDESK_WERROR=ON`）；`native/win_media/CMakePresets.json`（`win-media-msvc-release`） |
| 测试报告 artifact | 每个 job `actions/upload-artifact@v4`：CTest JUnit XML（`build/ci/common-*-debug/ctest-junit.xml`）+ configure/build/ctest/analyze/test 日志 |
| Windows：MSVC / CTest / Go / 协议生成 / 五道门禁 / Flutter | MSVC → `native-windows-msvc`；CTest → `native-windows-mingw`；其余分别落在 `go`、`gates`、`flutter` job |
| Linux：GCC/Clang common / CTest / Go / 协议生成与门禁 | `native-linux`（GCC、Clang）+ `gates` + `go` |

附带修复：`tests/native/scancode_test.cpp` 的 `kBadReserved` 原本声明未用，Clang `-Werror` 下报
`-Wunused-const-variable`；改为在保留位拒收用例中使用该常量（语义不变，仍是 `0x024B`）。

## 3. 原始输出

| 文件 | 关键行 |
|---|---|
| `gen-check.log` | `codegen check: 12 file(s) up to date (schema_rev=3, messages=23, errors=17)` |
| `runall.log` | `PASS dup ratio=0.015083 ... tokens=3786/251015`；`PASS boundary ... violations=0`；`PASS contract checks=28`；`PASS secret ... leaks=0`；`PASS metrics reuse=0.8349` |
| `selftest.log` | `SELFTEST 17/17 DETECTED -> OK` |
| `encoding-test.log` | `summary: PASS (0 failure(s))` |
| `ctest-mingw.log` / `ctest-junit-mingw.xml` | `100% tests passed, 0 tests failed out of 28` |
| `ctest-gcc.log` / `ctest-junit-gcc.xml` | `100% tests passed, 0 tests failed out of 28` |
| `ctest-clang.log` / `ctest-junit-clang.xml` | `100% tests passed, 0 tests failed out of 28` |
| `msvc-build.log` | `[53/53] Linking CXX executable nycdesk_host.exe`；warning 行数 0 |
| `go-test.log` | `ok nycdesk/signaling/internal/{app,registry,secure,wire}`、`test/e2e`、`test/qa` |
| `flutter-analyze.log` | `No issues found!` |
| `flutter-test.log` | `+6: All tests passed!` |
| `flutter-build-windows.log` | `√ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe` |

## 4. 未覆盖

- **GitHub Actions 未实际运行**：仓库当前无 remote，没有可用的 Actions runner；workflow 只经 YAML 解析（PyYAML）与本机命令等价复跑。首次 push 后必须补 Actions 运行链接与绿色的 JUnit artifact。
- MSVC 侧只有编译（`/W4 /WX`），没有 CTest：win_media 的单测（channel/pin 等）在 MinGW 与 Linux 的 `nycdesk_tests` 中覆盖，Windows MSVC 只验平台层可编译可链接。
- Flutter 只在 Windows 上验证；Linux/macOS 桌面构建不在本批范围（P2-D 才做 Linux 产品链路）。
- Clang 14（Ubuntu 22.04 自带）与 CI 上 Ubuntu 24.04 的 Clang 版本不同；`-Werror` 的结论只对本机版本成立。
- WSL 的 cmake 为 3.22.1（preset v3 兼容）；本机 Windows cmake 4.3.1。版本差异未触发行为差异，但不构成对全部 cmake 版本的保证。

## 5. 复现命令

```powershell
# 门禁 / 协议 / 编码
python protocol/codegen/gen.py --check
python tools/ci/runall.py
python tools/ci/runall.py --selftest
python tools/test/ci_encoding_test.py

# Windows MinGW（在 native 目录）
cd native
cmake --preset common-mingw-debug
cmake --build --preset common-mingw-debug
ctest --preset common-mingw-debug --output-junit ctest-junit.xml

# Windows MSVC（需先进入 MSVC 环境；本机用 tools/build/build_win_media.sh 的等价环境导出）
cd native/win_media
cmake --preset win-media-msvc-release
cmake --build --preset win-media-msvc-release

# Linux（WSL Ubuntu-22.04；先 apt-get install ninja-build clang）
cd /mnt/d/MyProg/NYCDesk/native
cmake --preset common-gcc-debug   && cmake --build --preset common-gcc-debug   && ctest --preset common-gcc-debug --output-junit ctest-junit.xml
cmake --preset common-clang-debug && cmake --build --preset common-clang-debug && ctest --preset common-clang-debug --output-junit ctest-junit.xml

# Go / Flutter
cd server/signaling; go test ./... -count=1
cd apps/desktop_ui; flutter analyze; flutter test --reporter expanded; flutter build windows --debug
```

注：Windows 本机运行 MSVC preset 时，环境导出复刻自 `tools/build/build_win_media.sh`（扫 MSVC/SDK 目录并设置 `INCLUDE`/`LIB`/`PATH`）。
