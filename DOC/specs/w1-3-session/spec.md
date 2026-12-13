# W1.3 会话双向化 —— 规格（spec）

- 状态：待批准（批准后才开始改代码）
- 依据：`DOC/plan/agent-task-cards.md` 卡 W1.3、`coord/decisions.md` D-047…D-054
- 基线：HEAD `7373cad`（W1.1/W1.2 已落地，schema v3 / protocol_version=2）

---

## 1. 现状与结论（已读代码后确认）

| 事实 | 位置 | 影响 |
|---|---|---|
| 会话驱动仍是单向：`RunHost` 自己 `PollMessage → ClassifyMessage → Input/Bye`，`RunClient` 自己收回声/收视频 | `native/common/src/session/host_runner.cpp:425-541`、`client_runner.cpp:504-592` | 需要抽 `PeerSession`，让两侧共用一套消息分派/媒体分流/释放触发 |
| 无 `InputGrant`、无 `PeerSession` | `native/common/include/nycdesk/session/` 下只有 host/client runner 与 srp | 两个新组件均为新建 |
| `hello.version` 目前只在握手消息里写，不校验 | `srp_handshake.cpp`（D-053/F-05 已确认） | `PeerSession::Negotiate` 必须真正校验并拒旧端 |
| `MediaHeader` 已有 `stream_id`@16（20 字节），`media::VideoReceiver` 已按 `FrameAssembler` 组帧并带统计 | `protocol_gen.hpp:965-979`、`media/video_wire.hpp:52-75` | 媒体分流直接复用 `VideoReceiver`，不重写组帧 |
| 三个 smoke 脚本都不发 hello/start，也不发 Grant | `tools/test/smoke-transport.sh`、`smoke-e2e-srp.ps1`、`smoke-video-e2e.ps1` | Runner 集成必须默认 `auto_active=true`、`grant_required=false`，否则既有脚本必红 |
| `native/common/CMakeLists.txt` 的源码清单不含新文件 | `native/common/CMakeLists.txt:9-38` | **卡片的允许写清单漏了这一处**：不加两行源码，新组件无法被链接。见 §7 请求 |

---

## 2. 交付物与写入清单

### 2.1 新建

| 文件 | 内容 |
|---|---|
| `native/common/include/nycdesk/session/input_grant.hpp` | `GrantOutcome` / `GrantAuditEvent` / `InputGrant` |
| `native/common/src/session/input_grant.cpp` | 租约状态与审计事件实现 |
| `native/common/include/nycdesk/session/peer_session.hpp` | `PeerSessionConfig` / `SessionPhase` / `ReleaseCause` / `PeerSession` |
| `native/common/src/session/peer_session.cpp` | 双向 pump、JSON/媒体分派、版本校验、每方向释放、租约门控 |
| `tests/native/input_grant_test.cpp` | 6 个反证用例（`input_grant_*`） |
| `tests/native/peer_session_test.cpp` | 协议/租约用例（`peer_session_*`）+ 媒体分流用例（`peer_media_*`） |

### 2.2 修改

| 文件 | 改动（仅此） |
|---|---|
| `native/common/src/session/host_runner.cpp` | 用 `PeerSession` 替换手工 `PollMessage/ClassifyMessage` 循环；`input_rx`、`input_stats`、`video_tx`、`host done` 输出与退出码保持不变 |
| `native/common/src/session/client_runner.cpp` | 视频接收路径改用 `PeerSession` 的媒体分流（`kDirectionHostToClient`）；`video_rx/video_progress/video_quality` 输出与退出码保持不变；Input 回声路径不动 |
| `native/CMakeLists.txt` | 测试源加两个 `.cpp`；`foreach(suite ...)` 加 `input_grant`、`peer_session`、`peer_media`（24+3+`all_suites`=28） |
| `native/common/CMakeLists.txt` | 源码列表加 `src/session/input_grant.cpp`、`src/session/peer_session.cpp`（**超出卡片允许写清单，见 §7**） |

不写：`protocol/**`、`coord/**`、`tools/**`、`DOC/STATUS.md`（收尾阶段单独处理）。

---

## 3. InputGrant 契约（冻结）

```cpp
namespace nycdesk::session {

enum class GrantOutcome : std::uint8_t {
  Ok = 0,           // 获得/持有有效租约
  Busy = 1,         // Grant：该方向已有未过期、未撤销租约
  GrantDenied = 2,  // Accept：该方向没有租约，或 holder 不匹配，或已撤销
  LeaseExpired = 3, // Accept：租约存在但 now_ms >= expires_at_ms
  Revoked = 4,      // Revoke：本次调用确实撤销了一个有效租约（重复调用返回 Ok）
};
const char* GrantOutcomeName(GrantOutcome outcome) noexcept;

enum class GrantAuditKind : std::uint8_t { Granted, Denied, InputDenied, LeaseExpired, Revoked };
struct GrantAuditEvent {
  GrantAuditKind kind;
  std::string direction;
  std::string holder;
  std::uint64_t at_ms;
};

class InputGrant {
 public:
  // 申请/覆盖租约。字段 grant_id/direction_hint/holder 为空 -> InvalidArgument（无副作用）。
  GrantOutcome Grant(const protocol::Grant& lease, std::uint64_t now_ms);
  // 校验某方向此刻能否注入。holder 为空表示只校验方向。
  GrantOutcome Accept(std::string_view direction, std::string_view holder, std::uint64_t now_ms);
  // 幂等：未知/已撤销 id 返回 Ok；本次真正撤销才记 Revoked 审计。
  GrantOutcome Revoke(std::string_view grant_id, std::uint64_t now_ms);
  bool HasActive(std::string_view direction, std::uint64_t now_ms) const;
  const protocol::Grant* Find(std::string_view direction) const;
  const std::vector<GrantAuditEvent>& audit() const;
};
```

行为表：

| 操作 | 前置 | 结果 | 审计 |
|---|---|---|---|
| `Grant(g)` | 同方向存在未过期且未撤销租约 | `Busy`，原租约不变 | `Denied` |
| `Grant(g)` | 无租约 / 已过期 / 已撤销 | `Ok`，覆盖为该租约 | `Granted` |
| `Accept(d,h)` | 无租约 | `GrantDenied` | `InputDenied` |
| `Accept(d,h)` | 已撤销 | `GrantDenied` | `InputDenied` |
| `Accept(d,h)` | `now >= expires_at_ms` | `LeaseExpired` | `LeaseExpired` |
| `Accept(d,h)` | holder 非空且不匹配 | `GrantDenied` | `InputDenied` |
| `Accept(d,h)` | 有效且 holder 匹配 | `Ok` | 不新增 |
| `Revoke(id)` | 命中未撤销租约 | `Ok`（租约标记 revoked） | `Revoked` |
| `Revoke(id)` | 未知 / 已撤销 | `Ok` | 不新增 |

`expires_at_ms == 0` 约定为「无到期时间」：只要未撤销就一直有效。

---

## 4. PeerSession 契约（冻结）

### 4.1 常量与类型

```cpp
inline constexpr const char* kDirectionHostToClient = "host_to_client"; // stream_id = 1（0 也归此方向）
inline constexpr const char* kDirectionClientToHost = "client_to_host"; // stream_id = 2

enum class SessionPhase : std::uint8_t { Idle, Negotiating, Active, Closed };
enum class ReleaseCause : std::uint8_t { Bye, ChannelClosed, SilentTimeout, LocalClose };

struct PeerSessionConfig {
  protocol::Role local_role{protocol::Role::Host};
  std::string local_holder{"local"};
  // 兼容既有 runner/smoke：不跑 hello/start 也视为 Active（默认 false，runner 传 true）。
  bool auto_active{false};
  // 是否强制入站 Input 必须持有租约（默认 false；单元测试传 true）。
  bool grant_required{false};
  std::uint32_t silent_release_ms{3000}; // 与 host_runner 现行 3s 一致
};

struct ReleaseEvent { std::string direction; ReleaseCause cause; std::uint64_t at_ms; };
```

### 4.2 类

```cpp
class PeerSession {
 public:
  using InputHandler = std::function<Status(const protocol::Input&, const std::string& direction)>;
  using ReleaseHandler = std::function<void(const ReleaseEvent&)>;

  PeerSession(transport::Channel& channel, Clock& clock, PeerSessionConfig config);

  Status Negotiate(const protocol::Hello& peer_hello); // 版本校验
  Status Start(const protocol::Start& start);          // roles/active_direction
  void ActivateLegacy();                               // auto_active 用

  Status Pump();                                       // Tick + 分派全部待收消息
  Status SendInput(const protocol::Input& input);      // 本地发出（受租约约束）
  Status SendBye(const protocol::Bye& bye);

  bool TakeFrame(const std::string& direction, std::vector<std::uint8_t>* assembled,
                 protocol::MediaHeader* header);
  // 返回值是副本（optional）：全量现在是按流求和出来的视图，没有可指的存储。
  std::optional<media::VideoRecvStats> MediaStats(const std::string& direction) const;
  std::optional<media::VideoRecvStats> MediaStats(const std::string& direction,
                                                  std::uint8_t stream_id) const;

  InputGrant& grant();
  SessionPhase phase() const;
  const std::string& last_error_code() const; // 版本拒绝时为 "VERSION_UNSUPPORTED"
  bool peer_bye() const;
  std::uint64_t input_applied() const;
  std::uint64_t input_denied() const;
  const std::vector<ReleaseEvent>& releases() const;

  void SetInputHandler(InputHandler handler);
  void SetReleaseHandler(ReleaseHandler handler);
  void Close();
};
```

### 4.3 行为

1. **版本校验（修 F-05）**：`Negotiate` 时 `peer_hello.version != protocol::kProtocolVersion` → `last_error_code_="VERSION_UNSUPPORTED"`、`phase=Closed`、`channel.Close()`、返回 `Status::NotSupported`。`Pump` 收到 JSON 里同时含 `version` 与 `platform` 的消息也走这条路径。
2. **Start**：解出 `roles`、`active_direction` 并记录；`phase=Active`，按 `active_direction=="both"` 或 roles 同时含 `Host`/`Client` 视为双向（均记录，默认双向可用）。
3. **双向 pump**：
   - 每轮先 `channel.Tick(now_ms)`，再循环 `PollMessage` 直到 `NotFound`。
   - `LooksLikeMediaPacket` → `UnpackMediaHeader` → 按 `stream_id` 选 `VideoReceiver`：1/0 → `host_to_client`，2 → `client_to_host`，其余 → `stream_<n>`；两方向各自组帧、互不共享缓冲。
   - 非媒体包按字段判别：`kind`→Input、`grant_id`→Grant、`code|reason`→Bye、`version+platform`→Hello、`session_id+role`→Start，其余计 `dropped_`。
4. **入站 Input**：方向 = 本地为 Host 时 `client_to_host`，本地为 Client 时 `host_to_client`。`grant_required` 为真时先 `grant_.Accept(direction, holder, now)`：
   - 非 Ok → `input_denied_++`、记审计、丢弃，`Pump` 仍返回 Ok；
   - Ok → `input_applied_++` 并调用 `InputHandler`。
   `grant_required=false`（runner 兼容模式）直接交给 handler。
5. **释放触发（每方向独立）**：
   - 收到 Bye：对两个方向各发一次 `ReleaseCause::Bye`，`peer_bye_=true`，`phase=Closed`；**不主动 Close 通道**（调用方仍需 drain）。
   - `Pump` 发现 `channel.state()==Closed`：两个方向各发一次 `ChannelClosed`（已发过的方向不重复）。
   - 静默：某方向一旦有过入站活动（媒体包/归属该方向的 Input/Grant），记录 `last_rx_ms_[dir]`；`now - last_rx >= silent_release_ms` 且未发过 → 该方向发一次 `SilentTimeout`。从未有活动的方向不触发（避免启动即误报；链路死亡由 Channel 心跳负责）。
   - `Close()`：两个方向 `LocalClose`，幂等。
6. **SendInput**：`phase!=Active` → `InvalidArgument`；`grant_.Accept(方向, local_holder, now)` 非 Ok → `Status::Busy`（拒绝发送并记审计）；Ok → 编码后 `SendMessage`。
7. **SendBye**：编码后入队；不改变本地 phase（由调用方决定何时 Close）。

---

## 5. Runner 集成细则（保持既有输出语义）

### 5.1 `host_runner.cpp`

- 建 `PeerSession session(*channel, clock, {local_role=Host, auto_active=true, grant_required=false})`。
- 设置 `InputHandler`：执行 `config.echo_input` 打印 `input_rx <EncodeInput(input)>`、`pipeline.Apply`、`pipeline.Flush`、`config.echo` 回发、`++handled`。
- 设置 `ReleaseHandler`：映射到现有 `release_all(...)`（Bye→SessionClosed，其余→ChannelLost）。
- 主循环变成：`session.Pump()` + `pump_video()` + 检查 `handled>=max_messages` / `session.peer_bye()` / `channel->state()==Closed`；其余统计与 drain 不动。
- 删除 runner 内的 `ClassifyMessage`；`NullInputBackend`、编码器、捕获、视频发送全部保留。

### 5.2 `client_runner.cpp`

- `RunVideoClient` 内建 `PeerSession session(channel, clock, {local_role=Client, auto_active=true})`。
- 每轮 `session.Pump()`，用 `session.TakeFrame(kDirectionHostToClient, ...)` 解码；`video_progress`/`video_rx` 的 `dropped/assemble_errors` 改读 `session.MediaStats(kDirectionHostToClient)`（数值语义不变）。
- 退出时的 Bye 与 300ms drain 保持不变；Input 回声路径（`RunClient` 后半段）不动。

### 5.3 兼容性红线

- 三个 smoke 脚本零改动；stdout 关键行格式不变：`port=`、`srp_ok`、`input_rx`、`input_stats`、`video_tx`、`video_progress`、`video_rx`、`video_quality`、`host done` JSON、`client done` JSON。
- 既有 25 个 ctest 条目语义不变。

---

## 6. 测试矩阵（反证优先）

### 6.1 `tests/native/input_grant_test.cpp`（套件 `input_grant`）

1. `input_grant_accept_after_grant_ok`
2. `input_grant_conflict_busy`（未过期租约再 Grant → Busy，原 holder 不变）
3. `input_grant_no_lease_denied_with_audit`（Accept → GrantDenied，审计含 `InputDenied`）
4. `input_grant_expired_lease_rejected`（now=expires_at → LeaseExpired，审计含 `LeaseExpired`）
5. `input_grant_revoke_idempotent`（两次 Revoke 均 Ok，审计 `Revoked` 仅 1 条；撤销后 Accept → GrantDenied）
6. `input_grant_regrant_after_expiry_ok`（过期后新 holder 可 Grant → Ok）

### 6.2 `tests/native/peer_session_test.cpp`

套件 `peer_session`：

1. `peer_session_rejects_old_version`（Hello.version=1 → `NotSupported`、channel Closed、`last_error_code=="VERSION_UNSUPPORTED"`）
2. `peer_session_bye_releases_both_directions`（对端发 Bye JSON → Pump 后 releases 含两个方向、cause=Bye）
3. `peer_session_input_without_grant_denied`（grant_required=true；对端发 Input → `input_denied()==1`、handler 未调用、审计含 `InputDenied`）
4. `peer_session_input_after_grant_applied`（先 Grant 再 Input → handler 调用 1 次）
5. `peer_session_send_input_without_grant_busy`（本地无租约 SendInput → `Status::Busy`）
6. `peer_session_channel_closed_releases_both`（对端 socket Close → Pump 后两方向各 1 次 ChannelClosed）

套件 `peer_media`：

7. `peer_media_two_directions_interleaved`（stream 1/2 各 3 帧交替送入，Pump 后两方向分别取到 3 帧且内容不交叉）
8. `peer_media_stream_demux_stats`（`MediaStats(dir).frames` 分别为 3/3，`dropped==0`）
9. `peer_media_silent_direction_releases_after_activity`（方向 A 先有 1 帧，再推进 FakeClock >3000ms → 仅 A 收到 SilentTimeout；B 无事件）

测试使用 `tests/native/fake_socket.hpp` 的 `FakeSocketPair` + `MakeConnectedChannel` + `FakeClock`，不 sleep、不占端口。媒体包用 `protocol::PackMediaHeader` + 原始 payload 手工拼（`LooksLikeMediaPacket` 要求首字节 = 2）。

---

## 7. 需要批准的偏差

1. **`native/common/CMakeLists.txt` 需加 2 行源码**。卡片允许写清单只提到 `native/CMakeLists.txt（只加新测试目标）`，但没有这两行，`input_grant.cpp` / `peer_session.cpp` 无法进入 `nycdesk_common`，`host_runner` 也无法链接。改动即：
   ```cmake
   src/session/input_grant.cpp
   src/session/peer_session.cpp
   ```
2. **Runner 默认不强制租约**（`grant_required=false`）。原因：三个 smoke 脚本的 client 不发 `Grant`，若默认 true 会全部变红，与「不改脚本仍通过」冲突。租约语义由单测以 `grant_required=true` 证明；三端同批升级后再把 runner 默认翻为 true（记入下游须知）。
3. **第三方清理**：不新增任何文档；本 spec/tasks 是 Spec 模式要求的产物。

---

## 8. 验证与证据

```bash
python protocol/codegen/gen.py --check
cmake --build build/native
ctest --test-dir build/native --output-on-failure          # 期望 28/28
bash tools/test/smoke-transport.sh                          # 需先有 build/win_media
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/smoke-e2e-srp.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/smoke-video-e2e.ps1
```

- 证据目录：`reports/evidence/w1-3-session/20261124/`（ctest 输出、三个脚本原始输出、`git diff --stat`）。
- 任一项无法执行（如本机无 `build/win_media`）记 `BLOCKED-EXTERNAL` + 解锁条件，不写通过。
- 不 git commit，等用户指令。

---

## 9. 出口

- 新增/变更契约清单（本文件 §3/§4 的签名与状态码）。
- ctest 28/28 原始输出。
- 三个 smoke 脚本原始输出。
- 下游须知：runner 当前 `grant_required=false`；三端升级后应翻为 true，否则「无租约注入拒绝」仅在单测路径生效。
