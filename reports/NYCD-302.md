# NYCD-302：Linux 上的 common 层单测车道

## 结论

`native/` 顶层工程（`nycdesk_common` + `nycdesk_tests`）现在能在 Linux 上**配置、构建、跑完全部 native
单测**，并有一条远端 CI 车道 `native-common-linux` 守着它。这条车道存在的理由只有一个：`native/common`
里写的是两端共用的判据，它的 POSIX 分支此前**没有任何车道编译过** —— 所以 R-03 那类「只在 Linux 上错」
的缺陷在远端永远是绿的。

## 根因（为什么以前没有这条车道也能全绿）

**因为那部分代码从来没被编过。** 这是「绿但没跑」的典型形态，不是「跑过且正确」：

1. **两条 linux 车道建的都不是这个工程。** `native/linux_media` 是独立 CMake 工程，`container/run-ci.sh`
   与 `run-tls-ci.sh` 只建它自己的 `nycdesk_linux_transport` / TLS 级与它们的用例；`nycdesk_tests`
   （`native/CMakeLists.txt:254`）一次都没有在 Linux 上出现过。Windows 侧由 `native-mingw` / `native-msvc`
   覆盖，两端因此各绿各的。
2. **仓库自带 `common-gcc-debug` 预设，但没有车道调用它**，而且它本身也编不过 —— 三个互相独立的
   平台假设写在了 Linux 也会走的路径上：
   - `native/CMakeLists.txt`（main 上 289-293 行）在 2026-12-05 的 `3a26188b05` 加了「按平台选 socket 实现」
     的 `if(WIN32)/else()` 块，**但没有删掉更早的 `7620599cbb`（2026-11-29）那段无条件
     `target_sources(nycdesk_tests PRIVATE win_media/socket_win.cpp)` + `ws2_32 iphlpapi`**。
     Linux 上一走到这里就是 `winsock2.h: No such file or directory`。
   - `tests/support/stdout_capture.hpp:23` 无条件 `#include <io.h>` / `<process.h>` 并直接用 MSVC CRT 的
     `_dup/_dup2/_open/_close/_fileno/_getpid`。它经 `tests/support/host_session_harness.hpp:29` 被
     `p2p_host_link_test.cpp` 与 `host_punch_relay_race_test.cpp` 包含，两个 TU 在 Linux 上
     直接 `fatal error: io.h` 编不过（与 NYCD-300 的实测一致）。
   - `udp_first_call_test`、`nycdesk_host_gone_child`、`viewport_ack_truth_tests` 三个可执行文件
     无条件编 `win_media/*.cpp`（socket / parent_watch / host_instance / file_canonical），
     Linux 上编不过或链接期缺符号。

所以「远端 CI 全绿」在这件事上不构成任何证据：**缺陷所在的 `#else` 分支没有被任何一个 job 编译过**。

## 方案与理由

### 1. 让 `native/` 在 Linux 上真的编得过、跑得过（不删用例、不放宽告警）

- `tests/support/stdout_capture.hpp`：把「换 fd 1 指向」的名字适配收进 `detail::` 的六个 inline 函数
  （`DuplicateFd/DuplicateTo/OpenTruncated/CloseFd/StdoutFd/ProcessId`），`_WIN32` 走 CRT 的下划线版本，
  POSIX 走 `dup/dup2/open/close/fileno/getpid`。语义只有一条，不写成两套实现 —— 否则同一个夹具
  在两个平台上验的不是同一件事。
- `native/CMakeLists.txt`：删掉 289-293 行那段重复的无条件 `win_media/socket_win.cpp`，把它的
  `iphlpapi` 并进上面 `if(WIN32)` 的链接行。**Windows 侧链接的参数一字未变**（`ws2_32 iphlpapi` 仍全在），
  Linux 侧不再看见 `winsock2.h`。
- 三个 Windows 专属可执行文件（Winsock 惰性初始化探针、跨进程宿主子进程、viewport_ack 真话）
  收进 `if(WIN32)`，它们引用的平台出口与夹具（记录型输入后端直接 `#include <windows.h>`）本来就只有
  Windows 实现。**没有为了链接通过删任何测试**：这些目标在 Windows 车道上原样保留，Linux 车道上
  common 的同一批判据由 `nycdesk_tests` 的套件覆盖（`file_manager` / `file_browse` / `file_ops` 等）。
  `NYCDESK_HOST_GONE_CHILD` 的 `$<TARGET_FILE:...>` 定义也一起按平台走，否则生成器表达式在目标
  不存在时会让 configure 直接失败。
- 预设与告警档位不动：车道用的就是仓库自带的 `common-gcc-debug`（Ninja + g++ + `NYCDESK_WERROR=ON`），
  Linux 上同样零告警。

### 2. 新车道 `native-common-linux`

- `tools/ci/steps.json`：新增 job `native-common-linux`（ubuntu，27 min）与三个步骤
  `linux-common.configure` / `linux-common.build` / `linux-common.ctest`，命令分别是
  `cmake --preset common-gcc-debug`、`cmake --build --preset common-gcc-debug`、
  `ctest --preset common-gcc-debug --output-on-failure --repeat until-pass:2`。
  `--repeat until-pass:2` 与 `mingw.ctest` 同一口径：真 socket / 实时序的用例在忙 runner 上会抖一次，
  第二次通过会打 WARNING 留下来，不静默。
- `.github/workflows/ci.yml`：新增同名 job，工具链与两条既有 linux 车道一致（`build-essential`、
  pip 固定 `cmake==4.3.1 ninja==1.13.2` 并前置到 PATH、`--check-versions python,cmake,ninja,gcc`、
  probe、`--annotate native-common-linux`、artifact `logs-native-common-linux`）。
- `tools/ci/affected.json`：登记车道输入（`native/`、`tests/native/`、`tests/support/`、`tests/fixtures/`、
  `tests/contract/fixtures/`、`protocol/`、`tools/ci/`），`verify.py` 从此知道这个 job 对应哪条本地车道
  （Windows 上按平台 SKIP 并写原因，不冒充跑过）。
- `docs/ci.md`：job 表加一行 + 一节「为什么单独一条」。**是否把它加进分支保护的 required 列表是
  Captain 在 ruleset 里做的仓库设置，本 PR 不碰。**

### 三问（加/删东西的边界）

1. **这条车道删掉会怎样？** 回到「common 的 POSIX 分支零远端覆盖」，R-03 那类缺陷继续远端常绿 ——
   正是本批次要消掉的门禁缺口。
2. **它能不能并进既有车道？** 不能：`linux-media*` 建的是 `native/linux_media` 独立工程，与 `native/`
   顶层的目标、库、告警档位都不同；并进去等于把那两条车道的依赖（X11/libva/libssl）拖给 common 单测。
3. **它会不会弱化现有车道？** 不会：Windows 的两条 native 车道与两条 media 车道的步骤一字未改，
   `--verify-workflow` 逐条核对通过；Windows 侧链接参数与目标集合保持不变（见验证数字）。

## 验证数字

### 先红（改之前，WSL Ubuntu-22.04 / gcc 11.4.0 / cmake 3.22.1）

```
$ cmake -S native -B /tmp/nc-build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=g++ -DNYCDESK_WERROR=ON
... Configuring done / Generating done          （configure 绿，故障全在编译期）

$ cmake --build /tmp/nc-build -j 8
FAILED: .../tests/native/p2p_host_link_test.cpp.o
  tests/support/stdout_capture.hpp:23:10: fatal error: io.h: No such file or directory
FAILED: .../tests/native/host_punch_relay_race_test.cpp.o
  tests/support/stdout_capture.hpp:23:10: fatal error: io.h: No such file or directory
[32/240] 后停止
```

### 第二轮：远端 gcc 13 抓到一条本地 gcc 11.4 看不见的告警

车道首跑（PR #93 的第一次 CI）红在 `native/common/src/log/event.cpp:65`：

```
error: ‘:’ directive output may be truncated writing 1 byte into a region of size between 0 and 16 [-Werror=format-truncation=]
```

ubuntu-24.04 的 gcc 13 会把 `%04d` 的参数按 `int` 的完整取值区间推理，于是 32 字节缓冲区被判成可能截断；
本机 gcc 11.4 不报。修法是把日期时间部分交给 `std::strftime("%Y-%m-%dT%H:%M:%S")`（按 `tm` 字段格式化），
毫秒仍用 `%03d` 追加 —— 输出格式逐字节不变，本地 `log_event` + `all_suites` 重跑通过。**这条告警本身就是
新版道存在的理由：远端才有的编译器差异，只有真编了才会红。**

### 第一轮：平台假设

删掉重复的 `win_media/socket_win.cpp` 之后、还没给三个 Windows 专属目标加 `if(WIN32)` 时，红点依次移到
`recording_input_backend.hpp:20: windows.h`、`win_media/socket_win.cpp:17: winsock2.h` 与
`udp_socket.cpp` 的 `undefined reference to PlatformNet()/PlatformUdp()` —— 每一步都是同一类「平台假设写进
了 Linux 也走的路径」，逐条修完才到绿。

### 后绿（同一棵树）

| 检查 | 命令/来源 | 结果 |
|---|---|---|
| 远端 CI（PR #93，head `9f09e8db4`） | GitHub Actions | **19/19 checks 绿**（含 `native-common-linux`：configure 绿、build 218/218、ctest 89/89） |
| Linux 配置 | `cmake -S native -B /tmp/nc2 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=g++ -DNYCDESK_WERROR=ON` | 1.8s，0 告警 |
| Linux 构建（零告警，`-Werror` 开着） | `cmake --build /tmp/nc2 -j 8` | **218/218 目标**，40.4s |
| Linux 单测（串行） | `ctest --test-dir /tmp/nc2 --output-on-failure` | **89/89 通过**，111.03s（最慢用例 `host_punch_relay_race` 18.5s） |
| Linux 单测（并行参照） | `ctest --test-dir /tmp/nc-build -j 4` | 89/89 通过，63.39s |
| Windows MinGW 不受影响（编译） | `cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug`（MinGW 16.2.0 / WinLibs UCRT） | 258/258 目标，46.8s |
| Windows MinGW 不受影响（用例） | `ctest --preset common-mingw-debug` | **102/102 通过**，300.43s（`viewport_ack_truth` / 跨进程宿主子进程 / Winsock 探针都在，未删未改） |
| workflow 与 steps.json 一致 | `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` | `workflow OK: 10 jobs, 26 steps` |
| 门禁 | `python tools/ci/runall.py` | **11/11 PASS**；dup ratio=1.4527% cap=27127（3%）headroom=**855**，input_digest=a06b8e898c7f |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **67/67 DETECTED -> OK** |
| Python 静态检查 | `ruff check tools/ci` | All checks passed |
| 车道登记 | `python tools/ci/verify.py --plan --full` | `native-common-linux steps=- why=本平台（windows）没有可跑的步骤`（如实 SKIP，不冒充跑过） |

注：Windows 上的 102 条比文档里 2026-12-11 记录的 89 条多，是因为这半个月 main 上新增了套件，不是本批改动。

## 未做与风险

- R-20 / R-18 / R-16 / R-17 不在本批范围；UI 与信令服务器未动；EXDEV 跨卷行为未碰。
- 本车道只覆盖 `native/` 顶层工程；`native/linux_media` 的 capture 级仍不在任何车道里（既有事实，
  与 R-03 无关）。
- `viewport_ack_truth`、跨进程宿主子进程、Winsock 首调用探针这三类 Windows 专属验收在 Linux 侧
  没有等价物；它们验的是平台出口，不是 common 的 POSIX 分支。
