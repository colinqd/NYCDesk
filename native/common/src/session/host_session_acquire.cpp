// 宿主「等一条会话」与启动闸门：直连监听 / 中继票 / UDP 打洞三条腿同时武装。
//
// 从 host_runner.cpp 拆出的第一个 TU（NYCD-372）：这一段是纯编排（不含会话主循环的
// 任何状态），只依赖 HostConfig 与传输层接口，拆出来之后 host_runner.cpp 只留会话本体。

#include "host_runner_internal.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/transport/relay.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/udp_stream.hpp"

namespace nycdesk {
namespace session {
namespace {

using transport::Socket;

constexpr std::uint32_t kDirectPollMs = 200;

// 打洞腿自己的轮询节奏：与直连同一档。回调在"没人想打洞"时只做一次队列空查询，
// 所以这个数只决定"新的 punch_offer 最晚多久被看见"，不决定打洞成功率。
constexpr std::uint32_t kPunchPollMs = 200;

// 一次打洞尝试的结论。Timeout/NotFound/Busy 不进这里 —— 那些是空轮询，不是结论。
struct PunchLegResult {
  Status status{Status::Busy};
  std::unique_ptr<Socket> socket;
  std::string reason;
  LinkFacts facts;
  std::uint64_t elapsed_ms{0};
};

// 打洞这条腿：可能阻塞一整个打洞预算（≤3s），所以它有自己的线程，而等待线程继续取中继票。
//
// ---- 为什么以前是串行（NYCD-170 的根因）----
// 打洞进被控端时，"等会话"只有一个循环（本函数），打洞被当成**一次会阻塞的轮询**调在这个
// 循环里：STUN 候选 500~800 ms/个、信令往返、再叠 3 s 的探测预算，全落在这同一条线程上。
// 于是只要对端提交过 punch_offer，中继票在那段时间里**一次都不会被取**——不是谁加了互斥，
// 而是这条线程正忙着。客户端因此只能二选一：要"3 秒内出画面"（NYCD-167 选了它）就永不提交
// punch_offer；要打洞就接受中继被推迟。把预算调小不是解法：预算的长度由"两端探测要落在同一
// 时间窗里"决定，砍它等于拿打洞成功率换延迟。
//
// ---- 这次怎么解开的 ----
// 打洞是一次**有预算的自包含协议交换**（它本身就是状态机），而"哪条腿先成"是会话层的仲裁。
// 两者挤在同一条线程上才产生了上面那条耦合。所以这里把打洞挪到自己的线程，仲裁留在等待线程：
//   * 等待线程：直连 accept（200 ms 一拍）→ 中继取票 → 拨中继 → 会话 TLS；
//   * 打洞线程：只调 config.udp_punch，结论通过 Take() 交回。
// 会话 TLS **仍只在等待线程上跑**，一次会话仍然只有一次握手：并发的只是"拿到一条原始流"，
// "建会话"不并发。这样既不会出现两条半开会话互相挡住对端 accept 循环（NYCD-167 的现场
// 教训），也不需要给 TLS 加锁。
//
// ---- 为什么必须能取消 ----
// 输掉那条腿的线程必须 join（它捕获了壳里的信令对象，不能带着它活过这次调用）。不能取消的话，
// 中继已经接上还要再等满 3 s 才开画面 —— 那正是这条线程要解决的问题本身。所以
// HostConfig::UdpPunchSource 带一个 cancel 信号，一路传到真正在等的地方（探测循环与 STUN
// 收包的 20 ms 切片）。取消**不算失败**：日志里是 `p2p_path=udp_cancelled`，不是 udp_failed。
//
// ---- 将来加第四条腿时怎么不再犯同样的错 ----
// 判据只有一条：**凡是"可能阻塞一个预算"的取流动作，都不许出现在等待线程上。** 会阻塞就
// 给它自己的线程 + 一个 cancel + 一个 Take() 出口，仲裁只在等待线程里做。反过来，凡是
// "建会话"（TLS / SRP / 通道）的动作都留在等待线程上，一条会话同一时刻只允许一次。
class PunchLeg {
 public:
  explicit PunchLeg(const HostConfig::UdpPunchSource& source) : source_(source) {}
  PunchLeg(const PunchLeg&) = delete;
  PunchLeg& operator=(const PunchLeg&) = delete;
  ~PunchLeg() { Stop(); }

  void Start() {
    if (!source_ || armed_) {
      return;
    }
    armed_ = true;
    began_ = std::chrono::steady_clock::now();
    thread_ = std::thread([this] { Run(); });
  }

  // 有结论就搬出来（成功一次，或最近一次失败）。空 = 还没有：可能仍在空轮询，也可能正卡在
  // 一次真打洞里。失败也要交出来 —— 等待线程靠它打 `session_link=udp_skipped reason=…`。
  std::unique_ptr<PunchLegResult> Take() {
    std::lock_guard<std::mutex> lock(mu_);
    return std::move(result_);
  }

  // 取消 + join（幂等）。没人认领的结论在这里丢掉：成功的那条流随 unique_ptr 关掉，
  // 线程在这里 join —— 一次会话结束时不留下 fd，也不留下线程。
  void Stop() {
    cancelled_.store(true);
    cv_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
    std::lock_guard<std::mutex> lock(mu_);
    result_.reset();
  }

  // 会话层退掉了这条打洞通道：对端在那条流上一个字节都没说过（或流上的握手没成）。
  //
  // 为什么不是"就让它这样"：`Publish(Ok)` 之后打洞线程已经自行退出，`won_` 也置了位 ——
  // 不在这里翻案，本次等待剩下的时间里 UDP 这条路永久作废，而 `session_race` 还会在
  // 最终（多半是中继）的会话上写 `punch=ok`，日志从此与事实相反（COL-243 现场就是这样）。
  // 重新武装的理由与"打洞失败不结束这条腿"同一条：一条路这次没成，不等于这个会话不再需要它。
  void Reject() {
    rejected_.store(true);
    won_.store(false);
    Rearm();
  }

  // 把这条腿的结局写进 `session_race` 的原料。放在 Stop() 之后调：abandoned 只有收工时
  // 才能确定（"取消的那一刻它是不是真的还在跑"）。
  void Report(LegFacts* legs) const {
    if (legs == nullptr || !armed_) {
      return;
    }
    if (rejected_.load()) {
      legs->punch = "rejected";
    } else if (won_.load()) {
      legs->punch = "ok";
    } else if (abandoned_.load()) {
      legs->punch = "abandoned";
    } else if (failed_.load()) {
      legs->punch = "failed";
    } else {
      legs->punch = "idle";
    }
    legs->punch_ms = elapsed_ms_.load();
  }

 private:
  void Run() {
    while (!cancelled_.load()) {
      std::unique_ptr<Socket> socket;
      std::string reason;
      LinkFacts facts;
      const Status status = source_(&cancelled_, &socket, &reason, &facts);
      if (cancelled_.load()) {
        // 取消发生在回调**里面**：这一局是被我们中途丢下的（`session_race` 写 abandoned）。
        // 产物没人要了，随 unique_ptr 关掉；这里**不留结论**，否则等待线程会拿一条已经
        // 作废的结果去抢赢家。abandoned 必须在这里置位 —— 等 Stop() 里的 join 返回再判，
        // "它当时是不是在跑"这条信息已经没了（join 之后线程一定不在跑）。
        abandoned_.store(true);
        elapsed_ms_.store(SinceMs(began_));
        return;
      }
      if (status == Status::Timeout || status == Status::NotFound || status == Status::Busy) {
        // 没有对端想打洞（或信令正在重连）：空轮询，歇一拍再问。可被取消唤醒。
        PauseUntilNextPoll();
        continue;
      }
      Publish(status, std::move(socket), std::move(reason), std::move(facts));
      if (IsOk(status)) {
        return;
      }
      // 失败**不**结束这条腿：对端可能在下一次尝试里重新提交 punch_offer，而"一次打洞
      // 没成"从来不是"这个会话不再需要打洞"（NYCD-167 的中继优先路径就是后补的 offer）。
      // 但两次尝试之间必须歇一拍：失败是一条**立刻返回**的路径，不歇就是空转（实测
      // 一秒钟被打了几十万次，把宿主自己的等待线程一起饿住）。
      PauseUntilNextPoll();
    }
  }

  // 重新起一条打洞线程（上一次的结论已经被会话层退掉）。
  // join 是安全的：成功时 Run() 在 Publish 之后立刻返回，这里只是等它真的退出。
  void Rearm() {
    if (thread_.joinable()) {
      thread_.join();
    }
    cancelled_.store(false);
    failed_.store(false);
    abandoned_.store(false);
    began_ = std::chrono::steady_clock::now();
    {
      std::lock_guard<std::mutex> lock(mu_);
      result_.reset();
    }
    thread_ = std::thread([this] { Run(); });
  }

  void PauseUntilNextPoll() {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, std::chrono::milliseconds(kPunchPollMs),
                 [this] { return cancelled_.load(); });
  }

  void Publish(Status status, std::unique_ptr<Socket> socket, std::string reason, LinkFacts facts) {
    auto result = std::make_unique<PunchLegResult>();
    result->status = status;
    result->socket = std::move(socket);
    result->reason = std::move(reason);
    result->facts = std::move(facts);
    result->elapsed_ms = armed_ ? SinceMs(began_) : 0;
    if (IsOk(result->status) && result->socket == nullptr) {
      // Ok 却没交出流是回调的契约错：归成失败并说清，绝不拿一条空流去握手。
      result->status = Status::IoError;
      if (result->reason.empty()) {
        result->reason = "打洞回调返回 Ok 但没有交出一条流";
      }
    }
    elapsed_ms_.store(result->elapsed_ms);
    if (IsOk(result->status)) {
      won_.store(true);
    } else {
      failed_.store(true);
    }
    std::lock_guard<std::mutex> lock(mu_);
    result_ = std::move(result);
  }

  HostConfig::UdpPunchSource source_;
  std::thread thread_;
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> abandoned_{false};
  std::atomic<bool> failed_{false};
  std::atomic<bool> won_{false};
  std::atomic<bool> rejected_{false};
  // 这条腿的耗时：成功/失败取那一次尝试的时间，被叫停取"跑到第几毫秒被收掉"。
  std::atomic<std::uint64_t> elapsed_ms_{0};
  bool armed_{false};
  std::chrono::steady_clock::time_point began_{};
  std::mutex mu_;
  std::condition_variable cv_;
  std::unique_ptr<PunchLegResult> result_;
};

// 这条腿的收口点在**函数出口**：赢家是谁要到出口才知道，所以用 RAII 把
// "取消 + join + 写结局"焊在一起 —— 五条 return 里漏一条就会留下一个线程。
struct PunchLegReporter {
  PunchLeg* leg{nullptr};
  LegFacts* legs{nullptr};
  ~PunchLegReporter() {
    if (leg == nullptr) {
      return;
    }
    leg->Stop();
    leg->Report(legs);
  }
};

enum class PunchStep : std::uint8_t { kNothing, kStream, kLost };

// 打洞宣布成功之后，这条流必须先用**对端的一个字节**证明它能用（COL-243）：
// 现场是 `p2p_path=udp_punched` 之后同一条通道上的会话 TLS 整整 10 秒收不到一条记录，
// 而那 10 秒里等待线程一次都没有回去看中继票与直连 —— 两条路都死，界面还在转。
// 窗口是 SessionBudget::first_byte_ms（= punch + handshake）：这条判据的前提就是
// 「对端可能还在打洞」，所以它必须能覆盖对端整份打洞预算再外加一次握手（NYCD-250）。

// 打洞腿的结论 → 一条**还没握手**的原始流（kStream 时 *stream / *facts 已填）。
// 会话 TLS 不在这里做：见 first_byte_ms 的理由（握手是整个 handshake_ms 量级的阻塞动作，
// 而这条规则的原话是"凡是可能阻塞一个预算的取流动作都不许出现在等待线程上"）。
PunchStep TakePunchLeg(PunchLeg& punch, std::unique_ptr<Socket>* stream, LinkFacts* facts) {
  std::unique_ptr<PunchLegResult> result = punch.Take();
  if (result == nullptr) {
    return PunchStep::kNothing;
  }
  if (!IsOk(result->status) || result->socket == nullptr) {
    // 打洞这一级自己已经把原因打成 `p2p_path=udp_failed …`；这里只留一行归属清楚的记录。
    std::printf("session_link=udp_skipped reason=%s\n",
                result->reason.empty() ? StatusName(result->status) : result->reason.c_str());
    std::fflush(stdout);
    return PunchStep::kLost;
  }
  if (facts != nullptr) {
    *facts = std::move(result->facts);
  }
  *stream = std::move(result->socket);
  return PunchStep::kStream;
}

// 这条流上有没有对端的**任何**字节（推进收发但不交付：第一片仍留给会话 TLS 去读）。
// 不是可靠流的替身（测试里的 FakeSocket / 明文通道）没有这一层判据，直接放行。
bool PunchedStreamSpoke(transport::Socket& stream) {
  auto* udp = dynamic_cast<transport::UdpStreamSocket*>(&stream);
  if (udp == nullptr) {
    return true;
  }
  udp->PumpFirstBytes(0);
  return udp->stats().bytes_received > 0;
}

// 打洞流上的会话握手（等待线程上，与直连/中继走的是同一份 AcceptSession）。
// 只在**对端已经开始说话**之后调用：那之后的握手与一条 TCP 直连没有区别。
bool AcceptOnPunchedStream(const HostConfig& config, std::unique_ptr<Socket> stream,
                           std::unique_ptr<Socket>* out, LinkKind* kind) {
  std::unique_ptr<Socket> session_socket;
  const Status udp_tls =
      AcceptSessionOverPunchedUdp(std::move(stream), config.tls_identity,
                                  config.budget.handshake_ms, &session_socket, config.tls_info);
  if (!IsOk(udp_tls) || session_socket == nullptr) {
    std::fprintf(stderr, "host: 打洞通道上的会话 TLS 握手失败（%s），继续等直连/中继\n",
                 StatusName(udp_tls));
    return false;
  }
  *kind = LinkKind::kUdp;
  *out = std::move(session_socket);
  return true;
}

}  // namespace

const char* RelayLegName(RelayLegState state) {
  switch (state) {
    case RelayLegState::Off:
      return "off";
    case RelayLegState::None:
      return "none";
    case RelayLegState::Granted:
      return "granted";
    case RelayLegState::Failed:
      return "failed";
    case RelayLegState::PairTimeout:
      return "pair_timeout";
    case RelayLegState::Rejected:
      return "rejected";
    case RelayLegState::Ok:
      return "ok";
  }
  return "unknown";
};

Status AcquireSessionSocket(const HostConfig& config, transport::Listener& listener,
                            log::EventSink& event_sink, std::unique_ptr<Socket>* out, LinkKind* kind,
                            LinkFacts* facts, LegFacts* legs) {
  if (legs != nullptr) {
    legs->relay = config.relay_grant ? RelayLegState::None : RelayLegState::Off;
  }
  const auto wait_began = std::chrono::steady_clock::now();
  std::uint64_t direct_wait_ms = 0;
  std::uint64_t tls_wait_ms = 0;
  const auto slow_phase = [](const char* phase, std::uint64_t ms) {
    if (ms >= 500) {
      std::printf("session_wait phase=%s ms=%llu\n", phase,
                  static_cast<unsigned long long>(ms));
      std::fflush(stdout);
    }
  };
  struct LegTimingReport {
    LegFacts* legs;
    const std::uint64_t* direct;
    const std::uint64_t* tls;
    ~LegTimingReport() {
      if (legs != nullptr) {
        legs->direct_ms = *direct;
        legs->tls_ms = *tls;
      }
    }
  } leg_timing{legs, &direct_wait_ms, &tls_wait_ms};
  PunchLeg punch(config.udp_punch);
  PunchLegReporter punch_reporter{&punch, legs};
  punch.Start();
  // 已打通、但还没证明"对端在这条流上说话"的那条通道。
  // `punched_deadline_ms` 是相对 wait_began 的收工时刻（0 = 现在没有待定通道）。
  std::unique_ptr<Socket> punched_candidate;
  LinkFacts punched_facts;
  std::uint64_t punched_deadline_ms = 0;
  // 中继腿的状态（schema_rev 28）：已鉴权但还没配对的那条流，以及「等到什么时候」。
  // 它们跨拍持有，所以等到对端这件事不再由一次阻塞调用占着等待线程。
  std::unique_ptr<Socket> relay_stream;
  // 这张票被中继明确拒过（replay / superseded / expired）：本次会话不再拨它。
  // 同一张票再拨一次必然还是 replay —— 重试凭据被拒是 NYCD-34 与 B5 都记过的病，
  // 只是这次发生在"等会话"的循环里。直连与打洞两条腿不受影响。
  bool relay_ticket_dead = false;
  std::string relay_pending;
  transport::RelayEndpoint relay_endpoint;
  std::chrono::steady_clock::time_point relay_dial_began{};
  std::uint64_t relay_pair_deadline_ms = 0;
  // 打洞通道的准入：**对端先开口**，然后才允许把等待线程交给一次会话握手。
  //
  // 这一拍与中继票/直连在**同一拍**里轮询，所以"探测通、流不通"只花一个 3 秒窗口，
  // 而不是一次握手的完整预算（现场 10 秒，那段时间里另外两条路一次都没被看过）。
  // 返回 true = 这条流握手成功，本次等待结束。
  const auto accept_punched = [&]() -> bool {
    if (punched_candidate == nullptr || !PunchedStreamSpoke(*punched_candidate)) {
      return false;
    }
    const bool ok = AcceptOnPunchedStream(config, std::move(punched_candidate), out, kind);
    punched_candidate.reset();
    if (ok) {
      if (facts != nullptr) {
        *facts = punched_facts;
      }
      return true;
    }
    // 握手没成：这条通道作废，打洞腿重新武装，回到"继续等直连/中继"。
    punch.Reject();
    return false;
  };
  while (true) {
    if (config.stop_requested != nullptr && config.stop_requested->load()) {
      return Status::Ok;
    }
    if (accept_punched()) {
      return Status::Ok;
    }
    if (punched_candidate != nullptr && SinceMs(wait_began) >= punched_deadline_ms) {
      std::printf(
          "session_link=udp_skipped reason=打洞通道 %ums 内没有收到对端任何字节（探测通、流不通）\n",
          config.budget.first_byte_ms);
      std::fflush(stdout);
      punched_candidate.reset();
      punch.Reject();
    }
    Socket* raw_socket = nullptr;
    const auto accept_began = std::chrono::steady_clock::now();
    const Status accepted = listener.Accept(&raw_socket, kDirectPollMs);
    {
      const std::uint64_t accept_ms = SinceMs(accept_began);
      direct_wait_ms += accept_ms;
      slow_phase("direct_accept", accept_ms);
    }
    if (IsOk(accepted) && raw_socket != nullptr) {
      std::unique_ptr<Socket> accepted_owner(raw_socket);
      std::unique_ptr<Socket> session_socket;
      const auto tls_began = std::chrono::steady_clock::now();
      const Status tls_status =
          transport::AcceptSession(std::move(accepted_owner), config.tls_identity,
                                   config.budget.handshake_ms, &session_socket, config.tls_info);
      {
        const std::uint64_t tls_ms = SinceMs(tls_began);
        tls_wait_ms += tls_ms;
        slow_phase("direct_tls", tls_ms);
      }
      if (!IsOk(tls_status) || session_socket == nullptr) {
        // 留一行机器可读的失败记录：复核时要能区分"没人连"与"连上了但身份不对"。
        std::fprintf(stderr, "host: 会话 TLS 握手失败（%s），继续监听下一条连接\n", StatusName(tls_status));
        log::Event rejected("session.tls_rejected");
        rejected.Role("host").ErrorCode(tls_status == Status::Timeout ? "TLS_TIMEOUT"
                                                                     : "TLS_HANDSHAKE_FAILED");
        event_sink.Write(rejected);
        continue;
      }
      *kind = LinkKind::kDirect;
      if (facts != nullptr) {
        // 平台 Socket 不暴露 getpeername，所以只写**确实知道**的：这条监听的真实地址与端口。
        // 对端留空 = unknown —— 不拿 lan_ipv4.front() 去猜"这次连接落在哪块网卡上"。
        facts->local = std::string(config.bind_addr) + ":" +
                       std::to_string(static_cast<unsigned>(listener.bound_port()));
      }
      *out = std::move(session_socket);
      return Status::Ok;
    }
    if (!IsOk(accepted) && accepted != Status::Timeout) {
      std::fprintf(stderr, "host: accept 失败（%s）\n", StatusName(accepted));
      return accepted;
    }
    // 第三路：打洞。它在自己的线程上跑，这里只收结论 —— 所以下面取中继票的那几行
    // 一秒都不会被它挡住（这正是 NYCD-170 要的那件事）。
    // 已经交出一条流：对端要是已经开口就当场握（局域网里它就在同一个 RTT 内），
    // 否则留在这里等下一拍 —— 中继票与直连在等待期间照常轮询。
    if (TakePunchLeg(punch, &punched_candidate, &punched_facts) == PunchStep::kStream) {
      punched_deadline_ms = SinceMs(wait_began) + config.budget.first_byte_ms;
      if (accept_punched()) {
        return Status::Ok;
      }
    }
    // ---- 中继腿（schema_rev 28 / COL-248）----
    //
    // 以前这里是「一次 DialRelay 阻塞到底，预算 7 秒」。7 秒是拍的：中继自己允许 10 秒
    // 配对，而主控端 8 秒才到过 —— 真机 14:14 就是这样把一条能成的路径判死。现在预算
    // 由**票据寿命**决定（剩余 − 5 秒），并且拆成两步：鉴权一次，之后每一拍问一次
    // 「配上了没有」。为什么必须拆：预算可以长到几十秒，而这段时间直连 accept 与打洞
    // 结论每拍都得被看一眼（COL-243 的"两条路都死、界面还在转"就是这样来的）。
    if (!config.relay_grant && relay_stream == nullptr) {
      continue;  // 只听直连：没有第二路可等
    }
    if (relay_ticket_dead) {
      continue;  // 票已废：不再拨中继（同一张票再拨必然还是 replay），直连与打洞照常
    }
    if (relay_stream == nullptr) {
      transport::RelayEndpoint grant;
      const auto grant_began = std::chrono::steady_clock::now();
      const Status polled = config.relay_grant(&grant);
      slow_phase("relay_grant", SinceMs(grant_began));
      if (polled == Status::Timeout || polled == Status::Busy) {
        if (legs != nullptr) {
          legs->relay = RelayLegState::None;
        }
        continue;  // 这一刻没有票（或信令在重连）：正常空轮询，不是错误
      }
      if (!IsOk(polled)) {
        // 票本身不可用（过期/字段缺失）：壳已打过具体原因，这里只留一行归属清楚的记录。
        std::printf("relay_grant_skipped reason=%s\n", StatusName(polled));
        std::fflush(stdout);
        if (legs != nullptr) {
          legs->relay = RelayLegState::Failed;
        }
        continue;
      }
      if (!grant.configured()) {
        continue;
      }
      if (legs != nullptr) {
        legs->relay = RelayLegState::Granted;
        legs->grant_ms = SinceMs(wait_began);
      }
      // 拨中继之前**最后**看一眼打洞腿：票已经到手，但一条已经打通的 UDP 流比中继少一跳。
      // 先成的先用 —— 这一眼让"两条腿真的在并发"成为日志里可验证的事实
      // （`session_race winner=udp punch=ok relay=granted`），而不只是一句设计说明。
      if (TakePunchLeg(punch, &punched_candidate, &punched_facts) == PunchStep::kStream) {
        punched_deadline_ms = SinceMs(wait_began) + config.budget.first_byte_ms;
        if (accept_punched()) {
          return Status::Ok;
        }
      }
      Socket* authed_raw = nullptr;
      std::string auth_reason;
      const auto auth_began = std::chrono::steady_clock::now();
      const Status authed = transport::DialRelayAuth(grant, &authed_raw, &relay_pending, &auth_reason);
      slow_phase("relay_auth", SinceMs(auth_began));
      if (!IsOk(authed) || authed_raw == nullptr) {
        std::fprintf(stderr, "host: 中继接入失败（%s reason=%s），继续等直连会话\n", StatusName(authed),
                     auth_reason.c_str());
        if (legs != nullptr) {
          legs->relay = authed == Status::RelayTicketRejected ? RelayLegState::Rejected
                                                              : RelayLegState::Failed;
          relay_ticket_dead = authed == Status::RelayTicketRejected;
        }
        continue;
      }
      relay_stream.reset(authed_raw);
      relay_endpoint = grant;
      relay_dial_began = std::chrono::steady_clock::now();
      // 等对端的预算：票据剩余 − 5 秒（见 RelayPairBudgetMs）。票没带过期时刻时退回老口径。
      relay_pair_deadline_ms = SinceMs(wait_began) + transport::RelayPairBudgetMs(grant);
    }

    std::string wait_reason;
    const auto pair_began = std::chrono::steady_clock::now();
    const transport::RelayPairPoll paired =
        transport::PollRelayPaired(*relay_stream, &relay_pending, &wait_reason);
    slow_phase("relay_pair", SinceMs(pair_began));
    if (paired == transport::RelayPairPoll::Waiting) {
      if (SinceMs(wait_began) < relay_pair_deadline_ms) {
        continue;  // 对端还没来：这一拍结束，下一拍照常看直连与打洞
      }
      wait_reason = "pair_timeout";
    }
    if (paired != transport::RelayPairPoll::Paired) {
      // 判据行（COL-248 要求的口径）：等了对端多久、票据还剩多少、对端到底来了没有。
      // peer_arrived 恒为 0 —— 这一行只在**没配上**时打，配上时由下面 pairing_done 记。
      std::printf("relay_wait role=host ms=%llu ticket_left_ms=%lld peer_arrived=0 budget_ms=%u outcome=%s\n",
                  static_cast<unsigned long long>(SinceMs(wait_began)),
                  static_cast<long long>(transport::RelayTicketLeftMs(relay_endpoint)),
                  static_cast<unsigned>(transport::RelayPairBudgetMs(relay_endpoint)), wait_reason.c_str());
      std::fflush(stdout);
      relay_stream.reset();
      relay_pending.clear();
      if (legs != nullptr) {
        legs->relay = paired == transport::RelayPairPoll::Rejected ? RelayLegState::Rejected
                                                                  : RelayLegState::PairTimeout;
        relay_ticket_dead = paired == transport::RelayPairPoll::Rejected;
      }
      continue;
    }
    std::printf("relay_wait role=host ms=%llu ticket_left_ms=%lld peer_arrived=1 budget_ms=%u outcome=paired\n",
                static_cast<unsigned long long>(SinceMs(wait_began)),
                static_cast<long long>(transport::RelayTicketLeftMs(relay_endpoint)),
                static_cast<unsigned>(transport::RelayPairBudgetMs(relay_endpoint)));
    std::fflush(stdout);
    std::unique_ptr<Socket> joined(std::move(relay_stream));
    std::unique_ptr<Socket> session_socket;
    const auto relay_tls_began = std::chrono::steady_clock::now();
    const Status relay_tls = transport::AcceptSession(std::move(joined), config.tls_identity,
                                                      config.budget.handshake_ms, &session_socket,
                                                      config.tls_info);
    {
      const std::uint64_t tls_ms = SinceMs(relay_tls_began);
      tls_wait_ms += tls_ms;
      slow_phase("relay_tls", tls_ms);
    }
    if (!IsOk(relay_tls) || session_socket == nullptr) {
      std::fprintf(stderr, "host: 中继会话 TLS 握手失败（%s），继续等直连会话\n", StatusName(relay_tls));
      if (legs != nullptr) {
        legs->relay = RelayLegState::Failed;
      }
      continue;
    }
    if (legs != nullptr) {
      legs->relay = RelayLegState::Ok;
      legs->dial_ms = SinceMs(relay_dial_began);
    }
    *kind = LinkKind::kRelay;
    if (facts != nullptr) {
      // 中继会话的本端是一条临时 TCP 连接，本端地址这一层拿不到；只写对端（中继入口）。
      facts->remote = std::string(relay_endpoint.host) + ":" +
                      std::to_string(static_cast<unsigned>(relay_endpoint.port));
    }
    *out = std::move(session_socket);
    return Status::Ok;
  }
}

bool HostAuthConfigured(const HostConfig& config) noexcept {
  return !config.require_code.empty() || config.allow_unauthenticated;
}

void ReportHostAuthRefusal() {
  // 审计行先打：日志里"拒绝启动"必须是一个可 grep 的事实，而不是靠 stderr 的措辞推断。
  std::printf("auth mode=refused reason=no-code-and-no-allow-unauthenticated\n");
  std::fflush(stdout);
  std::fprintf(stderr,
               "host: 拒绝启动：没有配对码，也没有显式声明不认证。\n"
               "host:   要认证：  --require-code <配对码>（8 位字母数字，或 6 位数字；会话前强制 SRP-6a）\n"
               "host:   不认证：  --allow-unauthenticated（任何能连上端口的人都能看画面、发输入）\n");
}

Status ValidateHostStart(const HostConfig& config) {
  if (!HostAuthConfigured(config)) {
    ReportHostAuthRefusal();
    return Status::InvalidArgument;
  }
  // 码的格式在**开监听之前**就判：一个手滑的 require_code 会让每个客户端都走成
  // "SRP 协议错误"，而真实原因（给的不是码）只有宿主这边看得见。规范化与判定见
  // pair_code.hpp —— 与主控端、与服务端是同一套。
  if (!config.require_code.empty() && NormalizePairCode(config.require_code).empty()) {
    std::printf("auth mode=refused reason=invalid-code\n");
    std::fflush(stdout);
    std::fprintf(stderr,
                 "host: 拒绝启动：--require-code 不是合法的配对码（8 位字母数字，或 6 位数字）。\n");
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

// 监听横幅（`port=` / `link_armed` / `lan_addr`）。
//
// 长驻时由循环打一次；一次性会话仍由 RunHost 打。抽出来是为了"端口只报一次"与
// "报的是不是真值"只有一份实现 —— 端口 0 时的值来自 bound_port()，不靠猜。
void PrintListenBanner(const HostConfig& config, const transport::Listener& listener) {
  if (!config.print_port) {
    return;
  }
  const std::uint16_t port = listener.bound_port();
  std::printf("port=%u\n", static_cast<unsigned>(port));
  std::printf("link_armed direct=1 relay=%d punch=%d\n", config.relay_grant ? 1 : 0,
              config.udp_punch ? 1 : 0);
  std::fflush(stdout);
  // 局域网直连入口：地址由壳探测，端口是内核分配后的**真实端口**（port= 已经是真值）。
  // 主控端填「配对码@<这里打印的地址>」就能连，不必先去 ipconfig 找本机 IP。
  for (const std::string& ip : config.lan_ipv4) {
    std::printf("lan_addr=%s:%u\n", ip.c_str(), static_cast<unsigned>(port));
  }
}

media::EncoderConfig MakeHostEncoderConfig(const HostConfig& config, int width, int height) {
  media::EncoderConfig encoder_config;
  encoder_config.width = static_cast<std::uint16_t>(width);
  encoder_config.height = static_cast<std::uint16_t>(height);
  encoder_config.fps = config.video_fps;
  encoder_config.target_bitrate_kbps = config.video_bitrate_kbps;
  encoder_config.max_bitrate_kbps = config.video_bitrate_kbps * 3u / 2u;
  encoder_config.keyframe_interval =
      static_cast<std::uint8_t>(media::KeyframeIntervalForKbps(config.video_bitrate_kbps));
  switch (config.encoder_choice) {
    case HostConfig::EncoderChoice::MfHardware:
      encoder_config.prefer_hardware = true;
      encoder_config.require_hardware = true;
      break;
    case HostConfig::EncoderChoice::Auto:
      encoder_config.prefer_hardware = true;
      encoder_config.require_hardware = false;
      break;
    case HostConfig::EncoderChoice::MfSoftware:
      encoder_config.prefer_hardware = false;
      encoder_config.require_hardware = false;
      break;
  }
  return encoder_config;
}

}  // namespace session
}  // namespace nycdesk
