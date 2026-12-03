# 传输 / 会话 / 安全面 审查（2026-12-03）

> 基线 `c70b0637`（`protocol_version=2 / schema_rev=22`）。范围：`native/common/`（session、
> media 的传输部分、signal、transport、camera、unlock、file_transfer）、`server/signaling/`、
> `protocol/schema/`、`docs/session-channels.md`、`docs/relay.md`。
>
> 只读审查：没有改任何产品代码。本文每条都能被照着做；`不能删就别加开关` 那条纪律在这里的
> 落点是——凡是我给出的修法，都优先选择"删掉一段代码/去掉一条隐式路径"。
>
> **本文与既有文档的关系**：`docs/session-channels.md` §2.3（周期性完整状态同步）、
> §3（光标通道）都是 **[已设计]**，本文不把它们当缺陷重提；今天刚合的
> 三件事（放大平移回缩、信令心跳退避重连、viewport ack 由真实几何生成）**不作为问题列出**，
> 但第 1、6 节里指出了它们各自**留下的边界**——那不是"没修好"，是"修完之后的下一步"。
> 已登记的未解项（Android 绝对落点、Linux 摄像头采集、WebRTC、长稳 RSS 判据、E9 外审）
> 不在本文范围。

---

## 0. 一句话结论

这条链路上**最贵的错误不是"某条消息发错了"，而是"会话/链路状态和注入状态被绑在同一根
判据上"**：3 秒无输入就会真的把用户按着的鼠标松开（1.1），而"只释放一次"的闩锁又让真正
该释放的那一刻变成空操作（1.1）；同理，通道把"写不完"表达成"链路死了"，于是慢链路上一次
关键帧编码就能把输入压到秒级并把队列里未发出的点击一起丢掉（2.1）。安全侧不是缺护栏，
而是有两条护栏的**适用条件比文档读起来窄**（4.1 证书有效期不参与校验、4.2 认证失败与
服务失败共用一条退避，后者能被打成拒绝服务）。协议演进侧真正的雷是 `bye` 的负面判据：
**下一条带自由文本 `reason` 的消息会把老对端的会话直接关掉**（3.1），而这条路已经踩过三次。

---

## 1. 状态机与生命周期

### 1.1 [P0] 静默 3 秒会真的松开用户按住的键；而"只释放一次"的闩锁让会话结束时反而放不掉

- 证据：
  - `native/common/src/session/peer_session.cpp:159-165` —— `phase_ == Active` 时按
    `last_rx_ms_` 判 `silent_release_ms`，超时就 `Fire(direction, SilentTimeout)`。
  - `native/common/include/nycdesk/session/peer_session.hpp:78` —— `silent_release_ms{3000}`，
    `host_runner.cpp` / `client_runner.cpp` 都不覆盖它。
  - `native/common/src/session/peer_session.cpp:1125-1128`、`1149-1153`、`550-553` ——
    `Touch()` 只在「收到媒体包 / Input / Text / 带 direction_hint 的 Grant」时发生。
  - `native/common/src/session/peer_session.cpp:727-741` —— `session.video_feedback`（1 Hz，
    客户端→宿主）**不调用 `Touch`**，所以它不能给这个方向续命。
  - `native/common/src/session/host_runner.cpp:204-216` —— `release_all` 用 `released` 布尔
    闩锁保证"只释放一次"。
  - `native/common/src/session/host_runner.cpp:2519-2526` —— 所有 Release 事件（含 Bye、
    致命错误、通道丢失）都走同一个 `release_all`。
- 根因：`SilentTimeout` 的语义是**链路活性**（防半开 socket），但它的处置被接到了
  **注入状态**（`ReleaseAll`）上。这两个是不同的事实：一条 3 秒没人发输入的链路仍然是活的，
  而它上面按着的鼠标键是真的按着。同时 `released` 闩锁是"为了别重复放键"，结果把
  「静默超时先放一次」和「会话真正结束再放一次」合并成了同一次——先发生的那次赢了。
- 影响：
  1. 交互会话里，用户**按住**左键拖拽但手停 3 秒（拖滚动条、拖窗口边缘、按住 Shift 框选
     不动鼠标），远端就会收到 `ReleaseAll`，抓取断掉。用户感知是"拖到一半掉下来了"。
  2. 这个闩锁**几乎每个会话都会被提前吃掉**：`last_rx_ms_` 里没有条目就不会判超时，所以
     用户点一下（建立条目）之后静止 3 秒就触发一次 `ReleaseAll`（此刻没按键，所以看不出
     异常），配额就此用掉——之后真正的会话终点那次释放不再发生。
  3. 之后用户开始用键鼠，会话以 Bye 正常结束 → `release_all` 变成 no-op → **此刻按下的键
     留在被控机上不抬起**。这正是 COL-86 那台"连续 aaaa…"的入口形态，只是触发条件换成
     了"先静默过一次"。
- 修法（能删就删，不新增开关）。**改动只在 `host_runner.cpp` 这一侧**：
  `PeerSession` 继续如实上报 `SilentTimeout`（`peer_session_test.cpp:619` 那条
  `peer_media_silent_direction_releases_after_activity` 是有效契约，不动它）。
  - `SetReleaseHandler` 的判据从"任何 cause 都放键"收窄为
    `Bye / PeerError / ChannelClosed / LocalClose`；`SilentTimeout` 只记一行日志。
    若确实要保留"客户端失联就放键"，那是**独立的**离线策略，判据必须是
    "该方向持续无流量 **且** 有按住物"，不能复用 3 秒静默。
  - 删掉 `released` 闩锁：`InputPipeline::ReleaseAll` 已经幂等
    （`input_pipeline.cpp:429-437`），重复调用不会多计数，闩锁只是把"该放的那一次"吃掉。
- 工作量：S（一处条件收窄 + 删一个布尔）
- 验证：
  - 新增 host 侧单测（`tests/native/session_recovery_test.cpp` 已有宿主夹具）：喂一条 Input
    → 推进 3.05 s → 断言 `pipeline.stats().release_all_count == 0`；再发 Bye → 断言
    `release_all_count == 1`。
  - 反向断言（防"什么都不做也叫修好"）：同样的输入下把 `SilentTimeout` 换回放键路径，
    断言上面的用例会红。
  - 真机判据：按住左键拖窗口，中途停顿 10 s，窗口不松手；松手后 `input_stats` 的
    `release_all=0`。

### 1.2 [P2] 生命周期出口共 6 条，其中 4 条跳过 drain 与 `{"host":"done"}` 摘要行

- 证据：`native/common/src/session/host_runner.cpp:2680-2690`（stop_requested 直接 return）、
  `2822-2846`（echo 失败 / peer_bye / 通道关闭都直接 return）、`2849-2873`（只有"跑满
  `max_messages`"走 300 ms drain + `host done` 摘要行）。
- 根因：drain 与摘要行是后来为"对端 Bye 前后最后一条消息别被 RST 冲掉"加的
  （`2849-2856` 的注释），但只补在了 break 出口上。
- 影响：`return` 的 4 条（外部停、回声失败、**对端 Bye**、通道关闭）既不做 300 ms drain，
  也不打 `{"host":"done","handled":…,"reached":…}` 摘要行。其中 **Bye 是最常见的正常结束**，
  于是长稳脚本按 `host done` 统计"收到多少条/发出多少条"时，恰好漏掉最典型的那一类会话；
  同时最后的 `input_stats` 终值有概率被对端记成 `IoError`（RST），排障时"最后一条消息丢了"
  与"对端没发"分不开。
- 修法：把 drain + 摘要行提到一个 `FinishSession(reason)` 里，六条出口统一调用；
  或者更省——在 `RunHost` 末尾（唯一 return 之前）统一做，用 `goto`-free 的 lambda。
- 工作量：S
- 验证：假通道在 Bye 后立刻关 socket，断言 host 侧仍写完了 `{"host":"done",...}` 且
  `messages_sent` 计数与实际发出条数相等。

### 1.3 [P2] 宿主 `--serve` 与 `--via-relay` 同时给时，中继再授权循环永远到不了

- 证据：`native/host/main.cpp:1721-1752`（`if (serve_forever) { while (true) ... }` 不 break）、
  `1755-1772`（`for (served...; via_relay && relay_reauth; ...)` 在 serve 循环**之后**）。
- 根因：两段"接着跑"的循环是先后加的，没有定义同时成立时的语义。
- 影响：`--serve --via-relay` 时，第一条会话结束后回到 `while(true)`，用**已经用掉的票**
  重新 `DialRelay`，被中继按 `replay` 拒，于是无限重试 + 退避；`relay_reauth` 那条正确的
  重授权路径一行都跑不到。日志上是"中继接入失败（... reason=replay）"每 5 秒一次。
- 修法：二选一写死——`--serve` 与 `--via-relay` 互斥则启动即拒绝（一行 `InvalidArgument`），
  或让 serve 循环里在 `via_relay` 时也走 `obtain_relay_grant()`。前者更符合"删路径"。
- 工作量：S
- 验证：同时给两个参数启动 → 立即退出码 2 并打印原因；或中继模式下会话结束能拿到第二张票
  （`relay_reauth` 行出现）。

---

## 2. 并发

### 2.1 [P0] 写 socket 是"整块一次性、可阻塞 5 秒、超时即判死"：慢链路上输入被压到秒级，未写出的点击会被一起丢掉

- 证据：
  - `native/common/src/transport/net_socket.cpp:38-66` —— `Send` 循环到**整块写完**；
    `kWouldBlock` 时 `wait(writable, send_timeout_ms_)`，超时返回 `Timeout`。
  - `native/common/src/transport/channel.cpp:241-259` —— `FlushLocked` 一次把整个
    `tx_buf_` 交给 `Send`；失败即 `LinkLostLocked`。
  - `native/common/src/transport/channel.cpp:319-342` —— `LinkLostLocked` **清空 `tx_buf_`**
    （含没发出去的输入），并回到 Connecting。
  - `native/common/src/transport/channel.cpp:353` —— `tx_offset_` 恒为 0：部分写的机制
    写好了但从未接通（`SendMessage:73` 还在用它算 `queued`）。
  - `native/common/src/session/peer_session.cpp:139-153` —— `Pump()` **先** `channel_.Tick()`
    **再** `PollMessage()`：写阻塞 ⇒ 读推迟 ⇒ 同一拍里输入进不来。
  - 上限：`kMaxMessageBytes = 1 MiB`（`protocol_gen.hpp:28`）⇒
    `send_queue_limit_bytes = 4 MiB`（`channel.hpp:65`）。
- 根因：`send_queue` 的"让路"只在**入队时**限制字节数（`send_queue.hpp:73-96` 的
  `channel_queue_limit_bytes`），而真正写 socket 的那一跳仍然是"全量或错误"。于是"写不完"
  这件事在实现里的唯一表达方式是失败 + 断链，而不是"这一拍先写这么多"。
- 影响：24 KB/s 链路上写一颗 169 KB 的 IDR，`FlushLocked` 会**在会话线程里一路阻塞到整块
  写完**（内核缓冲填满 → `wait(writable, 5000)` → 对端每读走一点就再写一点，整块要 7 s 的
  链路时间）。具体后果分两条：
  - 这段时间 `PollMessage` 不跑（`Pump` 先 `Tick` 再读），用户点击/移动被推到秒级——正是
    session-channels §1 要消灭的队头阻塞，只是发生在了更下面一层；
  - 只要有一次 5 s 内**完全**拿不到可写（对端读端卡住、或对端进程被挂起），就
    `LinkLostLocked`：**缓冲区里已在排队的输入被整批丢弃**，宿主侧会话结束并重新 accept
    （客户端看到"会话断开"）。
- 修法（用现成的死机制，不加开关）：
  - `FlushLocked` 改为"每拍最多写 `max_bytes_per_flush`"：把 `socket_->Send(整个 span)`
    换成一次非阻塞 `send`（新增 `Socket::SendSome`，或把 `Send` 的 wait 预算传 0），
    成功写多少就推进 `tx_offset_` 多少，剩下下一拍继续。`tx_offset_` 已经是为这件事存在的。
  - 断链判据只保留 rx 静默（`channel.cpp:155-162` 已有），不再由"写超时"触发。
  - 收益是双重的：输入不再排在整块视频后面，慢链路也不再被当成坏链路。
- 工作量：M（`Socket` 加一个方法 + `FlushLocked` 重写 + 假 Socket 背压测试）
- 验证：
  - 假 Socket（`tests/native` 已有 socket 假后端）每次只接受 1 KB：断言 (a) 单次 `Tick`
    耗时 < 5 ms；(b) 一条 input 排在 141 个视频分片之后，仍在 ≤2 拍内写出；
    (c) `stats.reconnects == 0`、`stats.timeouts == 0`。
  - 真机：`--max-recv-kbps 24` 下拖动窗口 10 s，客户端输入到宿主的 `input_rx at_us` 差值
    p95 < 200 ms（现在是秒级）。

### 2.2 [P2] 两条写路径（`send_queue` 与 `channel->SendMessage`）同时存在，优先级只对其中一条生效

- 证据：`native/common/src/session/host_runner.cpp:1872-1873`（建 `SendQueue` 并挂到
  session）、`2581-2583` 与 `1060-1062`（视频/摄像头**直接** `channel->SendMessage`）、
  `2089`、`2137`、`2484`（input_stats / input_ack / 回声也是直写 channel）。
- 根因：`SendQueue` 是为"文件块 vs 视频 vs 输入"三路让路引入的；视频与摄像头在它之前就
  已经直写 channel，接线时没有回头统一。
- 影响：`docs/session-channels.md §2.2` 的"视频写能被小消息插队"只在**入队顺序**上成立，
  一旦视频分片进了 channel 缓冲，插队就失效——这就是 2.1 的上游成因。另外 `SendQueue`
  的 `video_` 车道实际只有摄像头之外的少量消息走（视频根本不走），车道统计会误导排障。
- 修法：视频也走 `send_queue_->Send(SendClass::Video, ...)`，把"分片不可再切"的粒度留在
  `SendEncodedFrame` 里（它本来就逐片 `SendMessage`）。这样 `ChannelBackedUp()` 与
  `defer_for_backpressure` 才管到视频。**这是把两条路径合并成一条，不是加开关。**
- 工作量：M（要动 `SendEncodedFrame` 的签名，让 `camera` 与桌面共用）
- 验证：注入 4 MiB 视频 + 1 条 input，断言 input 在 `SendQueue` 的 Reliable 车道被先写
  （`send_queue.stats().reliable.delay_p95_us` 不随视频积压增长）。

### 2.3 [P1] 未认证对端可以把宿主的 listen 循环按在退避里（端口是关的）

- 证据：`native/host/main.cpp:1740-1752` —— 非 Ok 就 `sleep(backoff_ms)`（200 ms 起翻倍，
  封顶 5000 ms）再重新 `OpenListener`；`native/common/src/session/srp_handshake.cpp:522-535`
  —— `FailHandshake` 返回 `Timeout` / `Internal`（非 Ok）。
- 根因：会话**失败率**与服务**可达性**共用同一条退避。`accept` 循环里 TLS 握手失败是
  `continue`（正确），但 SRP 失败是 `return`（离开 `RunHost`），于是进了 serve 退避。
- 影响：任何人周期性连一次并用错码（或制造 SRP 超时），宿主就停在退避里；**退避期间端口
  根本没开**，合法用户拿到的是连接被拒，界面显示"被控端不在线"。叠加：直连 SRP 上没有
  服务端那种 10 次/分钟限流，6 位码（10⁶）在局域网里是可磨的。
- 修法：
  - 认证失败不参与 serve 退避：`FailHandshake` 之后立刻回到 `accept`（学 TLS 握手失败那条
    分支），退避只留给"监听/资源"类失败。
  - 认证失败按**来源地址**计数并做指数延迟（延迟的是这一条连接的处置，不是 listen）。
- 工作量：M
- 验证：假客户端用错码连 20 次 → 断言 (a) 20 次都拿到 `AUTH_FAILED`；(b) 期间端口始终
  `accept`（第 21 次用正确码能连上）；(c) 日志里有按来源的失败计数。

### 2.4 [P2] `Channel::PumpLoop` 之类的跨线程读写在别的进程里也是同一类问题（已核，无新问题）

- 结论（不需要改）：信号客户端 `PumpLoop` 读 `socket_` 时**不持 `mu_`**
  （`signaling_client.cpp:126-131`），今天安全只是因为 `Dial()` 先 `Close()` 并 `join` 泵。
  这个不变量没有任何注释或断言钉住，一旦有人加"不关泵就换 socket"的优化就是 UB。
  建议在 `Dial` 入口加一行 `assert(!pump_active_ || !pump_.joinable())` 级别的显式检查
  （或在 `Dial` 里真的有 `Close()` 前置断言）——不新增逻辑，只是把隐式前提说出来。
- 工作量：S（一行断言 + 注释）

---

## 3. 错误语义：ack / reason 生成点逐个核对

先给全量清单（**这是本条要求的"把所有 ack/reason 的生成点列出来"**）：
`session.input_ack`（`host_runner.cpp:2127`）、`session.input_stats`（`2089`）、
`session.viewport_ack`（`1556-1581`）、`session.lock_screen_ack` / `privacy_screen_ack` /
`unlock_ack`（`host_runner.cpp:2309-2356`、`peer_session.cpp:868-958` 的兜底分支）、
`session.unlock_service_state`（`2360-2392`）、`session.camera_state`（`1912-1935` +
`peer_session.cpp:815-861`）、`file_accept`（信用与收妥两义，`file_transfer.cpp:934-945`、
`1004-1012`）、`session.error`（`peer_session.cpp:464-485`）、`session.bye`（`runner` 各处）、
`keyframe_request` / `video_feedback`（只发不收，`peer_session.cpp:235-265`）。

逐个核对的结论：**谎报已经被今天两处修法消掉了**（viewport ack 改由真实几何生成；
`camera_state` 在没有后端时如实回 `CAPABILITY_UNSUPPORTED` 而不是 `denied`）。剩下的三处
不一致如下。

### 3.1 [P1] `bye` 是"负面判据"：任何带自由文本 `reason` 的新消息都会被读成"会话结束"

- 证据：
  - `native/common/include/nycdesk/protocol_dispatch.hpp:104-121` —— `IsByeJson` 的判据是
    "有 `code` 或 `reason`，且不是 error、不是 keyframe_request"。
  - `protocol/schema/protocol.toml:559-567` —— `session.bye` 的字段**只有** `code` / `reason`，
    两者都非必填。
  - `protocol/schema/protocol.toml:1016-1019` —— `session.camera_stop` 为此把原因字段
    **改名**成 `detail`，注释里写明了"叫 reason 会被当成 BYE"。
  - `native/common/src/session/peer_session.cpp:565-569`、`1011-1013`、`1087-1092` ——
    三处注释分别记录 viewport_ack、keyframe_request、session.error 各被误判过一次。
  - `docs/session-channels.md:181` —— 已经设计好的 `session.cursor_fallback{baked, reason}`
    **正是下一个会踩雷的形状**。
- 根因：协议没有消息类型标签，只能按键集合嗅探；而 `bye` 用了"排他式"兜底判据，于是它
  成为所有"未被前面分支认领"的消息的默认归宿。每加一条消息都要记得插在 bye 之前——这条
  隐式约定没有任何地方能强制，注释已经记了三次事故。
- 影响：下一条带 `reason` 的消息（光标降级、或将来的错误回执）发给老对端时，老对端直接
  `phase_ = Closed` + `FireBoth(Bye)`，**一次功能消息把整条会话关掉**。这与"升级一端就断线"
  等价，而且在弱网下更容易触发（光标降级本就发生在弱网）。
- 修法（正面判据，完全向后兼容，不需要给 json 加新 API —— `TryEntry` 已有
  `json.hpp:139`）：
  ```cpp
  // bye 的 schema 只有 code / reason 两个可选字段。凡是多出任何键的消息都不可能是 bye，
  // 不需要再看别处、也不依赖分派顺序。
  inline bool IsByeJson(const json::Value& root) noexcept {
    if (!root.IsObject()) return false;
    if (root.Find("code") == nullptr && root.Find("reason") == nullptr) return false;
    for (std::size_t index = 0; index < root.size(); ++index) {
      std::string_view key;
      const json::Value* value = nullptr;
      if (!root.TryEntry(index, &key, &value)) return false;
      if (key != "code" && key != "reason") return false;
    }
    return true;
  }
  ```
  改完之后 `IsByeJson` 不再需要调用 `IsErrorJson` / `IsKeyframeRequestJson`，那两条也就不必
  再"排在 bye 前面"——顺序依赖一起消失。
- 工作量：S
- 验证：
  - 单测：`{seq, out_width, reason:"Static"}`（viewport_ack）、`{action, running, reason}`
    （unlock_service_state）、`{baked:true, reason:"no_shapes"}`（未来的 cursor_fallback）
    三种形状 → 断言 `IsByeJson == false` 且会话不进入 Closed。
  - 单测：`{code:"x"}`、`{reason:"用户退出"}`、`{}` → 前两个 true，最后一个 false
    （空对象不是 bye，与今天一致）。

### 3.2 [P2] `host_recv_us` 报的不是"收到该 seq 的时刻"

- 证据：`protocol/schema/protocol.toml:669` 说它是"被控端收到该 seq 时的单调时钟"；
  `native/common/src/session/host_runner.cpp:2127-2141` 实际在
  `pipeline.Apply` + `pipeline.Flush` + `maybe_push_input_stats()` **之后**才取时钟。
  唯一消费者 `native/common/src/session/client_runner.cpp:408` 明确写着"不用 ack 里的
  host_recv_us，两端时钟不同源"。
- 根因：取样点放在了"构造这条消息"的地方，而不是"事件发生"的地方——同一个函数里还夹了
  两次可能阻塞的注入调用。
- 影响：今天没有消费者，所以无害；但它是一条现成的"报的不是真发生的事"：谁按文档把它当
  "宿主处理起点"，算出来的处理耗时是负的（比发送时刻还晚）。schema 里留一个会骗人的数，
  比没有这个字段更贵。
- 修法：优先**删字段**（无消费者、无门禁依赖，codegen 重生成即可）；若 KC/Android 面板
  已经要显示它，则在 `SetInputHandler` 入口取一次 `now_us` 并带进 ack（3 行）。
- 工作量：S
- 验证：删字段 → `gen.py --check` 干净、三端解码不接受该键；保留 → 单测断言
  `ack.host_recv_us <= 完成时刻`（现在是 `==` 完成时刻）。

### 3.3 [P2] 视频发送失败不计数、不请求 IDR

- 证据：`native/common/src/session/host_runner.cpp:1060-1065` —— `!IsOk(sent)` 只打一行
  stderr 然后 `continue`。
- 影响：半帧发出后对端要等组帧静默超时（120 ms）才要 IDR；而 `stats.dropped_frames` 只
  统计"本端主动丢的最新帧"，于是"链路把帧吃了"在面板上**完全不存在**，只有 stderr 一行。
  用户看到帧率掉了却找不到任何计数——这正是"五类计数要分开"要消灭的形态。
- 修法：失败时 `++video_send_failures`，进 `session.stats`（或在现有 `superseded` /
  新字段里如实归口），并 `request_idr_gated("SendFailed", frame_id, false)`。
- 工作量：S
- 验证：假通道每帧只接受前半段 → 断言 `stats` 里该项 = 丢帧数、且日志出现
  `keyframe_force reason=SendFailed`。

### 3.4 [P2] 文件"已收妥"确认的发送结果被丢弃

- 证据：`native/common/src/session/file_transfer.cpp:1004-1012` ——
  `(void)sink_.Send(SendClass::Reliable, ...)`。
- 影响：背压时这条 `file_accept{window_bytes=0}` 丢掉，发送端等不到确认 → 重发尾块 →
  接收端已回到 `Idle` → 报失败。**文件其实已经在磁盘上并且已改名**。用户看到"传输失败"，
  目录里却有完整文件。
- 修法：`Busy` 时把这条确认挂起，下一拍 `Pump` 重发一次；非 `Busy` 的失败记 `stats`。
- 工作量：S
- 验证：在 `Send` 返回 `Busy` 的假 sink 上跑完整一次接收 → 断言最终仍发出确认且
  `FileReceiveResult.ok == true`。

---

## 4. 安全边界

核对过、**成立**的：TLS pin 校验在握手内部完成且失败即握手失败（`tls_provider.hpp:7-11`、
`tls_schannel.cpp:354-392`，钉中间 CA 时还会先验"这张 CA 真的签了叶子"再比 SPKI，
`tls_schannel.cpp:152-185`（FindPresentedIssuer），没有"退回钉叶子"的降级）；空 pin 被拒；明文只剩显式开关
且 `auth_gate.py` 对每一处 `allow_unauthenticated` 声明做白名单+审计行双向断言；
中继票据绑 `session_id + role + 代数 + nonce`（`relaytoken/token.go:200-233`）、HMAC 常量时间
比较、密钥只走环境变量/文件（`secret.go:56-68`）；口令在 `peer_session.cpp:952-955` 就地清零。

下面三条是"看起来安全、但适用条件比读起来窄"的地方。

### 4.1 [P2] pin 校验不含有效期/EKU/名称：过期或用途不符的证书仍然被接受

- 证据：`native/win_media/tls_schannel.cpp:185-204` —— 凭据带
  `SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK`；`353-392` 的全部身份
  判据只有 SPKI pin 比对。
- 根因：pin 是"身份即密钥哈希"的模型，手工验证掉的是整条链校验（含 `notAfter`）。
- 影响：不是"pin 可被绕过"，而是**轮换与吊销没有落点**：过期的中间 CA 依然可用，
  私钥泄露之后只要 pin 不变就一直通。签名 manifest 有 `valid_until` 与 `revoked_from_version`
  （`docs/pin-manifest.md §0`），TLS 这一半没有对应语义。
- 修法：在 `FindPresentedIssuer`/叶子取到之后补两条**本地**判据（不联网）：
  `CertVerifyTimeValidity` 与 leaf 的 EKU 含 `serverAuth`；失败返回
  `ChainIncomplete` 之外的独立状态（如 `CertificateExpired`），以便 UI 区分"身份不对"
  与"证书过期"。
- 工作量：S
- 验证：造一张已过期的中间 CA（`testdata` 里已有 devcert 工具）→ 断言握手失败且错误码
  不是 `PinMismatch`；用一张 EKU 为 clientAuth 的叶子 → 同样拒绝。

### 4.2 [P2] `--allow-unauthenticated` 时输入注入默认开启

- 证据：`native/host/main.cpp` 的 `HostAuthConfigured`（`host_runner.cpp:120-122`）只要求
  "有码 **或** 显式声明不认证"；Windows 宿主不给 `--no-input` 即允许注入
  （`docs/pairing-codes.md §5.6` 已写明）。Linux 默认拒绝（要 `--allow-input`）。
- 影响：一个 `--allow-unauthenticated` 的 Windows 宿主 = 同网段任何人可看画面**并注入键鼠**。
  这不是漏洞（是产品功能），但两端默认值不对称，容易被当成"不认证只是不能注入"。
- 修法：让"不认证"与"允许注入"解耦成两条独立声明——不给 `--require-code` 时必须同时给
  `--allow-unauthenticated`（已有）**且**注入默认关闭（Windows 对齐 Linux），要注入再加
  `--allow-input`。这是把最坏组合从"一条开关"变成"两条开关"。
- 工作量：S（一处默认值 + 门禁白名单同步）
- 验证：`--allow-unauthenticated` 起宿主 → `input_rx` 计数为 0（`applied=0` 且日志有
  "注入未授权"）；加 `--allow-input` 后恢复。

### 4.3 [P2] 中继票据的 `viewer` 声明依赖 Go map 迭代顺序

- 证据：`server/signaling/internal/registry/peer.go:269-285` —— `viewerDevice` 在 `for _, target := range targets`
  里被赋值，而 host 票可能在该赋值之前（拿到 `""`）或之后（拿到某个 viewer 的 device）签发。
- 影响：中继**不校验**这个字段（只有 `session/role/generation/nonce`，见
  `relaytoken/token.go:239-246`），所以不是安全洞；但 `event=relay_authed ... host=%s viewer=%s`
  的对端身份会随机，跨会话对账时对不上——正是"日志说的不是真发生的事"。
- 修法：签票前先扫一遍 `targets` 定出 host 与唯一 viewer（有多个 viewer 就明确用
  `viewer=""`），再逐个签。或者删掉 `ViewerDevice`（没有消费者）。
- 工作量：S
- 验证：`relay_test.go` 断言 host 票的 `viewer` 声明与预期一致且**不随 map 顺序变化**
  （跑 `go test -count=50`）。

---

## 5. 协议演进（schema_rev 22 之后）

结论：**加字段不是自由的**，有三条互相独立的破坏面，都已经被踩过至少一次。

| 破坏面 | 机制 | 已发生的实例 |
|---|---|---|
| 键嗅探 | 老对端按键集合判类型；多加一个键就可能切换判据 | `viewport_ack` 被当 bye、`keyframe_request` 被当 bye、`session.error` 被当 bye |
| 键碰撞 | `kind` 是 `session.input` 的判据 ⇒ 任何同时带 `kind`（值能解析成 `InputKind`）与 `seq` 的新消息会被**注入成输入**（`peer_session.cpp:695-703`；`DecodeInputEx` 要求两者必填，`protocol_codec_gen.hpp:1002-1017`） | 尚未发生；`cursor` 的 `shape_id`/`seq` 形状一旦带 `kind` 就会 |
| 语义 | 同一字段换含义，字节对、意思错 | D-053（pin 叶子→中间 CA）、`stats.dropped_frames`（改成只记本端主动丢）、`host_recv_us` |

- 3.1 的修法能一次消掉第一个破坏面里最贵的那一半（bye 不再是默认归宿）。
- 第二个破坏面建议在 `IsInputStatsJson`/`IsInputAckJson` 同一条纪律下补一句
  `IsInputJson`：`kind` 值与 `InputKind` 枚举**精确匹配**且 `seq` 必填（今天
  `DecodeInput` 已经要求两者，但分派用的 `root.Find("kind") != nullptr` 太宽）。
- 第三个破坏面不需要新机制，只需要在 `protocol.toml` 里让"改语义"可见：
  每个字段加可选 `semantics_rev`（缺省 = 所在消息引入的 rev），codegen 写进生成物注释，
  `contract_check.py` 断言"字段 doc/类型没变而 semantics_rev 变了 ⇒ 必须同时改
  changelog"。这是**字面量级**的改动，不动 wire。

---

## 6. 性能与背压：在什么负载下退化成什么

| 负载 | 现在的行为 | 判据/证据 |
|---|---|---|
| 链路带宽 < 视频目标码率 | 单拍缓存的量级是一帧（关键帧 169 KB），`FlushLocked` 阻塞到整块写完（可达秒级）；输入排在它后面（缓冲硬上限 4 MiB = `4 × kMaxMessageBytes`） | 2.1 |
| 上述状态持续 5 s 无可写 | `LinkLostLocked`：丢弃整个发送缓冲（含输入）→ 重连 | `channel.cpp:319-342` |
| 帧率跟不上 | `channel->stats().send_queue_frames >= 2` 丢整帧并 `++frames_dropped_stale` | `host_runner.cpp:1795-1805` |
| 同上（真实阈值） | **该计数是"消息条数"，一条 IDR = 141**，所以阈值实际是"≈1.7 KB 在飞"而不是"2 帧" | `channel.cpp:74-83`、`171-178` |
| 解码跟不上 | 组帧器在飞预算 4 MiB（`max_in_flight_bytes = 2 × 2 MiB`）内丢**最旧**的 ready 帧，并要关键帧 | `frame_assembler.cpp:146-181` |
| 丢包 → IDR → 更大丢包 | IDR 闸门 500 ms / 30 帧合并请求，但记账点在"请求"而非"发出" | `host_runner.cpp:1217-1252` |
| 摄像头与桌面同抢 | 桌面这一拍有帧则摄像头不动；摄像头在 `send_queue_frames >= 2` 时整帧丢 | `host_runner.cpp:2631-2633`、`2655-2661` |
| 新端发高频未知消息 | 老端**每条**回一条 `VERSION_UNSUPPORTED`，无限速 | 见 6.2 |

### 6.1 [P2] `send_queue_frames` 名字与实际语义不符（是分片条数），两处闸门与所有日志都按"帧"读它

- 证据：`native/common/src/transport/channel.cpp:82`（每个 `SendMessage` `++pending_frames_`）、
  `171-178`（`snapshot.send_queue_frames = pending_frames_`）、
  `native/common/src/session/host_runner.cpp:1801`、`2657`、`2209`。
- 影响：一次关键帧 141 条 ⇒ 闸门在"1.7 KB 在飞"时就触发；长稳日志里
  `send_queue_frames=2` 到底等于"2 帧"还是"2 条分片"，排障时会算错两个数量级。
  `SendQueue` 的 `video_.stats.queued_messages` 又是另一个口径。
- 修法：拆成 `pending_messages`（给 `messages_sent`）与 `pending_video_frames`（在
  `FlushLocked` 里按 `MediaHeader` 归集），闸门用后者；或把闸门判据直接换成
  `ChannelBackedUp()` 那套字节判据（代码已经在 `SendQueue` 里，反而更一致）。
- 工作量：S
- 验证：单测喂 3 帧 ×141 片 → 断言 `pending_video_frames == 3` 而 `pending_messages == 423`。

### 6.2 [P1] 未知消息每条回一条错误，无限速

- 证据：`native/common/src/session/peer_session.cpp:1110-1122` —— 兜底分支
  `++dropped_messages_; ++unsupported_messages_;` 然后 `SendError(VersionUnsupported, ..., false)`，
  没有任何限速/去重。
- 根因：`schema_rev 12` 决定"认不出来就明确回错"时，考虑的是低频控制消息（锁屏按钮），
  没有预期到高频通道（光标 40–80 B，最高 60 Hz）。
- 影响：新端给老端发光标消息 → 老端每秒回 60 条 `session.error`；新端每条都走
  `ReportPeerError`（一行 stderr + 一个 `log::Event`）。带宽、日志、CPU 三处同时被打，
  而 `fatal=false` 意味着会话看起来还活着——现场会被归因成"协议坏了"。
- 修法：按 (错误码, 首键) 每秒最多回 1 条，其余只累计；或只对**已知的低频控制族**回错，
  其余计数。删掉"每条未知消息必回错"这条无条件路径。
- 工作量：S
- 验证：连发 100 条未知 JSON → 断言 `errors_sent() <= 2`、`dropped_messages() == 100`。

### 6.3 [P2] IDR 闸门记账在"请求"而不是"发出"

- 证据：`native/common/src/session/host_runner.cpp:1238-1241` —— `last_on_demand_idr_us`
  与 `idr_tx_frame = video_tx_frames` 在 `RequestKeyframe()` 成功之后立刻更新，而真正出
  IDR 的时刻在 `drain_encoded` 的 `packet.keyframe` 分支（`1134-1140`，那里已有
  `keyframe_idr forced=1` 的日志点）。
- 影响：请求成功但那一帧编码失败/被丢（3.3 的路径）时，闸门仍认为"刚出过 IDR"，
  把下一次请求压 500 ms / 30 帧 → 弱网下花屏时间被放大。
- 修法：把记账搬到 `drain_encoded` 里 `forced_keyframe_pending` 被消费的那一处；
  请求侧只保留"节流合并"的短期时间戳。
- 工作量：S
- 验证：假编码器让第一次 `RequestKeyframe` 成功但不出包 → 断言之下的请求**不被**闸门压掉。

### 6.4 [P2] viewport ack 只在 `pump_video` 内产生：无视频或视频已结束的会话永不回 ack

- 证据：`native/common/src/session/host_runner.cpp:1254-1258`（`video_done` 直接 return）、
  `1556-1582`（ack 只在 `pump_video` 里构造）、`2693-2696`（主循环发送）。
- 影响：控制型会话或 `--duration-ms` 到点之后，客户端发 `session.viewport` 永远等不到
  ack（Android 有超时则表现为"手势没反应"，没有超时则一直等）。
- 修法：ack 构造挪到主循环（用最近一次 `applied_geometry` 与 `viewport_seq`），或
  `video_done`/无编码器时也回一条 `reason=Geometry` 的 ack。
- 工作量：S
- 验证：`--duration-ms 300` 之后发一条 viewport → 断言仍收到 ack。

---

## 7. 分批实施计划

### 批次 1：会话/链路判据的解耦（半天，全是删条件）

1. 1.1 删 `release_all` 闩锁；`SilentTimeout` 不再触发注入释放。（P0，S）
2. 3.1 `IsByeJson` 改正面判据（键集合 ⊆ {code, reason}）。（P1，S）
3. 6.2 未知消息错误回复限速。（P1，S）
4. 6.3 IDR 记账搬到"真正出 IDR 的那一处"。（P2，S）

判据：`peer_session_test` / `protocol_dispatch` 单测新增的红→绿；ctest 无回归；
`gen.py --check` 干净（本批不动 schema）。

### 批次 2：写路径（1–2 天）

5. 2.1 `FlushLocked` 改成有界增量写（用上 `tx_offset_`），断链判据只留 rx 静默。（P0，M）
6. 6.1 `send_queue_frames` 拆成 `pending_messages` / `pending_video_frames`，闸门改用后者。（P2，S）
7. 2.2 视频并入 `SendQueue`（合并两条写路径）。（P2，M）

判据：假 Socket 背压测试（单拍 < 5 ms、input ≤2 拍写出、零 reconnect）+ 24 KB/s 真机
输入延迟 p95。

### 批次 3：安全与可达性（1–2 天）

8. 2.3 认证失败不再进 serve 退避；按来源计数与延迟。（P1，M）
9. 4.1 pin 校验补本地有效期/EKU。（P2，S）
10. 4.2 不认证时注入默认关闭，注入要单独声明。（P2，S）
11. 4.3 中继票的 viewer 声明定死（或删字段）。（P2，S）

判据：错码 20 次期间端口始终可连；过期证书被拒且错误码可区分；`go test -race` 与
`-count=50` 对中继票字段稳定。

### 批次 4：口径与清理（半天）

12. 3.2 删 `host_recv_us`（或改成真接收时刻）。（P2，S）
13. 3.3 视频发送失败计数 + 请求 IDR。（P2，S）
14. 3.4 收妥确认的 `Busy` 重发。（P2，S）
15. 1.2 六条出口统一 drain + 摘要行；1.3 `--serve` × `--via-relay` 互斥。（P2，S）
16. 6.4 viewport ack 挪到主循环。（P2，S）
17. 1.2/2.4 的空缺注释（不是加注释，是把隐式前提写成断言）。（P2，S）

`dup` 注意事项：上面 14 处新增测试应优先复用 `tests/support/` 里的
`socket`/`session_probe`/`inproc_host_probe` 夹具（`71482b5d` 刚抽出来的那两个），
不要各自再抄一段 setup——dup 余量只有 808。

---

## 8. 看起来有问题、但**别动**的

1. **`channel.cpp:330` 里"链路断了不清 rx 队列"** —— 这条是刻意：队列里是已经完整解析的
   消息，对端确实发过；丢掉等于惩罚"接收方慢了一拍"。别为了"干净"清它。
2. **`IsFatalPeerError` 的白名单（`peer_session.cpp:29-47`）** —— 只看 `fatal` 字段会让
   老对端（不带该字段）的身份错误变成可继续；白名单是刻意的。
3. **`silent_release_ms` 本身（3 秒）** —— 3 秒判活是合理的（心跳 3 s × 1 次容错）；
   要改的是它**触发什么**（1.1），不是它的值。
4. **`session-camera_stop` 用 `detail` 而不是 `reason`** —— 这是在 3.1 修好之前的正确
   规避手段；3.1 落地后**不要**反过来改名（改名字是 wire 破坏，而 3.1 之后 reason 已经安全）。
5. **`stats.dropped_frames` 只记本端主动丢** —— 五类分账是刻意的，别把链路丢帧加回去。
6. **`kMaxPlausibleGap` 把"重连后序号重排"当不连续而不是丢包**（`video_wire.cpp:126-131`）
   —— 否则一次重连会把自适应按到地板。
7. **中继"能断任意会话、能看元数据"** —— `docs/relay.md §3` 已经把它写成信任边界的一部分，
   不是缺陷；别试图在中继上加内容级校验（它本来就看不到内容）。
