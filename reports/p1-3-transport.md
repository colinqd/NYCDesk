# P1-3 端到端传输通道骨架实施报告

> 任务书：`DOC/plan/P1-implementation-tasks.md` §P1-3（端到端传输通道骨架：TCP framing / 心跳 / 重连 + 双薄壳）。
> 代码位置：`native/common/{include/nycdesk/transport,include/nycdesk/session,src/transport,src/session}`、`native/win_media/socket_win.cpp`、`native/{host,client}/main.cpp`、`tests/native/{framing,channel,transport}_*`、`tools/test/smoke-transport.sh`。
> 性质：**收口/证伪报告**。P1-3 源码在早前批次已落盘但无专门报告；本文用本轮亲自复跑的真实输出补齐证据链，并如实记录核查中发现的一处构建目录过期问题。
> 平台范围：Windows（Winsock2）本轮实跑；Linux socket 实现按主理人裁决推迟 P2，**本报告不声称 Linux 已验证**。

---

## 1. 一句话结论

两个 C++ 进程在 loopback 上经 `MessageChannel` 收发消息的能力成立：1000 条消息零丢失零乱序（p50 RTT 983µs）、超上限消息被本地拒收、host 自然退出（exit 0）；framing / channel 单测通过，全量 14 套件通过，`-Werror` 零告警。**P1-3 可收口**，遗留项仅为 Linux 平台实现（已裁决推迟 P2）与长稳/安全层的后续任务。

---

## 2. 交付清单与任务书对照

| 任务书要求 | 落盘文件 | 状态 |
|---|---|---|
| `socket.hpp` 纯声明 + `OpenListener`/`DialTcp` | `native/common/include/nycdesk/transport/socket.hpp` | ✅ |
| `framing.hpp/.cpp`：u32 LE 长度前缀 + 上限 + broken 态 | `native/common/{include/nycdesk/transport,src/transport}/framing.*` | ✅ |
| `channel.hpp/.cpp`：心跳/超时/退避/线程安全队列 | `native/common/{include/nycdesk/transport,src/transport}/channel.*` | ✅ |
| Winsock2 平台实现（WSAStartup 守卫/select 超时/TCP_NODELAY/SO_EXCLUSIVEADDRUSE） | `native/win_media/socket_win.cpp` | ✅ 四项齐全 |
| POSIX socket 实现 | `native/linux_media/socket_linux.cpp` | ⏸ 按裁决推迟 P2 |
| `host_runner` / `client_runner` 会话空转 | `native/common/{include/nycdesk/session,src/session}/*_runner.*` | ✅ |
| 双薄壳 `main()`（≤150 行、无业务判断） | `native/{host,client}/main.cpp`（88 / 97 行） | ✅ |
| `fake_socket.hpp` 内存管道 Socket 对 | `tests/native/fake_socket.hpp` | ✅ |
| `framing_test` / `channel_test` | `tests/native/{framing,channel}_test.cpp` | ✅ |
| `smoke-transport.sh`（1000 条零丢失 + 反证） | `tools/test/smoke-transport.sh` | ✅ |
| host/client 统一产出到 `build/win_media/` | `build/win_media/nycdesk_{host,client}.exe` | ✅ |

---

## 3. 关键设计决定（为什么这样写）

1. **上限、心跳、退避全部来自协议常量，不另写字面量**。`kMaxMessageBytes = protocol::kMaxMessageBytes`，心跳用 `protocol::kHeartbeatMs/kHeartbeatMiss`，退避序列留空时由 `protocol::kReconnectBackoffMs` 推导。理由：两处硬编码会在改协议常量时产生"一端拒收、一端接受"的偶发断链，这类 bug 只在大消息/弱网时暴露。
2. **framing 超长即永久 broken**。长度字段一旦被污染，字节流已无法重新对齐；继续解析只会把垃圾当消息下交（最难查的静默错）。broken 后调用方必须断开重连，`Reset()` 只在重连时清残留。
3. **空帧（长度 0）作传输层心跳**。真实 JSON 消息至少是 `{}`（2 字节），0 长度不会混淆；心跳必须是在 framing 可识别的流内字节，否则要么依赖 OS keepalive（默认 2 小时，不可用），要么发明第二套帧格式。
4. **socket 层"全量或错误"、消息边界交给 framing**。`Recv` 只搬运当前可读字节（可能 1 字节），`Send` 内部循环保证不半写；TCP 是字节流，半包/粘包是日常而非异常。
5. **背压用"停止读取"而非"丢消息"**。接收队列到 `rx_queue_limit_messages=1024` 就停读，让 TCP 窗口关闭使对端自然降速；丢消息会破坏会话层对"顺序 + 不丢"的假设。
6. **Winsock 四项措施（逐条对应一种真实故障）**：`WSAStartup` 用 `std::once_flag` 收口（重复 Init/Cleanup 会关掉别人在用的 socket）；`SO_EXCLUSIVEADDRUSE` 而非 `SO_REUSEADDR`（Windows 上语义与 POSIX 相反，否则本机他进程可抢绑同端口）；`TCP_NODELAY` 必开（否则键鼠事件被 Nagle 攒包 40ms）；非阻塞 + `select` 超时（支撑"Timeout 是正常空轮询"语义）。
7. **重连属 `Channel` 职责，`Session` 只观察 `state()`**。避免"重试循环"在会话状态机里再写一遍（两份必然分歧）。

---

## 4. 验证证据（本轮亲自复跑，真实输出）

### 4.1 构建：`-Werror` 零告警

重新 configure + build（MinGW c++ / Ninja，`-DNYCDESK_WERROR=ON`）：31 个编译单元全部通过，零告警。

### 4.2 单测：framing + channel 及全量

```
=== framing + channel ===
1/2 Test #12: framing .......   Passed
2/2 Test #13: channel .......   Passed
100% tests passed, 0 tests failed out of 2

=== 全量 ctest ===
14/14 Test #14: all_suites ...   Passed
100% tests passed, 0 tests failed out of 14
```

`framing` 覆盖：单帧 roundtrip、粘包、逐字节半包、跨 feed 的头部拆分、超长拒收且保持 broken、`AppendFrame` 超长不触碰输出、恰好上限可接受、上限来自生成头、空帧不卡解析器、多切分按序重组。`channel` 覆盖：端到端粘包/半包、心跳、超时判死、退避序列、队列上限、关闭终态（FakeClock 推进 + 内存管道，不 sleep、不碰网络）。

### 4.3 端到端：1000 条消息零丢失零乱序 + 三重反证

```
== 反证 1/2：超上限消息必须被本地拒收
{"oversize":"rejected","limit":1048576,"probe":1048577}

== 主路径：1000 条消息零丢失零乱序
{"client":"done","sent":1000,"received":1000,"ordered":true,
 "rtt_us":{"p50":983,"p95":1195,"max":1283},"reconnects":0,"timeouts":0}
port=59429
{"host":"done","handled":1000,"received":1000,"sent":1000,"reconnects":0}

PASS：1000 条消息经 host 解码→编码回声，client 全部按序收回
```

三重反证：① 超上限（1048577 > 1048576）被本地拒收，证明 1 MiB 上限在真实代码路径生效；② `received == sent == 1000` 且 `ordered == true`，丢一条/乱一条都会露馅；③ host 以 exit 0 自然退出（非 kill），证明关连接走正常路径。

---

## 5. 核查中发现并修复的问题

**构建目录过期导致测试漏跑（已修复）**：核查初期 `ctest -R 'framing|channel'` 返回「No tests were found」，`ctest -N` 只列出 9 个测试。根因是 `build/native/CTestTestfile.cmake` 停留在 11/21 的旧 configure（当时 CMakeLists 只注册 9 套件），而后续新增的 framing/channel/json/protocol_codec/scancode 从未重新 configure 进去；`nycdesk_tests.exe` 也是 11/23 的旧二进制，不含新增用例。**这不影响源码正确性，但会让"ctest 14/14"的旧结论无法通过当前目录复现**。已重新 configure + build 恢复为 14 套件并重跑全绿（见 §4.2）。后续任何声称 ctest 全绿的报告，都应附带一次显式 configure 或在干净目录构建。

> 说明：端到端 smoke 输出中出现 `[safe-delete][SAFE_DELETE_INVALID_PATH] embedded drive prefix is not allowed`，这是工具层清理临时文件的路径提示，不影响上面三条判据与 exit 0 结果。

---

## 6. 边界、遗留与后续

- **Linux 未验证**：`socket_linux.cpp` 按主理人裁决推迟 P2；本报告及 ctest/smoke 均只在 Windows 侧执行。P1 G1 报告需据此写明 Linux「未验证」。
- **反重放未接线**：`ReplayGuard`（P1-1 已实现）依赖 schema 中的 `seq` 字段，当前协议 schema 无该字段，故 P1-3 明文通道不含反重放；归 P1-4 处理。
- **安全层是装饰器**：本阶段为明文 `MessageChannel`；TLS 1.3 + SRP-6a + SPKI 固定由 P1-4 包成同一 `Channel` 接口的 `SecureChannel`（任务书 D1），不改动本层接口。
- **未在本报告范围**：30min / 8h 长稳（句柄/RSS/fps/frame gap）、干净验收机 DXGI 复测、SolidWorks 真应用可见性矩阵——均需独立 HIL 会话，见 `reports/stage-c-gcad0-realtime.md` 与 `reports/TEMPLATE-stage-c-longrun.md`。

## 7. 结论

P1-3 的实现、单测、端到端 smoke 与三重反证全部成立，任务书 §P1-3 的验收命令在重建后全部通过。**P1-3 收口**；唯一功能性遗留（Linux socket）已按裁决进 P2，不构成 P1-3 阻塞。
