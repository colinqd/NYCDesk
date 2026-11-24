# E6「对端不读」注入取证（channel 级）

- 时间：2026-11-24 09:33（Asia/Shanghai）
- 背景：`coord/status.md` §22.4 / G1 出口清单里 E6 的「对端不读注入」一直记为未做；
  30 分钟长稳按 §12 推迟 P2，本轮只补**不依赖墙钟时间**的确定性注入。
- 结论：sender 侧已有语义（有界队列 + 写失败判链死 + 未写字节丢弃）被单测钉住，ctest 25/25。

## 1. 注入方式

`tests/native/fake_socket.hpp` 增加 `SetSendStalled(true)`：`Send` 直接返回 `Status::Timeout`
且**不消耗任何字节**，等价于真实 TCP 发送缓冲被写满（对端不读）后 `send` 超时。

新增用例 `channel_stalled_peer_bounds_queue_and_drops_unsent`（`tests/native/channel_test.cpp`）：

1. `send_queue_limit_bytes = 100`，第一条 60B 消息（帧 64B）入队成功；
2. 第二条在写出前入队 → `Busy`，`send_rejected = 1`：**内存有界，不无限堆积**；
3. `Tick(0)` → `Timeout`：写不出去即判链死（`MakeConnectedChannel` 无拨号能力 → `Closed`）；
4. `messages_sent = 0`、`bytes_sent = 0`，且 `a_to_b` 线缆为空：未写出的字节**丢弃、不虚报**；
5. 关闭后的 `Tick` 返回 `Ok`，不空转。

## 2. 原始输出

| 文件 | 命令 | 结果 |
|---|---|---|
| `ctest.log` | `ctest --test-dir build/native --output-on-failure` | **25/25**，`channel` 15 例全绿（含新增 1 例） |
| `runall.log` | `python tools/ci/runall.py` | 5/5 PASS（gen/dup/boundary/contract/secret/metrics） |
| `dupcheck.log` | `python tools/ci/dupcheck.py` | PASS `3750/229202`（1.6361%，abs 3750/4000） |

## 3. 口径

- 「对端不读」只在 **channel 级**覆盖（确定性、无 sleep）；进程级 HIL（暂停 host 进程后真实 socket 写满、
  RSS 上限）仍属于 P2 长稳范畴，本轮不记为通过。
- 30 分钟长稳仍按 §12/D-005 推迟；G1 出口结论不变（E9 与签字仍 BLOCKED-EXTERNAL）。
