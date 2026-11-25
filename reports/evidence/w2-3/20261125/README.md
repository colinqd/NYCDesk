# W2.3 peer 单二进制 —— 证据

日期：2026-11-25（Asia/Shanghai）  
基线：`1f1183b3193952d3e079065df049deecfcdd8bb7`（未见提交，工作区含 W1/W2.1/W2.2 未提交改动）  
产物：`build/win_media/nycdesk_peer.exe`、`build/win_media/peer_args_test.exe`

## 1. 一句话结论

`host`/`client` 已合成单二进制 `nycdesk_peer`；`--both <port>` 在同进程内完成「监听 → 自连 → 8 条输入编码/解码/回声 → 双向正常退出」，退出码 0 且日志出现 `handshake ok`，**PASS**。  
边界：本证据只覆盖 TCP loopback 与协议闭环；**未覆盖 TLS/pin、SRP 配对与真实跨机**（见 §4，标注 NOT COVERED，不冒充通过）。

## 2. 交付与任务书对照

| 任务卡 | 交付 | 结果 |
| --- | --- | --- |
| T3.1 | `native/peer/args.hpp` / `args.cpp`：纯解析，支持 `--listen <ip:port>`、`--connect <ip:port>`、`--both <port>`、`--help`；非法/缺值/端口越界/未知选项返回错误（main 退出 2），`--help` 退出 0 | 完成 |
| T3.2 | `native/peer/main.cpp`（138 行 ≤150）：`--listen`/`--connect` 翻译成既有 `HostConfig`/`ClientConfig`；`--both` 先起宿主线程监听、本线程自连，18s 看门狗兜底，失败非 0 | 完成 |
| T3.3 | `native/peer/tests/args_test.cpp`：CHECK 宏风格，覆盖 `--help`、三种模式合法值、缺值、端口 0/65536/非数字、未知选项、多余位置参数、缺模式/重复模式 | 完成（ctest `peer_args` PASS） |
| T3.4 | `native/win_media/CMakeLists.txt`：`nycdesk_peer`（`/W4 /WX /permissive- /utf-8 /EHsc`，链接 `nycdesk_win_media nycdesk_common ws2_32`）+ `peer_args_test` + `add_test(NAME peer_args ...)` | 完成 |
| T3.5 | `native/CMakeLists.txt`：`peer_args_test` 无条件登记（MinGW 已实编实跑）；`nycdesk_peer` 因依赖平台层 `OpenListener/Dial` 与媒体引擎，默认由 `NYCDESK_BUILD_PEER=OFF` 关闭，真实构建入口是 win_media | 完成（MinGW 侧 `peer_args` PASS；`nycdesk_peer` 的 MinGW 链接不可行，见 §4） |
| T3.6 | `tools/test/matrix/loopback.sh`：`timeout 20` 跑 `--both`，断言 rc=0 且日志含 `handshake ok`，失败打印原始日志并非 0 退出 | 完成（PASS） |

关键文件：

- `native/peer/args.hpp`（50 行）
- `native/peer/args.cpp`（125 行，纯解析实现）
- `native/peer/main.cpp`（138 行）
- `native/peer/tests/args_test.cpp`（121 行）
- `native/win_media/CMakeLists.txt`（追加 peer 目标）
- `native/CMakeLists.txt`（追加 peer 解析测试 + 可选 peer 目标）
- `tools/test/matrix/loopback.sh`

## 3. 验收原始输出

### 3.1 构建（零告警）

命令：`bash tools/build/build_win_media.sh`  
原始文件：`build-tail.log`

```text
== 环境 ==
MSVC   : /c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC/14.44.35207
SDK    : 10.0.26100.0 (/c/Program Files (x86)/Windows Kits/10)
cmake  : cmake version 4.3.1
ninja  : 1.13.2
cl     : 

== 配置 ==
-- win_media: MSVC toolset 143 / Release / x64
-- Configuring done (0.0s)
-- Generating done (0.1s)
-- Build files have been written to: D:/MyProg/NYCDesk/build/win_media

== 构建（/W4 /WX：任何告警都是错误）==
[1/6] Building CXX object CMakeFiles\nycdesk_peer.dir\D_\MyProg\NYCDesk\native\peer\main.cpp.obj
[2/6] Building CXX object CMakeFiles\nycdesk_peer.dir\D_\MyProg\NYCDesk\native\peer\args.cpp.obj
[3/6] Building CXX object CMakeFiles\peer_args_test.dir\D_\MyProg\NYCDesk\native\peer\args.cpp.obj
[4/6] Building CXX object CMakeFiles\peer_args_test.dir\D_\MyProg\NYCDesk\native\peer\tests\args_test.cpp.obj
[5/6] Linking CXX executable nycdesk_peer.exe
[6/6] Linking CXX executable peer_args_test.exe

== 结果 ==
告警行数        : 0（/WX 生效时非 0 就不可能构建成功）
平台静态库      : D:\MyProg\NYCDesk\build\win_media\nycdesk_win_media.lib
探针可执行文件  : D:\MyProg\NYCDesk\build\win_media\win_capture_probe.exe
构建日志        : D:\MyProg\NYCDesk\build\win_media\build.log
PASS：win_media 构建成功，零告警
```

### 3.2 三条 ctest

命令：`ctest --test-dir build/win_media -R "peer_args|render_win|local_input" --output-on-failure`  
原始文件：`ctest.out`

```text
Test project D:/MyProg/NYCDesk/build/win_media
    Start 2: render_win
1/3 Test #2: render_win .......................   Passed    0.28 sec
    Start 3: local_input
2/3 Test #3: local_input ......................   Passed    2.05 sec
    Start 4: peer_args
3/3 Test #4: peer_args ........................   Passed    0.01 sec

100% tests passed, 0 tests failed out of 3

Total Test time (real) =   2.34 sec
```

### 3.3 peer `--both` 回环

命令：`bash tools/test/matrix/loopback.sh 24800`  
原始文件：`loopback.out`

```text
== peer --both 24800（timeout 20s）
-- 原始输出 --
port=24800
host: 已释放全部注入键（会话结束）
input_stats applied=9 dropped_stale=0 merged_moves=0 rejected=0 release_all=1
{"event":"input.stats","timestamp":"2026-11-24T23:51:19.520Z","role":"host","applied":9,"dropped_stale":0,"merged_moves":0,"rejected":0,"release_all":1}
log_summary event=input.stats role=host applied=9 dropped_stale=0 merged_moves=0 rejected=0 release_all=1
{"client":"done","sent":8,"received":8,"ordered":true,"rtt_us":{"p50":529,"p95":532,"max":532},"reconnects":0,"timeouts":0}
{"event":"session.done","timestamp":"2026-11-24T23:51:19.521Z","role":"client","transport":"tcp","sent":8,"received":8,"ordered":1,"rtt_p50_us":529,"rtt_p95_us":532,"rtt_max_us":532,"reconnects":0,"timeouts":0,"receive_errors":0,"send_rejected":0}
log_summary event=session.done role=client transport=tcp sent=8 received=8 ordered=1 rtt_p50_us=529 rtt_p95_us=532 rtt_max_us=532 reconnects=0 timeouts=0 receive_errors=0 send_rejected=0
{"host":"done","handled":8,"received":8,"sent":8,"reconnects":0}
{"event":"session.done","timestamp":"2026-11-24T23:51:19.536Z","role":"host","transport":"tcp","handled":8,"received":8,"sent":8,"reconnects":0,"receive_errors":1,"send_rejected":0,"timeouts":0}
log_summary event=session.done role=host transport=tcp handled=8 received=8 sent=8 reconnects=0 receive_errors=1 send_rejected=0 timeouts=0
handshake ok transport=tcp auth=none mode=both peer=127.0.0.1:24800 messages=8
-- 原始输出结束 --
PASS：peer --both 24800 自连回环成功（rc=0，handshake ok）
```

判据说明：客户端 `sent=8 received=8 ordered=true` 是「编码 → 发送 → 解码 → 回声」闭环的直接证据；宿主 `receive_errors=1` 出现在客户端关闭连接之后，属正常收尾（同一进程内两端都已返回 Ok）。

### 3.4 边界门禁

命令：`python tools/ci/boundary_check.py`  
原始文件：`boundary_check.out`

```text
PASS boundary files=26 violations=0 platform_loc={'native/win_media': 6472, 'native/linux_media': 675, 'apps/android/android': 0}
```

### 3.5 附加验证（CLI 退出码与 `--listen`/`--connect` 互连）

原始文件：`peer-cli-help.out`、`peer-cli-bad.out`、`listen-connect-client.out`、`listen-connect-host.out`

```text
help_rc=0
bad_rc=2       # peer: 未知选项: --bogus
both0_rc=2     # peer: --both 端口超出 1..65535: 0
client_rc=0 host_rc=0   # peer --listen 127.0.0.1:24900 + peer --connect 同一端口
```

`--connect` 侧同样输出 `handshake ok transport=tcp auth=none mode=connect peer=127.0.0.1:24900 messages=8`，`sent=8 received=8 ordered=true`；`--listen` 侧在客户端关闭后自然退出（rc=0）。

### 3.6 MinGW 口径的解析单测

原始文件：`mingw-peer-args-build.log`、`mingw-peer-args-ctest.out`

```text
[3/3] Linking CXX executable peer_args_test.exe
1/1 Test #32: peer_args ........................   Passed    0.08 sec
100% tests passed, 0 tests failed out of 1
```

## 4. 未覆盖与阻塞（明确标注，不写成完全通过）

- **TLS / SPKI pin：NOT COVERED（PARTIAL 范围）**。`nycdesk_peer` 的 `--both`/`--listen`/`--connect` 走的是既有 runner 的**明文 TCP** 会话；本仓库的 TLS 1.3 + pin 只在信令客户端（`--via-signaling`）路径上使用。要覆盖 TLS 回环，需要新增参数（信令地址 + 64 hex pin）或单独的 TLS 监听/拨号入口，超出 W2.3 任务卡的参数面。
- **SRP 配对：NOT COVERED**。runner 支持 `require_code`/`srp_code`，但任务卡参数只有 `--listen/--connect/--both/--help`，没有配对码入口；`--both` 明确以 `auth=none` 打印，未做认证。
- **真实跨机：NOT COVERED**。`--both` 固定 `127.0.0.1`；`--listen`/`--connect` 已在同机不同端口验证，但没有第二台机器/防火墙/NAT 场景。
- **MinGW 工程中的 `nycdesk_peer` 可执行文件：DEFERRED**。`native/CMakeLists.txt` 的 MinGW 口径没有 `OpenListener/Dial` 与媒体引擎实现（这些只在 `native/win_media`），直接链接会缺符号。因此该目标由 `NYCDESK_BUILD_PEER=OFF` 默认关闭，避免把既有 MinGW 构建弄红；`peer_args_test` 不依赖平台层，已在 MinGW 下实编实跑（§3.6）。真实 peer 产物统一来自 `build/win_media/`。
- **握手语义的强度**：`handshake ok` 在「客户端 8 条输入全部按序收回声」之后打印，强于单纯的 TCP 建链，但仍是**应用层回声闭环**，不等价于 TLS 握手或身份认证。

## 5. 三条复现命令

在仓库根目录的 Git Bash 中依次执行：

```bash
# 1) 构建（要求零告警；/W4 /WX）
bash tools/build/build_win_media.sh

# 2) 三条 ctest：peer_args / render_win / local_input
ctest --test-dir build/win_media -R "peer_args|render_win|local_input" --output-on-failure

# 3) peer 同进程自连回环（20s 超时，断言 rc=0 与 handshake ok）
bash tools/test/matrix/loopback.sh 24800
```

边界门禁（与上述命令独立）：`python tools/ci/boundary_check.py`。

原始清单：`build-tail.log`、`ctest.out`、`loopback.out`、`boundary_check.out`、`head.txt`、`git-status.txt` 均在本目录；附加输出见 §3.5/§3.6 所列文件。
