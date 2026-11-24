# W1.3 会话双向化 —— 任务清单（tasks）

> 依赖：本目录 `spec.md` 获批后按顺序执行；未经批准不动代码。

- [x] **T1 构建接线**
  - `native/common/CMakeLists.txt`：源码列表加 `src/session/input_grant.cpp`、`src/session/peer_session.cpp`。
  - `native/CMakeLists.txt`：测试源加 `input_grant_test.cpp`、`peer_session_test.cpp`；`foreach(suite ...)` 加 `input_grant`、`peer_session`、`peer_media`。
  - 验证：`cmake -S native -B build/native` 重新配置成功。

- [x] **T2 InputGrant**
  - 新建 `native/common/include/nycdesk/session/input_grant.hpp`、`native/common/src/session/input_grant.cpp`。
  - 严格按 `spec.md` §3 的枚举/签名/行为表/审计语义实现，无额外状态。
  - 新建 `tests/native/input_grant_test.cpp`，6 个用例（§6.1）全绿。

- [x] **T3 PeerSession 核心**
  - 新建 `native/common/include/nycdesk/session/peer_session.hpp`、`native/common/src/session/peer_session.cpp`。
  - 实现 §4：版本校验、Start、Pump 分派、媒体按 `stream_id` 分流到每方向 `VideoReceiver`、入站 Input 租约门控、每方向独立释放（Bye/Closed/Silent）、SendInput/SendBye。
  - 新建 `tests/native/peer_session_test.cpp`，9 个用例（§6.2，`peer_session_*` + `peer_media_*`）全绿。

- [x] **T4 host_runner 薄壳化**
  - 用 `PeerSession`（auto_active=true、grant_required=false、local_role=Host）替换手工 `PollMessage/ClassifyMessage` 循环；保留 `input_rx`/`input_stats`/`video_tx`/`host done` 输出与 3s 释放语义。
  - 验证：`smoke-transport.sh`、`smoke-e2e-srp.ps1` 不改脚本通过。

- [x] **T5 client_runner 薄壳化**
  - 视频接收路径改用 `PeerSession`（auto_active=true、local_role=Client）与 `TakeFrame(kDirectionHostToClient)`；`video_progress`/`video_rx` 的 dropped/assemble_errors 改读 `MediaStats`。
  - Input 回声路径与 Bye/drain 保持不变。
  - 验证：`smoke-video-e2e.ps1` 不改脚本通过。

- [x] **T6 全量验证与证据**
  - `python protocol/codegen/gen.py --check` → 0。
  - `cmake --build build/native` + `ctest --test-dir build/native --output-on-failure` → 28/28。
  - 三个 smoke 脚本原始输出；无法执行记 `BLOCKED-EXTERNAL` + 解锁条件。
  - 输出落 `reports/evidence/w1-3-session/20261124/`。

- [x] **T7 收尾（不提交）**
  - `DOC/STATUS.md` 更新会话层状态。
  - `coord/status.md` §38 追加（先解除只读，写后恢复只读）。
  - 报告：契约清单 + ctest/脚本输出 + 下游须知（`grant_required=false` 的翻默认条件）。

## 验收门（全部满足才算完成）

1. ctest 28/28，含 `input_grant`、`peer_session`、`peer_media`。
2. 三个既有 smoke 脚本零改动通过。
3. 反证用例能真正失败（无租约注入、过期租约、版本不符、双方向串流）。
4. 无 `git commit`；未改 `protocol/**` 与 `coord/**`（§38 除外）。
