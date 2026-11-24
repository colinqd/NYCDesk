# R-12 背压与存活判定取证（2026-11-24 10:45）

## 1. 问题

`Channel::Tick` 在 rx 队列满时主动停读（无损背压），但存活判定仍按「收到字节」计时。
队列持续满时读不到新字节，`heartbeat_ms × heartbeat_miss` 后链路被误判死亡并重连；
恢复消费后，`last_rx_ms_` 还停在旧时刻，会立刻再次判死。

## 2. 修复

`native/common/src/transport/channel.cpp` 在心跳之后、判死之前加：

```cpp
// 无损背压（R-12）：rx 队列满时我们主动停读，对端会被 TCP 窗口拖慢，
// 这段时间「没收到字节」是预期行为，不能据此判链死；把存活计时前移，
// 等应用把队列消费下去后从当前时刻重新计时。
if (rx_queue_.size() >= config_.rx_queue_limit_messages) {
  last_rx_ms_ = now_ms;
  return Status::Ok;
}
```

- 心跳仍照常发送（在判死分支之前），对端不会把本端判死。
- 队列降回上限以下后，下一次 Tick 正常 `Pump` 并刷新 `last_rx_ms_`。
- 语义边界：应用**永不**消费导致队列永久满时，本端也不再判死——此时是应用卡死，
  由上层超时/看门狗处理，而不是链路层制造一次无意义的重连。

## 3. 判别性验证

`channel_full_rx_queue_is_not_a_dead_link`：队列上限 1，塞 2 条，30 秒不消费。

| 版本 | 结果 |
|---|---|
| 临时移除修复（仅本地验证，未提交） | **9 处断言失败**（9000ms 起 `Tick` 返回 Timeout / 状态 Closed） |
| 恢复修复 | 16/16 channel 用例通过，`timeouts=0`，30 秒后仍 `Open` |

## 4. 原始输出

| 文件 | 命令 | 结果 |
|---|---|---|
| `ctest.log` | `ctest --test-dir build/native --output-on-failure` | **25/25**（8.97s） |
| `runall.log` | `python tools/ci/runall.py` | 5/5；dup `3750/230160`（0.016293）、secret 0、contract 21、boundary 0 |
| `win_media_build.log` | `build/coord-tmp/build_win_media_lf.sh` | MSVC `/W4 /WX` 零告警，`nycdesk_host.exe` 链接通过 |

## 5. 边界

- 未改协议、未改阈值（`heartbeat_ms=3000`、`heartbeat_miss=3` 保持不变）、未动 TLS（R-11 仍待评审）。
- 仅影响「队列已满」这一状态下的判活，正常空轮询仍按原逻辑判死。
