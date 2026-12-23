// Host 运行器实现。刻意保持"薄"：所有可靠性都在 transport 层，这里只做 IO 编排。

#include "nycdesk/session/host_runner.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "nycdesk/common/capture_reselect.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/display_wire.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/common/redact.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/common/percentile.hpp"
#include "nycdesk/common/fault_backoff.hpp"
#include "nycdesk/input/input_pipeline.hpp"
#include "nycdesk/input/locked_input_router.hpp"
#include "nycdesk/input/input_stats_throttle.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/media/backlog_budget.hpp"
#include "nycdesk/media/config_trace.hpp"
#include "nycdesk/media/bitrate_budget.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/audio_timing.hpp"
#include "nycdesk/media/feedback_gate.hpp"
#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_change.hpp"
#include "nycdesk/media/idr_gate.hpp"
#include "nycdesk/media/peer_picture.hpp"
#include "nycdesk/media/region_filter.hpp"
#include "nycdesk/media/text_mask.hpp"
#include "nycdesk/media/tick_span.hpp"
#include "nycdesk/media/viewport_crop.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/audio_session.hpp"
#include "nycdesk/session/audio_wire.hpp"
#include "nycdesk/media/audio_level.hpp"
#include "nycdesk/session/camera_session.hpp"
#include "nycdesk/session/auto_unlock.hpp"
#include "nycdesk/session/camera_wire.hpp"
#include "nycdesk/session/cursor_channel.hpp"
#include "nycdesk/session/file_browse.hpp"
#include "nycdesk/session/file_manager.hpp"
#include "nycdesk/session/host_mute.hpp"
#include "nycdesk/session/lock_share_report.hpp"
#include "nycdesk/session/synthetic_cursor.hpp"
#include "nycdesk/session/backpressure.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/peer_error_report.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace session {
namespace {

// 自动解锁的**进程级**连续失败计数：宿主在同一个进程里可能重进 RunHost（壳重启/断线重连），
// 计数必须跨会话延续 —— 跟着会话清零等于给远端一个「重连就能无限试口令」的入口。
// 计的是「连续失败」：成功一次就清零（见 AutoUnlockPolicy::OnAttemptResult），
// 所以按总次数算才会出现的「一天解锁成功 3 次之后第 4 次起静默失效」不会发生。
std::atomic<int> g_auto_unlock_failures{0};

using transport::Channel;
using transport::Listener;
using transport::Socket;

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// 会话循环卡死时的退出码（COL-242）。与 0（正常收工）、1（启动/运行失败）、
// 3（本机已有另一个宿主、壳改走接管判定）都不同：壳读到它就按"异常退出"自愈重启，
// 而重启沿用同一个配对码（ControlledRestartPolicy），远端不需要换码。
constexpr int kHostStalledExitCode = 70;

// echo-only（或宿主没拿到平台后端）时的占位实现：只吞事件、不碰 OS。
// 有了它，InputPipeline 的统计仍然可观测，E2E 脚本也能断言策略层确实跑了。
class NullInputBackend final : public media::InputBackend {
 public:
  Status MouseAbsolute(NormPoint /*point*/, std::uint32_t /*display_id*/) override { return Status::Ok; }
  Status MouseRelative(RelDelta /*delta*/) override { return Status::Ok; }
  Status MouseButton(protocol::MouseButton /*button*/, bool /*down*/) override { return Status::Ok; }
  Status MouseWheel(std::int16_t /*delta*/) override { return Status::Ok; }
  Status Key(ScanCode /*code*/, bool /*down*/, Modifiers /*modifiers*/) override { return Status::Ok; }
  Status ReleaseAll() override { return Status::Ok; }
};

// 启动行只打印级别名：common 的 CaptureLevelName 在 capture_ladder.cpp，
// 而 win_media 的 nycdesk_common 只挑需要的典型源文件，这里用局部映射避免多引一个 TU。
const char* CaptureLevelLabel(CaptureLevel level) noexcept {
  // 顺序必须与 CaptureLevel 的枚举值一一对应。少了 lock_screen 那一档时，锁屏共享期间
  // 的 `capture_black enter level=unknown` 会让人以为「后端没报级别」，而实际是锁屏源
  // （2026-12-21 现场就是这么被误读的）。
  static const char* const kNames[] = {"wgc", "dxgi", "wgc_window", "gdi", "x11_shm",
                                       "lock_screen"};
  const std::uint32_t index = static_cast<std::uint32_t>(level);
  return index < (sizeof(kNames) / sizeof(kNames[0])) ? kNames[index] : "unknown";
}

// 编码器生命周期：Shutdown 必须显式调用（MF 的 MFT 要释放），而 unique_ptr 只析构。
struct VideoEncoderOwner {
  media::VideoEncoder* encoder{nullptr};
  VideoEncoderOwner() = default;
  VideoEncoderOwner(const VideoEncoderOwner&) = delete;
  VideoEncoderOwner& operator=(const VideoEncoderOwner&) = delete;
  ~VideoEncoderOwner() {
    if (encoder != nullptr) {
      encoder->Shutdown();
      delete encoder;
    }
  }
};

// 音频编码器的生命周期：与 VideoEncoderOwner 同一条理由（MF 的 MFT 要显式释放）。
struct AudioEncoderOwner {
  media::AudioEncoder* encoder{nullptr};
  AudioEncoderOwner() = default;
  AudioEncoderOwner(const AudioEncoderOwner&) = delete;
  AudioEncoderOwner& operator=(const AudioEncoderOwner&) = delete;
  ~AudioEncoderOwner() {
    if (encoder != nullptr) {
      encoder->Shutdown();
      delete encoder;
    }
  }
};

// input_rx 行尾的墙上时钟（微秒）：端到端延迟测量需要一个与**其它进程**可比的时刻，
// 而 SteadyClock 的刻度只是本进程内的相对值，跨进程无法对齐。system_clock 在 MSVC 上
// 由 GetSystemTimePreciseAsFileTime 支撑（亚微秒），与本机任一进程取到的值是同一时间轴。
std::uint64_t WallClockUs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// 把口令交给平台后端的**唯一**一处调用点，刻意放在日志之外。
//
// 为什么单独一个函数：口令一旦与任何日志调用出现在同一个块里，就离「某天有人顺手加一行
// 调试输出」只差一次改动；门禁（tools/ci/secret_leak_check.py）也会把这个块判成泄漏。
// 把这一跳隔出来，能让「口令只经过这里」成为结构上的事实，而不是一句注释。

UnlockResult PerformUnlock(SessionControlBackend* backend, const protocol::Unlock& request,
                           std::string* detail) {
  if (backend == nullptr) {
    return UnlockResult::NotSupported;
  }
  return backend->UnlockSession(request.password, detail);
}

// 自动解锁的学习入口（功能 2）：与 PerformUnlock 同一个理由 —— 口令只经过这类小函数，
// 不与会打印的行共处一个块。调用方只传「请求本身」，不把口令取出来命名。
Status LearnAutoUnlockFromRequest(SessionControlBackend* backend, const protocol::Unlock& request,
                                  std::string* detail, bool* learned) {
  if (backend == nullptr) {
    return Status::NotSupported;
  }
  return backend->LearnAutoUnlockPassword(request.password, detail, learned);
}

// 跨跳长度（宿主这一跳）：与上面两个函数同一个理由 —— 口令只经过这类小函数，不与任何
// 会打印的行共处一个块。日志语句里只有长度，明文只交给 RedactedLengthTag；指纹（sha8）
// 可被离线穷举还原，已删（NYCD-352 F-01，见 nycdesk/common/redact.hpp）。
void LogUnlockHop(const protocol::Unlock& request) {
  const std::string hop = RedactedLengthTag(request.password);
  std::printf("pwd_hop=host %s\n", hop.c_str());
  std::fflush(stdout);
}

}  // namespace

// 等一条会话连接：直连监听、中继票、UDP 打洞**三条**同时武装，先到先得。
//
// 返回 Ok 且 *out == nullptr = 收到停止请求（与旧的 accept 循环同一个出口：不是错误）。
//
// 为什么每拍先看监听再看票：直连是"本机已经有人在等"的那条路，让它在每一拍都先被看一眼，
// 中继票最多晚这么多毫秒被取走——票的有效期是 60s，这点延迟无所谓。
//
// 为什么中继失败**不**让宿主退出：宿主是长驻的被控端，一张过期票、一次中继抖动都不该把
// 局域网直连一起带走（"两条路互不影响"的一半就在这里）。每条失败都留 reason。
namespace {

constexpr std::uint32_t kDirectPollMs = 200;

// 打洞腿自己的轮询节奏：与直连同一档。回调在"没人想打洞"时只做一次队列空查询，
// 所以这个数只决定"新的 punch_offer 最晚多久被看见"，不决定打洞成功率。
constexpr std::uint32_t kPunchPollMs = 200;

// 日志字段只关心"第几毫秒"。刻意分两步写：一行式的 duration_cast 嵌套到处都是，
// 读的人很难看出量的是哪个区间（这里量的是"从这一条腿开始到现在"）。
std::uint64_t SinceMs(std::chrono::steady_clock::time_point began) {
  const auto span = std::chrono::steady_clock::now() - began;
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(span).count());
}

// 一次"等会话"里每条腿走到了哪一步：`session_race` 那一行的原料。
//
// 为什么值得单独一行：`session_link=relay` 只说明"这次走的是中继"，它分不开两件完全不同
// 的事 ——「中继 200 ms 就接上了，打洞那条腿同时还在跑、被干净收掉」与「中继等了 3 秒才
// 接上，因为打洞挡在前面」。并发到底有没有发生，只能靠两条腿各自的结局与耗时去判。
// 中继那条腿这一步走到哪了。**枚举而不是裸字符串**：这七种结局会原样进 `session_race`
// 日志、进现场排障脚本、也进报告里「两条腿真的并发了吗」的判据 —— 少一个值、或者拼错
// 一个值，都只会在别人 grep 日志的时候才被发现。
//
// 为什么 `rejected` 必须与 `pair_timeout` 分开（NYCD-252 B5 的后续）：中继明确回
// `ERR replay/superseded/expired` 说明**这张票死了**，换票才有救；`pair_timeout` 是
// 「票是好的，对端没来」。两者在界面上该给不同的建议，日志里也必须能一眼分开
// —— 旧实现把它们都写成 pair_timeout，用户与管理员因此都会走错下一步。
enum class RelayLegState : std::uint8_t {
  Off = 0,          // 本次会话没配中继（config.relay_grant 为空）
  None = 1,         // 配了中继，但这一拍还取不到票（或信令在重连）：正常空轮询
  Granted = 2,      // 票到手了（还没拨，或正在拨）
  Failed = 3,       // 取票失败 / 拨号失败 / 前导失败（TLS 那一跳另算）：可重试的链路问题
  PairTimeout = 4,  // 票是好的，对端没在中继上出现
  Rejected = 5,     // 中继明确拒了这张票（replay / superseded / expired / bad_token …）
  Ok = 6,           // 配上对了，这条腿赢了
};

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

struct LegFacts {
  std::string punch{"off"};  // off | ok | failed | idle | abandoned
  std::uint64_t punch_ms{0};
  RelayLegState relay{RelayLegState::Off};
  std::uint64_t grant_ms{0};  // 从开始等会话到票到手
  std::uint64_t dial_ms{0};   // 从票到手到会话 TLS 完成
  std::uint64_t elapsed_ms{0};
  // 2026-12-12：把 20 秒的空白拆到具体调用上。现场 pid 32004 的第一次等待自报
  // elapsed_ms=20347，而直接 accept / 中继取票 / 拨号 / TLS 各自花了多少一行都没有。
  std::uint64_t direct_ms{0};  // listener.Accept 累计（正常情况下每拍 200ms 空轮询）
  std::uint64_t tls_ms{0};     // 会话 TLS 握手累计（直连/中继/打洞三条腿）
};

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

}  // namespace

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

namespace {

// 启动前的认证闸门：RunHost 与长驻循环共用一份判据。
//
// 必须在开监听之前：拒绝启动意味着连端口都不开，而不是"开了端口、每来一个连接拒一次"——
// 后者仍然把"这台机器上有个 NYCDesk 在被控"告诉了同网段的任何人。长驻循环自己先开监听，
// 所以它也得先过这一道，不能只靠 RunHost 兜底。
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

}  // namespace


Status RunHost(const HostConfig& config) {
  const Status start = ValidateHostStart(config);
  if (!IsOk(start)) {
    return start;
  }
  const bool auth_srp = !config.require_code.empty();

  // 规范化后口令的**长度**：跨端对照的第一件事（大小写/连字符不同 → 长度就可能不同）。
  // 指纹（sha8）不在这里打，见下面认证失败的分支（R-13）。
  if (auth_srp) {
    const std::string canonical = NormalizePairCode(config.require_code);
    std::printf("srp_require_code canonical_len=%zu\n", canonical.size());
    std::fflush(stdout);
  }
  Listener* listener = config.listener;
  std::unique_ptr<Listener> owned_listener;
  Status status = Status::Ok;
  // 监听**永远**开着：直连与中继是两条同时武装的路，不是二选一（2026-12-04，NYCD-145）。
  // 以前这里是 `if (!config.relay.configured())`：选中继就不监听，等于把局域网直连关掉；
  // 反过来只监听时，蜂窝网络上的主控端拿着一个私网地址，无论等多久都到不了。
  if (listener == nullptr) {
    status = transport::OpenListener(config.bind_addr, config.port, &listener);
    if (!IsOk(status)) {
      std::fprintf(stderr, "host: 监听 %s:%u 失败（%s）\n", config.bind_addr,
                   static_cast<unsigned>(config.port), StatusName(status));
      return status;
    }
    owned_listener.reset(listener);
    PrintListenBanner(config, *listener);
  }
  // 会话通道的加密口径必须**在第一条连接之前**说清楚，否则"看起来连上了"可能其实是明文：
  //   TLS：打印本端证书 SPKI pin（客户端拿它做 --peer-tls-pin，值与身份一一对应）。
  //   明文：一行 session_tls=off + 一条 stderr 告警，绝不静默。
  // 顺序上放在 port= **之后**：冒烟脚本按"第一行是 port="解析端口。
  if (config.tls_identity != nullptr) {
    // 变量名刻意叫 spki_sha256 而不是 pin：这里打的是**公钥哈希**（公开量，客户端必须拿到它），
    // 不是口令类材料；日志门禁按标识符判断"敏感值进日志"，叫 pin 会被它正当地拦下来。
    const std::string_view spki_sha256 = config.tls_identity->SpkiPin();
    std::printf("session_tls=on spki_pin=%.*s\n", static_cast<int>(spki_sha256.size()), spki_sha256.data());
    std::fflush(stdout);
  } else {
    std::printf("session_tls=off role=host\n");
    std::fflush(stdout);
    std::fprintf(stderr, "warning: host 会话通道为**明文 TCP**（媒体与输入不加密）；仅限开发/回环\n");
  }

  // 审计：认证方式在**第一条连接之前**就落一行，与 session_tls 分开说。
  // 这两件事必须分别可读：TLS 只保护"传输不被旁听"，不认证则意味着"谁都能连"。
  // 每条会话还会再打一行带 peer= 的同类记录（见 accept 之后），两行合起来才是完整账。
  std::printf("auth mode=%s\n", auth_srp ? "srp" : "unauthenticated");
  std::fflush(stdout);

  SteadyClock clock;
  // echo-only（自动化）或宿主没拿到平台后端时用 NullInputBackend：策略层照常跑、
  // 统计照常记，但绝不碰 SendInput。自动化测试必须走这条路，避免劫持本机键鼠。
  NullInputBackend null_backend;
  media::InputBackend* const input_backend =
      (config.echo_only || config.input == nullptr) ? &null_backend : config.input;
  // 锁屏期间输入的去向由路由层决定：锁定后只走 SYSTEM 助手的锁屏通道，锁定且没有通道时
  // **拒绝**（绝不回落到本机 SendInput——那会把口令字符打进用户解锁后恢复的窗口）。
  input::LockedInputRouter input_router(*input_backend);
  input::InputPipeline pipeline(input_router, clock);
  // 结构化日志：JSON 是机器接口，摘要行供人读；两者都不含配对码/密钥原文。
  log::EventSink event_sink(std::cout);

  // 防卡键兜底：**每一条「会话真的结束」的出口各调一次**。不依赖 config.input 是否为空 ——
  // pipeline 的 release_all 计数也要能对上；echo-only 时后端是 NullInputBackend，同样安全。
  //
  // 这里刻意**没有**"只释放一次"的闩锁（2026-12-03 删，审查 1.1）：那个布尔把「先发生的那一次」
  // 当成唯一一次，于是任何一次提前调用都会让真正该放键的出口变成空操作——现场形态是
  // 「静默超时先放了一次（此刻没按键，看不出来），之后 Bye 时按着的键留在被控机上」。
  // 删掉它是安全的：`InputPipeline::ReleaseAll` 幂等（重复调用只是再抬一遍已抬起的键，
  // 见 input_pipeline.cpp 的 ReleaseAll 注释），而"每条出口只放一次"由**出口本身唯一**保证，
  // 不靠一个会提前被吃掉的开关。
  const auto release_all = [&pipeline](const char* reason_text, input::ReleaseReason why) {
    const Status release_status = pipeline.ReleaseAll(why);
    if (IsOk(release_status)) {
      std::fprintf(stderr, "host: 已释放全部注入键（%s）\n", reason_text);
    } else {
      std::fprintf(stderr, "host: ReleaseAll 失败（%s，%s）\n", reason_text, StatusName(release_status));
    }
  };
  const auto print_input_stats = [&pipeline, &event_sink]() {
    const input::InputStats& stats = pipeline.stats();
    std::printf(
        "input_stats applied=%llu dropped_stale=%llu merged_moves=%llu rejected=%llu release_all=%llu "
        "text_applied=%llu text_rejected=%llu\n",
        static_cast<unsigned long long>(stats.applied),
        static_cast<unsigned long long>(stats.dropped_stale),
        static_cast<unsigned long long>(stats.merged_moves),
        static_cast<unsigned long long>(stats.rejected),
        static_cast<unsigned long long>(stats.release_all_count),
        static_cast<unsigned long long>(stats.text_applied),
        static_cast<unsigned long long>(stats.text_rejected));
    std::fflush(stdout);
    log::Event event("input.stats");
    event.Role("host")
        .Count("applied", stats.applied)
        .Count("dropped_stale", stats.dropped_stale)
        .Count("merged_moves", stats.merged_moves)
        .Count("rejected", stats.rejected)
        .Count("release_all", stats.release_all_count)
        .Count("text_applied", stats.text_applied)
        .Count("text_rejected", stats.text_rejected);
    event_sink.Write(event);
  };

  // ---- 视频发送准备（P1-5 会话端到端）----
  // 有 --stimulus-bmp 时不需要 MediaEngine：每帧重复那张图，仍走「编码 → 分片 → 发送」真实链路。
  // 捕获失败或编码器创建失败只降级，不让宿主进程崩：联调脚本会从 host_state 看到 degraded=1。
  VideoEncoderOwner video_encoder;
  media::EncoderConfig encoder_config;
  media::CaptureBackend* capture = nullptr;
  // 锁屏画面共享（本批）：锁定时 capture 临时指向共享段读取器，解锁后换回 base_capture。
  // 这个状态必须与 input_router.locked() 同步——只换一半会让用户看着登录框打不进字。
  bool lock_capture_active = false;
  media::CaptureBackend* base_capture = nullptr;
  bool base_geometry_supported = true;
  session::LockScreenChannel* active_lock_channel = nullptr;
  // 当前采集目标屏（0 = 主屏）。主控端可以在会话中改它（见下面的 START 处理器）：
  // 帧头里的 display_id 必须跟着变成**实际采集的那块屏**，否则主控端会把一整块屏的
  // 画面当成另一块屏来解释（坐标全错，且错得看不出来）。
  std::uint32_t capture_display_id = config.display_id;
  std::vector<std::uint8_t> stimulus;
  int source_width = 0;
  int source_height = 0;
  bool capture_degraded = false;
  bool capture_failing = false;
  bool video_done = false;
  std::uint64_t video_tx_frames = 0;
  std::uint64_t video_tx_bytes = 0;
  // 本帧发出去的字节数（drain_encoded 里累加）与上一帧的大小（作为下一帧的预算估计）。
  std::uint64_t frame_wire_bytes = 0;
  std::uint32_t last_frame_bytes = 4096;
  // 被控端 GUI 的「帧率 / 码率」心跳（每秒一行）。为什么要在这里发而不是让 GUI 猜：
  // 这两个量只有宿主自己知道（编码器产出多少帧、多少字节），界面拿不到就不该编一个出来。
  std::uint64_t video_live_last_us = 0;
  std::uint64_t video_live_last_frames = 0;
  std::uint64_t video_live_last_bytes = 0;
  std::uint64_t video_tx_keyframes = 0;
  std::uint32_t last_keyframe_id = 0;
  bool have_last_keyframe_id = false;
  // 采集源的真实几何（上一帧实测）。裁剪/缩放要**先**向捕获后端要，而请求只能在 Acquire
  // 之前发 —— 那时还没有这一帧，所以用上一帧的源尺寸。分辨率变了由下面的
  // 「源几何对不上就重算」兜住（见 pump_video 里 delivered 判定那一段）。
  std::uint32_t capture_source_width = 0;
  std::uint32_t capture_source_height = 0;
  // 捕获后端**已接受**的几何请求（interfaces.hpp 的 SetFrameGeometry）。请求只在它变化时发，
  // 避免每帧一次无谓调用；被拒绝（NotSupported）就记下来，之后不再问。
  media::FrameGeometry capture_geometry_applied{};
  bool geometry_supported = true;
  std::uint32_t keyframe_spacing_samples = 0;
  bool gop_api_judged = false;
  std::uint32_t encoder_width = 0;
  std::uint32_t encoder_height = 0;
  // 这颗编码器有没有真的交出过一帧。没有的时候改媒体类型是安全的初始化（首帧几何），
  // 有过之后就只能换新对象 —— 活动 MFT 上的 Configure 会和它自己的工作线程抢状态。
  bool encoder_streamed = false;
  // 线上 frame_id 的基数（2026-12-12 CI）：编码器重建会把它自己的序号从 0 数起，而
  // 对端组帧器用「已交付的最大 frame_id」判 TooOld —— 序号一回退，新几何的每一帧都被当成
  // 过期丢掉（session_recovery 就是 last=1280x720、181 帧只解出 118）。所以发出去的号由
  // 会话层续：wire = frame_id_base + 编码器内部号。
  std::uint32_t frame_id_base = 0;
  std::uint32_t frame_id_high_water = 0;
  std::uint64_t video_frame_index = 0;
  // 对端刚请求过关键帧、还没看到首个 IDR：用于 keyframe_idr 那行自证。
  bool forced_keyframe_pending = false;
  std::uint64_t forced_keyframe_since_ms = 0;
  std::uint64_t keyframe_forces = 0;
  std::uint64_t keyframe_suppressed = 0;
  // 「请求了但没产出」的按需 IDR 数（2026-12-03，审查 6.3）。闸门放行一次请求不等于画面上
  // 多了一颗 IDR：编码器可能吞掉它、那一帧可能被"最新帧优先"丢掉、也可能被发送失败吃掉。
  // 与 keyframe_forces 成对读：请求数减去兑现数才是真正压住花屏恢复的量 —— 只看请求数会
  // 让人以为弱网恢复一直在生效。
  std::uint64_t idr_requests_unfulfilled = 0;
  // 视频帧发送失败条数（审查 3.3）。与摄像头那一路的 camera_send_failures 同一口径：
  // 链路把帧吃了是**一个可观测事实**，此前只落一行 stderr，面板上永远是 0 丢帧。
  std::uint64_t video_send_failures = 0;
  std::uint64_t suppressed_report_us = 0;
  std::uint64_t last_on_demand_idr_us = 0;
  // 上一颗按需 IDR 那一刻的对端累计收帧数：退避判据的证据基准（NYCD-150）。
  // 「对端到底收没收到」是这条闸门唯一拿得到的事实；没有它就只剩「帧数少」可猜，
  // 而静止桌面上帧数永远少 —— 那正是对端被永久压掉的原因。
  std::uint64_t peer_recv_at_last_idr = 0;
  std::uint64_t idr_tx_frame = 0;
  // 本会话是否已经在开头主动要过 IDR（NYCD-152）。`--serve` 每场都新建编码器，但"新编码器
  // 的第一包是不是 IDR"从来没有被判据盯着：换一版编码器/驱动、或者编码器从上一场继承了
  // 参考帧，首包就可能是 P 帧 —— 而对端每场都是**干净的解码器**，没有 IDR 只能等下一个 GOP，
  // 按需 IDR 闸门又按"距上一颗多久"合并，第二次连接于是可以黑很久（现场 `收帧 30 · 首帧=无`）。
  bool session_start_idr_done = false;
  // 帧节拍（微秒）：拥塞自适应会改它，所以不能是 const。
  std::uint64_t frame_interval_us =
      config.video_fps > 0 ? 1000000ull / static_cast<std::uint64_t>(config.video_fps) : 33333ull;
  // ---- 拥塞自适应（schema_rev 18）----
  // 接收端每秒一次 video_feedback；这里据此改目标，降级顺序写死：
  // 码率 → 帧率 → 分辨率（理由见 media/adaptive_rate.hpp 头注释）。
  // 没有反馈 = 老客户端：目标恒为上限，行为与 schema_rev 17 逐字节一致。
  media::ScaleRequest active_scale = config.scale;
  // ---- 可视区（schema_rev 22）----
  // 主控端在**手势结束**时上报「在看哪一块」。没有这条消息 = 老客户端 = 整帧发送，
  // 行为与 rev 21 逐字节一致（viewport_received 恒 false，下面的裁剪段不会进）。
  bool viewport_received = false;
  bool viewport_pending = false;  // 有未处理的请求（要回 ack）
  media::NormRectQ16 viewport_rect{};
  std::uint32_t viewport_device_width = 0;
  std::uint32_t viewport_device_height = 0;
  double viewport_client_scale = 1.0;
  std::uint32_t viewport_seq = 0;
  std::uint64_t viewport_request_us = 0;  // 请求到达时刻（日志里报 apply_ms）
  // 当前**真正送进编码器**的几何（不是计划）：判 "Static"（跟上一份一样就不重配、
  // 不出 IDR）与 ack 的尺寸都靠它。计划落不了地时（没有缩放后端）它是整帧。
  media::CropPlan applied_geometry{};
  bool have_applied_geometry = false;
  std::uint64_t viewport_applied = 0;
  std::uint64_t viewport_static = 0;
  std::uint64_t viewport_idr = 0;
  // 裁剪计划变了（窗口平移或输出尺寸变化）之后，**下一帧必须发出去**，哪怕静止判定说
  // 「内容没变」。判据作用在裁完缩完的那张图上：用户在一块纯色桌面/文档上平移时，
  // 新窗口的画面与旧窗口逐像素相同，静止丢帧会把这次平移永久吞掉 —— 主控端停在旧画面上，
  // 而 ack 已经告诉它「现在是新窗口」，于是它按新矩形去解释一帧旧内容。
  bool viewport_refresh_pending = false;
  // 「计划落不了地」只报一次：这条事实一次会话内不变，逐帧打印会把首因埋掉。
  bool viewport_crop_unavailable_reported = false;
  // pump_video 里填好、主循环里发出（理由见那里）。
  protocol::ViewportAck viewport_ack_out{};
  bool viewport_ack_pending = false;
  media::AdaptiveLimits adaptive_limits;
  adaptive_limits.max_kbps = config.video_bitrate_kbps;
  adaptive_limits.max_fps = config.video_fps;
  adaptive_limits.source_width =
      source_width > 0 ? static_cast<std::uint32_t>(source_width) : 0;
  adaptive_limits.max_width = config.scale.max_width;
  media::AdaptiveRateController adaptive(adaptive_limits);
  bool congestion_reported = false;
  // 上一次反馈窗口结束时的跳过计数（判「这一秒有没有被我们主动跳过帧」）与一次性的抑制日志开关。
  std::uint64_t feedback_skipped_mark = 0;
  std::uint64_t feedback_tx_mark = 0;
  // 主控端回报的实收速率（kbps）。0 = 还没收到过反馈。视频积压预算与"积压折成毫秒"都用它
  // 折算（理由见 kVideoBacklogBudgetMs 上面那段）。
  std::uint32_t feedback_link_kbps = 0;
  // 本窗口累计被阻塞的发送时长（微秒）与上一窗口末的值：差分进 feedback_gate。
  // 同步阻塞的发送路径上，这是真拥塞唯一看得见的事实。
  std::uint64_t tx_blocked_us = 0;
  std::uint64_t feedback_blocked_mark = 0;
  bool feedback_skip_reported = false;
  // 到达本端处理函数的反馈样本总数。NYCD-128 §3.4 说"40 秒只到 2 个"，而当时的日志只打
  // 第一个被忽略的样本，数不出真实条数 —— 这个计数就是为了让那句话能被复核。
  std::uint64_t feedback_samples_received = 0;
  bool adaptive_width_known = false;
  // IDR 策略（2026-12-01）：周期性关键帧的间距按码率分档（见 KeyframeIntervalForKbps），
  // 由 CodecAPI 的 GOP 属性落到 MF；实测间距与期望不符时打 gop_api=ignored。
  std::uint64_t last_idr_us = 0;
  // 最近一条反馈里「接收侧」的几个数：stats 要转述给主控端（面板上要能分清谁丢的）。
  std::uint32_t last_rx_frames = 0;
  std::uint32_t last_rx_partial_drops = 0;
  std::uint32_t last_rx_idle_ms = 0;
  std::uint16_t last_rx_rtt_ms = 0;
  std::uint32_t last_rx_lost = 0;
  std::uint32_t last_rx_late_dropped = 0;
  std::uint32_t last_rx_superseded = 0;
  std::uint64_t frames_dropped_stale = 0;
  // 超码率预算被拒发的帧数（BitrateBudget 否决）。为什么要有它：MS 软编在不可压内容上
  // 根本不执行码控（NYCD-128 实测 target 8000 实发 20137 kbps，换 CBR/改 max 逐字节相同），
  // `--bitrate` 想真的约束住'实际发出去多少'只剩发送端这一处。
  // 它**不进拥塞证据**：进证据会形成「拒发→降目标→上限更低→更多拒发」的螺旋
  // （实测一路降到 428 kbps / 1 fps）。降档只认链路/队列的证据。
  std::uint64_t frames_skipped_budget = 0;
  media::BitrateBudget bitrate_budget(config.video_bitrate_kbps);
  std::uint64_t video_submitted = 0;
  // 循环拍数。诊断「谁把会话循环堵住了」的唯一直接量：拍数掉下来就说明某一跳是同步的。
  std::uint64_t loop_iters = 0;
  std::uint64_t pump_video_calls = 0;
  std::uint64_t tick_loop_iters = 0;
  std::uint64_t tick_video_calls = 0;
  std::uint64_t tick_flush_mark_us = 0;
  std::uint64_t tick_capture = 0;
  std::uint64_t tick_submit = 0;
  std::uint64_t tick_tx = 0;
  std::uint64_t tick_stale = 0;
  std::uint64_t tick_budget = 0;
  std::uint64_t tick_skip = 0;
  // 这一秒里每一拍 `session.Pump()` 的耗时（微秒）。要**分布**而不是单点：验收判据是
  // 「p90 ≤ 50 ms、max ≤ 200 ms」（NYCD-132），而一条慢拍说明不了"这是常态还是意外"。
  // 有上界：拍数跟着会话循环跑，不设界的话一个跑很久的会话就能把这一项撑成内存泄漏。
  std::vector<std::uint32_t> tick_us_window;
  constexpr std::size_t kTickUsWindowCap = 131072;   // ≈ 2 万拍/秒的会话循环跑 6 秒
  // 编码器已经交出来的包数。它与 video_submitted 的差就是**队列深度**（喂进去但还没
  // 出来的帧）。用它而不是"已发送数"：发送失败时（对端已断）已发送数永远不涨，
  // 差值就再也回不到 0 —— 那会把"对端断了"变成"本端永久丢帧"。
  std::uint64_t video_packets_out = 0;
  // QoS 五类计数（Captain 2026-11-30 评审第 2 条）：采集 / 静止跳过 / 提交编码 / 发出 / 编码耗时
  // 必须分开。以前只有一个 dropped，现场分不清"我们没发""编码器跟不上""链路丢了"。
  std::uint64_t capture_frames = 0;
  std::vector<std::uint32_t> encode_latency_us_ring;

  // 把控制器的新目标落到编码器/节拍/缩放上。三件事必须同一次做完：
  // 分开做会出现「码率降了但 fps 还是 30」这种半档状态，日志里查不出来。
  const auto apply_adaptive = [&]() {
    const media::AdaptiveTarget& target = adaptive.target();
    const char* kind = "bitrate";
    switch (adaptive.last_step()) {
      case media::AdaptiveStepKind::Bitrate:
        kind = "bitrate";
        break;
      case media::AdaptiveStepKind::Fps:
        kind = "fps";
        break;
      case media::AdaptiveStepKind::Resolution:
        kind = "resolution";
        break;
      case media::AdaptiveStepKind::None:
        kind = "none";
        break;
    }
    // 分辨率变化由缩放那一跳体现：下一帧的 width/height 与基线不同，
    // FrameChangeDetector::Analyze 会判"尺寸变了"→ 作废基线并强制发一帧（见 frame_change.hpp）。
    // 所以这里不需要（也不应该）手动 Reset：fps/码率变化时画面内容没变，基线就该继续有效。
    active_scale.max_width = target.width;
    if (target.fps > 0 && target.fps != config.video_fps) {
      frame_interval_us = 1000000ull / static_cast<std::uint64_t>(target.fps);
    } else {
      frame_interval_us = config.video_fps > 0
                              ? 1000000ull / static_cast<std::uint64_t>(config.video_fps)
                              : 33333ull;
    }
    if (video_encoder.encoder != nullptr && encoder_config.target_bitrate_kbps != target.kbps) {
      encoder_config.target_bitrate_kbps = target.kbps;
      encoder_config.max_bitrate_kbps = target.kbps * 3u / 2u;
      bitrate_budget.SetTargetKbps(target.kbps);
      // GOP 跟着码率档走（60/40/25 帧）：IDR 开销与"恢复延迟"的平衡点是码率的函数。
      encoder_config.keyframe_interval =
          static_cast<std::uint8_t>(media::KeyframeIntervalForKbps(target.kbps));
      // 码率只改输出类型上的均值属性：对同步 MFT（软编）这是既有路径，实测稳定。
      // 尺寸变化不走这里 —— 那条路径要新建编码器（见 pump_video 里的 rebuild_encoder）。
      const Status reconfigured = video_encoder.encoder->Configure(encoder_config);
      if (!IsOk(reconfigured)) {
        std::fprintf(stderr, "host: 自适应重配码率失败（%s）\n", StatusName(reconfigured));
      }
    }
    // 降档之后立刻要一个 IDR：不请求的话，新目标要等下一个 GOP（最长 2 秒）才见效，
    // 而这两秒正是用户看着花屏的那两秒。
    if (video_encoder.encoder != nullptr) {
      (void)video_encoder.encoder->RequestKeyframe();
      forced_keyframe_pending = true;
    }
    std::printf("adaptive step=%s from=%u to=%u reason=%s target_kbps=%u target_fps=%u "
                "target_width=%u measured_kbps=%u\n",
                kind, static_cast<unsigned>(adaptive.last_from()),
                static_cast<unsigned>(adaptive.last_to()), adaptive.last_reason(),
                static_cast<unsigned>(target.kbps), static_cast<unsigned>(target.fps),
                static_cast<unsigned>(target.width),
                static_cast<unsigned>(adaptive.measured_kbps()));
    // 地板日志（Captain 2026-11-30）：只打「不降了」看不出为什么降不动。分成两行是因为
    // 「到了地板」与「本来就要降」是两种状态：前者需要人去调 --max-width 或查链路，
    // 后者是自适应正常干活。
    // 三级诊断（Captain 2026-12-01 第 5 条）：每次生效值变化都把"设置值 → 生效值 →
    // 实际输出"打出来，不一致就带原因。用户定位"200 kbps"时缺的就是这一行。
    // 参数顺序按 ParamTrace 的声明序（C++17 没有指定初始化器）。
    std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                            "bitrate_kbps", config.video_bitrate_kbps, target.kbps,
                            adaptive.measured_kbps() == 0
                                ? -1
                                : static_cast<std::int64_t>(adaptive.measured_kbps()),
                            "adaptive"})
                            .c_str());
    std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                            "fps", config.video_fps, target.fps, -1, "adaptive"})
                            .c_str());
    std::printf("%s\n",
                media::FormatParamTrace(media::ParamTrace{
                    "width",
                    config.scale.max_width == 0 ? source_width : config.scale.max_width,
                    target.width == 0 ? source_width : target.width, -1, "adaptive_resolution"})
                    .c_str());
    std::fflush(stdout);
    if (adaptive.last_floor_hit()) {
      std::printf("adaptive floor=%u reason=resolution_floor width_target=%u target_kbps=%u\n",
                  static_cast<unsigned>(adaptive.bitrate_floor_kbps()),
                  static_cast<unsigned>(target.width), static_cast<unsigned>(target.kbps));
    }
    std::fflush(stdout);
  };

  // ---- 静止检测（四件套之一）----
  //
  // 判据在 common（frame_change.cpp），这里只做会话策略：跳不跳、心跳什么时候补。
  // 为什么基线跟着「发送」走而不是跟着「采集」走：主控端屏幕上现在是什么，取决于最后
  // 一次**发出去**的帧；把没发的帧记进基线，下一刻的差异就以客户端从没见过的画面为参照，
  // 画面会在两者之间来回跳。（Commit 只在 Encode 成功之后调用。）
  media::FrameChangeDetector change_detector(config.change);
  // 最近一帧的脏区统计：每帧覆盖写，每秒随 session.stats 推给主控端（诊断面板读）。
  media::ChangeResult last_change{};
  std::uint64_t video_skipped_frames = 0;
  std::uint64_t static_enter_us = 0;
  std::uint64_t static_report_us = 0;
  bool static_active = false;
  // 画面**实质上静止**（NYCD-321 F2）：静止态本身，或最近一次"离开静止"的脏区小到只可能是
  // 光标/插入符/托盘小动效。它喂给 feedback_gate 的 content_static —— 静止期间自适应目标
  // 必须冻结（现场 10 分钟 55 次步进，桌面一动不动；根因是静止期实收速率塌到 1–5 kbps，
  // 在途积压被折算成几秒，被当成拥塞证据）。
  bool content_static = false;
  // 全黑帧的账（NYCD-133）。为什么它与静止**分两套**：静止的语义是「这一帧和上一次发出去的
  // 一样」，全黑帧当然也一样 —— 改前两者共用 static_active / video_skipped_frames，于是
  // 「一片漆黑」与「一屏静止文档」在日志里逐字相同（`video_static enter` + skipped 一路涨），
  // 而 capture_degraded 只由「捕获级别降级 / 硬错误 / 编码器建不起来」产生，它从没看过帧的内容：
  // WSLg 抓到全零帧的宿主就报 capture_degraded=0（NYCD-130 实测，frames=3 bytes=6232）。
  //
  // 判据不在这里另立一份：BlackFrameDetector 是 G0「黑屏可恢复」唯一的那套阈值（引擎与
  // 回退阶梯用的都是它）；连黑阈值取 LadderPolicy 的同一个数，也不另立第二处。
  BlackFrameDetector black_detector;
  const std::uint32_t black_frames_to_degrade = LadderPolicy{}.black_frames_to_fallback;
  std::uint64_t capture_black_frames = 0;     // 判黑帧总数（含被发送的那些）
  std::uint64_t capture_black_skipped = 0;    // 其中没有编码/发送的
  std::uint32_t capture_black_streak = 0;     // 当前连续判黑帧数
  std::uint32_t capture_black_degradations = 0;
  // 「这一帧也不能拿去编码」的帧（NoData / BlankSurface）单独记一笔：它们比全黑更严重
  // （缓冲本身不合法），处置也不一样 —— 绝不送进编码器（编码器会按 stride×height 读，
  // 短缓冲那一下是越界读），只记账 + 跳过。
  std::uint64_t capture_unusable_frames = 0;
  // 「缩放这一步把好画面变成了黑画面」（NYCD-150）：判黑只看源帧时，这一类故障在日志里
  // 完全不存在。计数 + 自愈（停用缩放，退回整帧）两件事，理由见 pump_video 里那一处。
  std::uint64_t capture_scale_black = 0;
  std::uint64_t scale_black_report_us = 0;
  bool scale_disabled = false;
  std::uint64_t capture_black_since_us = 0;   // 本次连黑从哪一刻开始
  std::uint64_t capture_black_report_us = 0;
  bool capture_black_active = false;
  // 像素级复核的账：跑了多少帧、其中多少帧靠复核翻回「在变」。这两个数直接回答
  // 「复核是不是湿的」—— 永远为 0 的计数器看起来和「修好了」一模一样（NYCD-23 的教训）。
  // 「对端有没有画面」（NYCD-148）。判据与理由在 media/peer_picture.hpp；这里只做两件事：
  // 把接收侧自报的 recv_frames 累计起来，以及在静止判定的那一拍问一句「该不该强行发」。
  media::PeerPictureGate peer_picture;
  std::uint64_t peer_recv_frames_total = 0;  // 对端累计收到的完整帧数（接收侧自报）
  std::uint64_t peer_norecv_reports = 0;     // 我们为「对端一帧没有」强制发送过多少次
  std::uint64_t peer_norecv_report_us = 0;   // 这一行的节流（每 5 秒最多一行）
  std::uint64_t edge_recheck_frames = 0;
  std::uint64_t edge_changed_frames = 0;
  std::uint64_t scattered_bbox_reports = 0;
  // 文字保护区：掩码每帧重新检测（只在对要发的帧上做），强度由启动参数决定；
  // 自动模式下开关由 TextProtectGate 按目标码率双阈值滞回决定。
  media::TextMask text_mask;
  media::TextProtectGate text_protect_gate(config.text_protect_enter_kbps,
                                           config.text_protect_exit_kbps);
  // 内层门：文字覆盖率双阈值滞回（进入高、退出低），挡住「覆盖率在阈值附近抖动」导致的
  // 逐帧开关。两层门的日志分别带 reason=kbps 与 reason=coverage，事后能分清是哪一层动的。
  media::TextCoverageGate coverage_gate(config.text_protect_enter_ratio,
                                        config.text_protect_exit_ratio);
  media::RegionFilterConfig active_filter = config.region_filter;
  std::vector<std::uint8_t> stimulus_filtered;
  double text_coverage_sum = 0.0;
  std::uint64_t text_filter_frames = 0;
  std::uint64_t video_started_us = 0;

  // ---- 会话中途故障的恢复（捕获/编码两条通道）----
  //
  // 为什么需要：Acquire 的硬错误（DXGI 复制会话 ACCESS_LOST 后**永久**失效、GDI 在安全
  // 桌面上 BitBlt 失败）和会话中途的 Encode/Configure 失败都不是「配置错」，重新 Init /
  // 重建编码器就能恢复。修复前这两种错误都只打一行日志就再也不动 —— 前者没人再 Init，
  // 后者直接把 video_done 置位 —— 于是画面永久定格，而日志里没有后续任何一行。
  // 用户报的「连上之后会话中途画面丢失、没有对应日志」就是这个形态。
  //
  // 判据交给 common 的 FaultBackoff（阈值 + 指数退避，带单测）：一帧偶发错误不重建，
  // 连续坏才动手；动手过一次之后按 250ms→500ms→…→4s 递增，绝不每帧 Initialize。
  FaultBackoffPolicy recovery_policy;
  FaultBackoff capture_backoff(recovery_policy, clock);
  FaultBackoff encoder_backoff(recovery_policy, clock);
  std::uint64_t capture_recoveries = 0;
  std::uint64_t encoder_recoveries = 0;
  std::uint64_t encoder_rebuild_failures = 0;
  // 上一次「比对显示器几何」的时刻（1s 一次，EnumerateDisplays 不便宜）。
  std::uint64_t last_geometry_check_us = 0;
  // 几何不符的**连续**次数：分辨率正在切换的那一两拍会比画面晚，单次不符不足以下结论。
  std::uint32_t geometry_mismatch_streak = 0;
  std::uint64_t last_geometry_reinit_us = 0;
  // 停滞观测：最近一次真正发出帧的时刻。链路活着但一秒都没出帧，就是用户看到的「定格」，
  // 必须留一行日志 —— 否则事后只有「画面没了」这句话可查。
  std::uint64_t last_tx_us = 0;
  // 最后一帧的副本：桌面静止时采集后端不产帧（WGC/DXGI 的 NoFrame 语义），
  // 而主控端要一颗 IDR 才能起画面 —— 没有帧可挂，关键帧就永远发不出去，
  // 用户看到的是黑屏（2026-12-22 现场：`capture=0 submit=0 tx=0`、`frame_id` 卡死）。
  // 所以静止超过 2 秒就把这一帧重新提交一次，并强制要一颗 IDR。
  std::vector<std::uint8_t> last_frame_copy;
  std::uint32_t last_frame_width = 0;
  std::uint32_t last_frame_height = 0;
  std::uint32_t last_frame_stride = 0;
  std::uint64_t stall_reported_us = 0;
  // 采集源「按设计就没有新帧」（WGC/DXGI 都是内容变化驱动，静态桌面只回 Timeout）：
  // 这种静默不是故障，不能报成 stall —— 否则用户开着全屏图片时日志会每秒刷一条
  // 「画面定格」，把真故障埋掉。
  bool capture_idle = false;
  bool gap_pending = false;

  // ---- 光标通道（schema_rev 26，NYCD-201）----
  //
  // 协商状态 + 最近一帧的几何与时间戳。为什么视频几何要在这里留一份：光标坐标必须与
  // **正在显示的那一帧**同一时间线（§3.5），而帧的 pts 是「帧号 × 帧间隔」的虚拟时间，
  // 墙钟换不出来。采样光标时用最近一帧的 pts 打戳，主控端据此把光标对齐到那一帧。
  bool cursor_channel_active = false;
  std::uint32_t cursor_frame_width = 0;
  std::uint32_t cursor_frame_height = 0;
  std::uint64_t cursor_last_pts_us = 0;
  // 主控端自报的会话标识（只有它发过 START 才有；空串不是错误，START 里的 session_id 可缺省）。
  std::string cursor_session_id;
  std::uint64_t cursor_report_ms = 0;

  if (config.video) {
    if (!config.stimulus_bmp.empty()) {
      const Status loaded =
          media::ReadBmpBgra32(config.stimulus_bmp, &stimulus, &source_width, &source_height);
      if (!IsOk(loaded)) {
        std::fprintf(stderr, "host: 读取激励图 %s 失败（%s），视频降级\n",
                     config.stimulus_bmp.c_str(), StatusName(loaded));
        capture_degraded = true;
      }
    } else if (config.capture != nullptr) {
      // A3：先探测后降级。按阶梯顺序逐级 Init，首个成功即采用；成功级别低于首选
      // 时置 capture_degraded（E5 证据：capture_level=gdi capture_degraded=1）。
      // --capture 显式指定时为强制：只试该级别，失败就整体降级（不偷偷换后端）。
      //
      // 级别表由宿主壳按平台注入（HostConfig::capture_ladder）。common **不再**自带
      // Windows 四级链：在只有一档 X11 的平台上，那张表会先白试 wgc/dxgi/wgc_window
      // 三个不存在的级别，日志里出现从未发生过的降级（NYCD-47）。表为空时只试
      // capture_preferred 这一档 —— 「只试真的存在的那一档」是最诚实的兜底。
      const CaptureLevel single_level[1] = {config.capture_preferred};
      const CaptureLevel* ladder =
          config.capture_ladder.empty() ? single_level : config.capture_ladder.data();
      const std::size_t ladder_size =
          config.capture_ladder.empty() ? std::size_t{1} : config.capture_ladder.size();
      std::size_t start_index = 0;
      for (std::size_t i = 0; i < ladder_size; ++i) {
        if (ladder[i] == config.capture_preferred) {
          start_index = i;
          break;
        }
      }
      const std::size_t end_index = config.capture_forced ? start_index + 1 : ladder_size;
      media::CaptureRequest request;
      request.display_id = config.display_id;
      request.max_fps = config.video_fps;
    request.allow_cursor = !cursor_channel_active;
      // 光标通道已经生效时，重建采集也不能把指针重新烘进帧（否则客户端会画出两个光标）。
      request.allow_cursor = !cursor_channel_active;
      for (std::size_t i = start_index; i < end_index; ++i) {
        request.preferred = ladder[i];
        const Status capture_status = config.capture->Init(request);
        if (IsOk(capture_status)) {
          capture = config.capture;
          capture_degraded = !config.capture_forced && ladder[i] != config.capture_preferred;
          if (capture_degraded) {
            std::fprintf(stderr, "host: 捕获降级 %s → %s\n", CaptureLevelLabel(config.capture_preferred),
                         CaptureLevelLabel(ladder[i]));
          }
          break;
        }
        std::fprintf(stderr, "host: 捕获级别 %s 初始化失败（%s）\n", CaptureLevelLabel(ladder[i]),
                     StatusName(capture_status));
      }
      if (capture == nullptr) {
        std::fprintf(stderr, "host: 捕获全部尝试级别均失败，视频降级\n");
        capture_degraded = true;
      }
    } else {
      std::fprintf(stderr, "host: --video 缺少捕获后端或 --stimulus-bmp，视频降级\n");
      capture_degraded = true;
    }

    // 真实捕获的首帧尺寸未知：先用 MediaConfig 口径的 1920x1080 建编码器，
    // 首帧到达后按实际宽高重配（Configure 是幂等的）。
    const int initial_width = source_width > 0 ? source_width : 1920;
    const int initial_height = source_height > 0 ? source_height : 1080;
    encoder_config = MakeHostEncoderConfig(config, initial_width, initial_height);
    media::VideoEncoder* raw_encoder = nullptr;
    const Status created = media::CreateVideoEncoder(encoder_config, &raw_encoder);
    if (IsOk(created) && raw_encoder != nullptr) {
      video_encoder.encoder = raw_encoder;
      encoder_width = static_cast<std::uint32_t>(initial_width);
      encoder_height = static_cast<std::uint32_t>(initial_height);
    } else {
      std::fprintf(stderr, "host: 创建编码器失败（%s），视频降级\n", StatusName(created));
      capture_degraded = true;
    }

    // 启动行：脚本据此判断「到底有没有在捕获、有没有在编码」，而不是靠猜。
    // 编码器品牌名取自编码器本身（VideoEncoder::kind），不写死字面量：mf_software 是
    // Media Foundation 的牌子，Linux 上没有 MF，写死会让运维去查本机不存在的组件（NYCD-47）。
    const char* level_name = capture != nullptr ? CaptureLevelLabel(capture->level()) : "none";
    const char* encoder_name =
        video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind()) : "none";
    // requested 与 actual 必须分开打：用户要硬编、实际拿到软编，就是一次回退，
    // 而"回退发生了"这件事只能从这两列的差里看出来（平台层的 encoder_fallback 行给原因）。
    // 「选了什么、为什么」必须同一条：requested/actual 两列只能看出有没有回退，
    // 看不出这一轮凭什么做了这个决定（2026-12-09 NYCD-200）。why 的取值就是决策表的四行。
    const char* encoder_why =
        video_encoder.encoder == nullptr
            ? "create_failed"
            : video_encoder.encoder->kind() == media::EncoderKind::MfHardware
                  ? "hardware_usable"
                  : (config.encoder_choice == HostConfig::EncoderChoice::MfSoftware
                         ? "explicit_software"
                         : "hardware_unavailable_fallback");
    std::printf("encoder_choice requested=%s actual=%s why=%s\n",
                config.encoder_choice == HostConfig::EncoderChoice::MfHardware ? "mf_hardware"
                : config.encoder_choice == HostConfig::EncoderChoice::Auto   ? "auto"
                                                                             : "mf_software",
                encoder_name, encoder_why);
    std::fflush(stdout);
    std::printf("host_state capture_level=%s capture_degraded=%d encoder=%s\n", level_name,
                capture_degraded ? 1 : 0, encoder_name);
    std::fflush(stdout);
    log::Event capture_event("capture.state");
    capture_event.Role("host")
        .CaptureLevel(level_name)
        .Count("degraded", capture_degraded ? 1u : 0u)
        .Text("encoder", encoder_name);
    event_sink.Write(capture_event);
  }

  // 屏表（schema_rev 10）：被控端**自己枚举到**的显示器表，随 START 回报主控端。
  // 为什么在会话层再枚举一次，而不是复用 signaling.register 那份：注册可能发生在显示器
  // 热插拔之前，而 START 描述的是**这一次会话**的事实。两者同源（同一个拼装点
  // common/display_wire.cpp），不是两份口径。
  // capture 为空（激励图 / 视频降级）时留空表 = 「只有一块屏」，与缺省语义一致。
  std::vector<protocol::Display> host_displays;
  if (capture != nullptr) {
    host_displays = ToProtocolDisplays(capture->EnumerateDisplays());
  }

  // ---- 摄像头（schema_rev 21）----
  //
  // 状态机在 common/session/camera_session.cpp（可离线单测）；这里只做三件事：
  // 把 camera_start/stop 接到它、按「桌面优先」的节奏取帧编码、把每次状态变化如实回报。
  CameraSession camera({config.allow_camera, config.camera_backend});
  VideoEncoderOwner camera_encoder;
  media::EncoderConfig camera_encoder_config;
  std::uint32_t camera_encoder_width = 0;
  std::uint32_t camera_encoder_height = 0;
  std::uint64_t next_camera_us = 0;
  std::uint64_t camera_frame_index = 0;
  std::uint64_t camera_tx_frames = 0;
  std::uint64_t camera_tx_bytes = 0;
  std::uint64_t camera_tx_keyframes = 0;
  std::uint64_t camera_dropped_stale = 0;
  std::uint64_t camera_send_failures = 0;
  bool camera_congested = false;
  // 摄像头那一路**自己**的按需 IDR 账（NYCD-256）。
  //
  // 为什么必须各自一份：桌面与摄像头是两个编码器、两条独立的参考链、两块独立的解码器。
  // 共用一份账时，一颗给桌面要的 IDR 就把摄像头那 500ms 的合并窗口吃掉（反之亦然），
  // 而这两颗 IDR 谁也替不了谁 —— 现场表现是"主控端要摄像头 IDR、桌面白吃一颗、摄像头照旧黑"。
  std::uint64_t camera_last_on_demand_us = 0;
  // 上一颗**真的交出去**的摄像头 IDR 那一刻的 camera_tx_frames（闸门的帧数判据用它）。
  std::uint64_t camera_idr_tx_frame = 0;
  std::uint64_t camera_keyframe_forces = 0;
  std::uint64_t camera_keyframe_suppressed = 0;
  bool camera_forced_keyframe_pending = false;
  // 每秒一行的 camera_live（判据要能回答"这一秒是 0 帧"）。
  //
  // 为什么不在发帧成功时打：老写法只有发出帧才有日志，而这次要查的正是"一帧都没发出去"，
  // 那一刻恰恰什么都不会打。节拍必须来自会话循环，与有没有帧无关。
  std::uint64_t camera_live_last_ms = 0;
  std::uint64_t camera_live_last_frames = 0;
  std::uint64_t camera_live_last_bytes = 0;

  // ---- 麦克风（schema_rev 24）----
  //
  // 与摄像头同构，但有三处**刻意**的不同，三条都是需求本身：
  //   1. 不看桌面这一拍有没有帧。音频是实时流：视频静止时它必须照常出声（static_skip
  //      一跳帧，用户听到的就是断续的音频）。摄像头反过来是「桌面优先」，因为它是辅助画面。
  //   2. 有自己的编码器与自己的发车道：桌面/摄像头的编码器重建不会碰它，文件传输也不会
  //      把它顶成几秒静音。
  //   3. 设备在推流中消失 → 立刻转 Error{AUDIO_NO_DEVICE} 并回报，**绝不**用静音续命。
  AudioSession audio({config.allow_audio, config.audio_backend});
  AudioEncoderOwner audio_encoder;
  media::AudioEncoderConfig audio_encoder_config;
  std::uint64_t audio_frame_index = 0;
  std::uint64_t audio_tx_frames = 0;
  std::uint64_t audio_tx_bytes = 0;
  std::uint64_t audio_send_failures = 0;
  // 设备消失/编码失败时那一段没发出去的帧数：丢帧要如实记账，
  // 不许让它悄悄表现为"对端那边一直很安静"。
  std::uint64_t audio_dropped_frames = 0;
  // 采集时间戳（微秒）→ 线上 timestamp_ms 的基准：录音卡的第一块通常不从 0 起，
  // 减掉第一块的时间戳，主控端的抖动缓冲才有可比的时间轴。
  std::uint64_t audio_first_pts_us = 0;
  bool audio_have_first_pts = false;
  // ---- 电平/增益/延迟（NYCD-198「声音特别小」那一半）----
  //
  // 每秒一行 audio_live，四个数是用户的一句话拆出来的：「特别小」→ rms_dbfs，
  // 「调大了有杂音」→ gain_applied_db 与 limited_blocks，「听起来延迟大」→ enc_ms/queue_ms。
  // 累计量在这里，窗口量在 audio_live_* 里（窗口每秒清零，累计值要给 session 结束那行）。
  // 自动增益（COL-230）：把采集电平自动抬到接近满刻度。用户报「音量偏小且调不动」的
  // 根因是**源就小**（媒体音量顶格时音量键只能往小调），不是播放端被压。
  media::AudioAgc audio_agc;
  std::uint64_t audio_level_samples = 0;
  double audio_level_sum_squares = 0.0;
  double audio_level_peak_dbfs = media::kSilentDbfs;
  std::uint64_t audio_gain_limited_blocks = 0;
  std::uint64_t audio_gain_clipped_samples = 0;
  double audio_gain_applied_db_min = 0.0;
  double audio_gain_applied_db_max = 0.0;
  bool audio_gain_seen = false;
  std::uint64_t audio_live_window_ms = 0;
  std::uint64_t audio_live_window_frames = 0;
  std::uint64_t audio_live_window_bytes = 0;
  std::uint64_t audio_live_window_samples = 0;
  double audio_live_window_sum_squares = 0.0;
  double audio_live_window_peak_dbfs = media::kSilentDbfs;
  std::uint64_t audio_live_window_limited = 0;
  std::uint64_t audio_live_window_clipped = 0;
  std::uint64_t audio_live_window_enc_us = 0;
  std::uint64_t audio_live_window_queue_us = 0;
  std::uint64_t audio_live_window_latency_frames = 0;
  // 最近一次 Encode 提交的时刻。
  //
  // 为什么只留**一个**时刻而不是按块排队的队列：采集块的粒度与编码包的粒度不一样
  // （10 ms 的 PCM 块攒成 21 ms 的 AAC 帧），队列会以 2:1 的比例越长越长 ——
  // 实测 enc_ms 每秒涨 550 ms，而帧率完全正常。那个数字看起来非常像"编码器越来越慢"，
  // 实际是记账口径错了。用最近一次提交时刻算出的，是"编码器里最年轻的那份 PCM 已经等了
  // 多久"，有界、可解释，且不会随会话时长漂移。
  std::uint64_t audio_last_submit_us = 0;
  // 施加增益要改样本，而 CaptureBackend 给的是**只读**视图（它指向后端自己的环形缓冲）：
  // 就地改会污染后端，所以复制到这个缓冲再改。容量按会话复用，不在 21 ms 的路径上分配。
  std::vector<std::int16_t> audio_gain_buffer;
  // 退出时释放麦克风（隐私设备不能留在后台采着）。
  struct AudioShutdownGuard {
    AudioSession* session{nullptr};
    ~AudioShutdownGuard() {
      if (session != nullptr) {
        session->Shutdown();
      }
    }
  } audio_shutdown{&audio};

  const auto release_audio_encoder = [&]() {
    if (audio_encoder.encoder != nullptr) {
      audio_encoder.encoder->Shutdown();
      delete audio_encoder.encoder;
      audio_encoder.encoder = nullptr;
    }
  };
  const auto ensure_audio_encoder = [&]() -> bool {
    if (audio_encoder.encoder != nullptr) {
      return true;
    }
    audio_encoder_config.sample_rate = audio.sample_rate();
    audio_encoder_config.channels = audio.channels();
    audio_encoder_config.bitrate_kbps = audio.kbps();
    media::AudioEncoder* raw = nullptr;
    const Status created = media::CreateAudioEncoder(audio_encoder_config, &raw);
    if (!IsOk(created) || raw == nullptr) {
      std::printf("audio_encoder ok=0 reason=%s\n", StatusName(created));
      std::fflush(stdout);
      return false;
    }
    audio_encoder.encoder = raw;
    const std::string_view kind = raw->kind();
    std::printf("audio_encoder ok=1 sample_rate=%u channels=%u kbps=%u frame_ms=%u kind=%.*s\n",
                static_cast<unsigned>(audio.sample_rate()),
                static_cast<unsigned>(audio.channels()), static_cast<unsigned>(audio.kbps()),
                static_cast<unsigned>(raw->frame_ms()), static_cast<int>(kind.size()),
                kind.data());
    std::fflush(stdout);
    return true;
  };

  const auto release_camera_encoder = [&]() {
    if (camera_encoder.encoder != nullptr) {
      camera_encoder.encoder->Shutdown();
      delete camera_encoder.encoder;
      camera_encoder.encoder = nullptr;
    }
    camera_encoder_width = 0;
    camera_encoder_height = 0;
    // 请求挂在那个实例上：实例没了，"这一颗 IDR 已上路"的欠账也一并作废。
    camera_forced_keyframe_pending = false;
  };

  // 摄像头编码器是**独立实例**：它与桌面编码器不共享码率/自适应状态。
  // 共享会让摄像头的拥塞把桌面画质一起拖下去 —— 而桌面流的优先级更高，
  // 这是本条要求里最不能错的一侧。
  const auto ensure_camera_encoder = [&](std::uint16_t width, std::uint16_t height) -> bool {
    if (camera_encoder.encoder != nullptr && camera_encoder_width == width &&
        camera_encoder_height == height) {
      return true;
    }
    release_camera_encoder();
    camera_encoder_config.width = width;
    camera_encoder_config.height = height;
    camera_encoder_config.fps = camera.effective_fps();
    camera_encoder_config.target_bitrate_kbps = camera.effective_kbps();
    camera_encoder_config.max_bitrate_kbps = camera.effective_kbps() * 3u / 2u;
    // 摄像头关键帧间隔 2 秒（15fps × 30）：间隔太短会在辅助流上烧带宽，
    // 太长则丢一帧之后花屏要等很久才恢复。
    camera_encoder_config.keyframe_interval = 30;
    media::VideoEncoder* raw = nullptr;
    const Status created = media::CreateVideoEncoder(camera_encoder_config, &raw);
    if (!IsOk(created) || raw == nullptr) {
      std::printf("camera_encoder ok=0 size=%ux%u reason=%s\n"
, static_cast<unsigned>(width),
                  static_cast<unsigned>(height), StatusName(created));
      std::fflush(stdout);
      return false;
    }
    camera_encoder.encoder = raw;
    camera_encoder_width = width;
    camera_encoder_height = height;
    std::printf("camera_encoder ok=1 size=%ux%u fps=%u kbps=%u encoder=%s\n"
,
                static_cast<unsigned>(width), static_cast<unsigned>(height),
                static_cast<unsigned>(camera.effective_fps()),
                static_cast<unsigned>(camera.effective_kbps()),
                media::EncoderKindName(camera_encoder.encoder->kind()));
    std::fflush(stdout);
    // 新编码器的第一包必须是 IDR（与桌面那条「会话开头主动要一颗」同一条理由，NYCD-152）：
    // 摄像头解码器是主控端**新建**的，手上没有参考帧，而"等下一个 GOP"最多要 2 秒 ——
    // 那 2 秒正是用户眼里的「摄像头开着、画面没有」。编码器重建（拥塞降分辨率）也走这里。
    if (IsOk(camera_encoder.encoder->RequestKeyframe())) {
      ++camera_keyframe_forces;
      camera_last_on_demand_us = clock.NowUs();
      camera_forced_keyframe_pending = true;
      std::printf("camera_keyframe_force stream=%u reason=encoder_created frame_id=0 encoder=ok\n",
                  static_cast<unsigned>(kCameraStreamId));
      std::fflush(stdout);
    }
    return true;
  };

  // 摄像头那一路的按需 IDR：判据复用桌面那份纯函数（idr_gate.hpp），**状态与目标编码器
  // 各自一份**。主控端说"我的摄像头解码器没有参考帧"（Recovery）时，能救它的只有摄像头
  // 编码器交出的那一颗：桌面那颗到不了这块解码器手里。
  const auto request_camera_idr_gated = [&](const std::string& reason, std::uint32_t frame_id,
                                            bool peer_needs_reference) -> Status {
    if (camera_encoder.encoder == nullptr) {
      std::printf("camera_keyframe_force stream=%u reason=%s frame_id=%u encoder=none\n",
                  static_cast<unsigned>(kCameraStreamId), reason.c_str(), frame_id);
      std::fflush(stdout);
      return Status::NotSupported;
    }
    media::IdrRequestInput idr_in;
    idr_in.bypass_gate = false;
    idr_in.now_us = clock.NowUs();
    idr_in.last_on_demand_us = camera_last_on_demand_us;
    idr_in.frames_since_idr =
        camera_tx_frames >= camera_idr_tx_frame ? camera_tx_frames - camera_idr_tx_frame : 0;
    idr_in.tx_frames = camera_tx_frames;
    // video_feedback 目前只报桌面那一路，摄像头这一路**没有**"对端收到几帧"的证据，
    // 判据因此落在"没有证据"那一侧（1 秒一次、不按帧数退避），理由见 idr_gate.hpp 头注释。
    idr_in.peer_feedback_seen = false;
    idr_in.peer_recv_frames = 0;
    idr_in.peer_recv_at_last_idr = 0;
    idr_in.peer_needs_reference = peer_needs_reference;
    const media::IdrVerdict verdict = media::DecideIdrRequest(idr_in);
    if (verdict != media::IdrVerdict::Allow) {
      ++camera_keyframe_suppressed;
      std::printf("camera_keyframe_suppressed stream=%u reason=%s total=%llu\n",
                  static_cast<unsigned>(kCameraStreamId),
                  verdict == media::IdrVerdict::Merge ? "rate" : "backoff",
                  static_cast<unsigned long long>(camera_keyframe_suppressed));
      std::fflush(stdout);
      return Status::Busy;
    }
    camera_last_on_demand_us = idr_in.now_us;
    const Status forced = camera_encoder.encoder->RequestKeyframe();
    std::printf("camera_keyframe_force stream=%u reason=%s frame_id=%u encoder=%s\n",
                static_cast<unsigned>(kCameraStreamId), reason.c_str(), frame_id,
                IsOk(forced) ? "ok" : StatusName(forced));
    std::fflush(stdout);
    if (!IsOk(forced)) {
      return forced;
    }
    ++camera_keyframe_forces;
    camera_forced_keyframe_pending = true;
    return Status::Ok;
  };

  // 等一条会话连接：直连与中继两条路**同时**武装，先到先得。
  //
  // TLS 握手放在 accept 之后、Channel 之前：Channel 只认识"已加密、已验身份"的流。
  // 握手失败（老客户端明文直连、错 pin 的客户端、半开连接）**继续接而不是退出**：
  // 一次坏连接不该把被控端带走 —— 这就是"新宿主 × 老客户端"那一格的行为定义。
  std::unique_ptr<Socket> session_socket;
  LinkKind link = LinkKind::kDirect;
  LinkFacts link_facts;
  LegFacts legs;
  const auto wait_began = std::chrono::steady_clock::now();
  {
    std::unique_ptr<Socket> acquired;
    // listener 可能是调用方给的（长驻循环）：它由调用方持有，但**每场会话都必须还在**，
    // 所以这里用的是裸指针（RunHost 的本地 owned_listener 只在自开监听时非空）。
    const Status acquired_status = AcquireSessionSocket(config, *listener, event_sink, &acquired,
                                                       &link, &link_facts, &legs);
    if (!IsOk(acquired_status)) {
      return acquired_status;
    }
    if (acquired == nullptr) {
      return Status::Ok;  // 外部要求停：没有会话在跑，按正常退出处理
    }
    session_socket = std::move(acquired);
  }
  legs.elapsed_ms = SinceMs(wait_began);
  // 两条腿的结局、耗时、谁赢（NYCD-170）：一行回答"并发到底发生了没有"。
  //   winner=relay punch=abandoned punch_ms=210 grant_ms=180
  //     = 打洞还在跑，中继先成，打洞被干净收掉 —— 这才是并发；
  //   winner=relay punch=failed punch_ms=3010 grant_ms=120
  //     = 打洞先把预算跑完，中继才拿到票 —— 这是 NYCD-170 之前的形态，必须能一眼分开。
  std::printf(
      "session_race winner=%s punch=%s punch_ms=%llu relay=%s grant_ms=%llu dial_ms=%llu "
      "elapsed_ms=%llu direct_ms=%llu tls_ms=%llu\n",
      LinkKindName(link), legs.punch.c_str(), static_cast<unsigned long long>(legs.punch_ms),
      RelayLegName(legs.relay), static_cast<unsigned long long>(legs.grant_ms),
      static_cast<unsigned long long>(legs.dial_ms),
      static_cast<unsigned long long>(legs.elapsed_ms),
      static_cast<unsigned long long>(legs.direct_ms),
      static_cast<unsigned long long>(legs.tls_ms));
  std::fflush(stdout);
  // 这一行是"这一版真的有两条路"的逐会话证据：报告、脚本与现场排障都按它读。
  std::printf("%s\n", FormatSessionLink(link, link_facts).c_str());
  std::fflush(stdout);
  std::unique_ptr<Channel> channel =
      transport::MakeConnectedChannel(std::move(session_socket), config.channel, clock);

  // ---- 分级发送队列（先于 pump_video 声明：视频必须排在它后面才能被"编排"）----
  //
  // ★ NYCD-129：桌面与摄像头视频以前是**直接写通道**的（SendEncodedFrame(*channel, ...)），
  //   于是两件事同时成立：(1) 一次 Tick 就把整帧交给 send()，链路饱和时 send() 同步阻塞
  //   整帧的传输时间（400 kbps 的链路上实测单次 1.3 s），那一整段里这一侧既发不出也读不到
  //   任何消息 —— 反馈样本只能在下一拍才被读到；(2) `channel.stats().send_queue_messages`
  //   在 Tick 之后必然是 0，所以"发送队列积压"这条拥塞证据**永远采不到**，自适应一次都不会降。
  //   走分级队列之后，真正在途的字节由 SendQueue 按链路速率折算的时间预算夹住
  //   （channel_queue_budget_ms），写 socket 那一跳最多阻塞一个预算的量级；积压落在视频道上，
  //   是任何时刻都读得到的实数。
  transport::SendQueue send_queue(*channel, clock, transport::SendQueueConfig{});

  // 日志口径必须与实际链路一致：否则"看过 TLS 的会话"和"明文会话"在日志里分不开。
  const bool session_tls = config.tls_identity != nullptr;
  if (session_tls && config.tls_info != nullptr) {
    // 一行 `session.tls` 就是这条会话的加密证据：版本 + 对端 pin（被控端看主控端）。
    // 版本写 "1.3" / "1.2-legacy"，与 tls_provider.hpp 的口径一致。
    log::Event negotiated("session.tls");
    negotiated.Role("host")
        .Transport("tls")
        .TlsVersion(config.tls_info->negotiated_version)
        .Text("peer_pin", config.tls_info->peer_pin);
    event_sink.Write(negotiated);
  }

  // E2：配对必须在任何业务消息之前完成。失败就立刻关链路，不进入输入/视频路径，
  // 免得「认证没过但键鼠已经能动」这种最坏情况出现。
  if (auth_srp) {
    std::string peer_device;
    bool client_spoke = false;
    // schema_rev 7：把采集后端「是否画光标」随 START 上报。capture 为空（视频降级）
    // 时按 false 报，主控端据此不会在锁定态把本地光标藏掉。
    const SrpOutcome outcome =
        RunHostHandshake(*channel, clock, config.require_code, config.budget.auth_ms, &peer_device,
                         capture != nullptr && capture->cursor_baked(), host_displays,
                         &client_spoke);
    if (outcome != SrpOutcome::Ok) {
      // 直连的探测（App 只看一次证书就关）会走到这里：TLS 握手成功、一条 SRP 消息都没来。
      // 这不是认证失败，也不能当会话失败进退避 —— 若当成失败，探测本身就抬高管主的退避，
      // 紧接着的第二次连接要等的正是它（NYCD-202 的 5029ms 实测）。记成"取消"、按 Ok 收工。
      if (outcome == SrpOutcome::ChannelClosed && !client_spoke) {
        std::printf("session_cancelled reason=closed-before-auth role=host\n");
        std::fflush(stdout);
        log::Event cancelled("session.cancelled");
        cancelled.Role("host")
            .Transport(session_tls ? "tls" : "tcp")
            .Text("reason", "closed-before-auth");
        event_sink.Write(cancelled);
        channel->Close();
        return Status::Ok;
      }
      // 指纹只在**失败之后**、且显式开了 --log-code-digest 时才打（R-13）：6 位配对码只有
      // 10^6 种，sha8 可离线穷举还原成码本身，而宿主日志几乎总会被拷进报告/工单。
      // 认证失败时要比对的是「两端口令规范化后到底一不一样」，只有这一刻才需要指纹。
      // 三端同一口径：Android 的 `srp_code_failed`、信令的 `*_failed … code_sha8=`。
      if (config.log_code_digest) {
        const std::string canonical = NormalizePairCode(config.require_code);
        const crypto::Sha256Digest digest =
            crypto::Sha256(MakeSpan(reinterpret_cast<const std::uint8_t*>(canonical.data()),
                                    canonical.size()));
        std::printf("srp_require_code_failed canonical_len=%zu sha8=%02x%02x%02x%02x outcome=%s\n",
                    canonical.size(), digest[0], digest[1], digest[2], digest[3],
                    SrpOutcomeName(outcome));
        std::fflush(stdout);
      }
      return FailHandshake(*channel, outcome, "host", session_tls ? "tls" : "tcp", event_sink);
    }
    std::printf("srp_ok method=%s group=%s role=host peer=%s\n", kSrpMethod, kSrpGroup,
                peer_device.c_str());
    // 审计：本会话确实跑完了 SRP。`srp_ok` 是握手细节，`auth mode=` 是"这条会话有没有身份"
    // 的答案——报告与事后复盘都按后者读，不再靠"日志里没看到 SRP_TIMEOUT"来推断。
    std::printf("auth mode=srp peer=%s\n", peer_device.c_str());
    std::fflush(stdout);
    log::Event started("session.start");
    // link= 是**部署形态**（direct / relay），transport= 是**通道加密**（tls / tcp）。
    // 两件事分开说：混成一个字段之后，"经中继但明文"与"直连且 TLS"会被读成同一格。
    started.Role("host").Transport(session_tls ? "tls" : "tcp").Text("link", LinkKindName(link));
    event_sink.Write(started);
  } else {
    // 显式不认证（--allow-unauthenticated）：这条会话没有任何身份证据。每次连接都打一行，
    // 否则"这场裸会话"只能从"没有 srp_ok"里反推——而缺少日志与缺少认证本来就该分得开。
    std::printf("auth mode=unauthenticated peer=unverified\n");
    std::fflush(stdout);
  }

  // 所有退出路径都要留下 session.done：长稳脚本按它统计会话次数/错误率。
  const auto emit_session_done = [&event_sink, session_tls, link](const char* error_code) {
    log::Event done("session.done");
    done.Role("host").Transport(session_tls ? "tls" : "tcp").Text("link", LinkKindName(link));
    if (error_code != nullptr) {
      done.ErrorCode(error_code);
    }
    event_sink.Write(done);
  };

  // 会话结束时把发送总量打出来：E6 长稳脚本靠这一行核对「host 侧确实发了这么多帧」。
  // 帧数上限触发时也会调用（与原来那行输出保持同一格式，原有断言不受影响）。
  const auto print_video_stats = [&]() {
    // 摄像头这一路单独一行：老脚本按 "video_tx frames=" 解析桌面统计，混在一起会改口径。
    if (config.allow_camera) {
      std::printf(
          "camera_tx frames=%llu bytes=%llu keyframes=%llu dropped_stale=%llu send_failures=%llu "
          "state=%.*s forced_idr=%llu gate_suppressed=%llu\n",
          static_cast<unsigned long long>(camera_tx_frames),
          static_cast<unsigned long long>(camera_tx_bytes),
          static_cast<unsigned long long>(camera_tx_keyframes),
          static_cast<unsigned long long>(camera_dropped_stale),
          static_cast<unsigned long long>(camera_send_failures),
          static_cast<int>(protocol::CameraStreamStateName(camera.state()).size()),
          protocol::CameraStreamStateName(camera.state()).data(),
          static_cast<unsigned long long>(camera_keyframe_forces),
          static_cast<unsigned long long>(camera_keyframe_suppressed));
      std::fflush(stdout);
    }
    // 麦克风这一路同样单独一行：它的帧率是**产品承诺**（约 48 帧/秒 = 21ms 一帧），
    // 与视频的 fps 不是同一个口径，混进 video_tx 会让两个数都读不出来。
    if (config.allow_audio) {
      const std::string_view audio_state_name =
          protocol::AudioStreamStateName(audio.state());
      std::printf("audio_tx frames=%llu bytes=%llu send_failures=%llu dropped=%llu state=%.*s\n",
                  static_cast<unsigned long long>(audio_tx_frames),
                  static_cast<unsigned long long>(audio_tx_bytes),
                  static_cast<unsigned long long>(audio_send_failures),
                  static_cast<unsigned long long>(audio_dropped_frames),
                  static_cast<int>(audio_state_name.size()), audio_state_name.data());
      std::fflush(stdout);
    }
    if (!config.video) {
      return;
    }
    std::printf(
        "video_tx frames=%llu bytes=%llu keyframes=%llu forced_idr=%llu "
        "capture_recoveries=%llu encoder_recoveries=%llu encoder_rebuild_failures=%llu "
        "skipped=%llu\n",
        static_cast<unsigned long long>(video_tx_frames),
        static_cast<unsigned long long>(video_tx_bytes),
        static_cast<unsigned long long>(video_tx_keyframes),
        static_cast<unsigned long long>(keyframe_forces),
        static_cast<unsigned long long>(capture_recoveries),
        static_cast<unsigned long long>(encoder_recoveries),
        static_cast<unsigned long long>(encoder_rebuild_failures),
        static_cast<unsigned long long>(video_skipped_frames));
    // IDR 的"请求 vs 兑现"与视频发送失败：单独一行 —— "video_tx frames=" 前缀有老脚本在解析，
    // 不宜再往里塞字段；而这两个数正是"弱网花屏时间长、面板却全正常"缺的那两格。
    // 收工时仍挂着的那个请求也算未兑现（否则最后一条永远数不到）。
    if (forced_keyframe_pending) {
      forced_keyframe_pending = false;
      ++idr_requests_unfulfilled;
    }
    std::printf("video_idr requests=%llu unfulfilled=%llu gate_suppressed=%llu send_failures=%llu\n",
                static_cast<unsigned long long>(keyframe_forces),
                static_cast<unsigned long long>(idr_requests_unfulfilled),
                static_cast<unsigned long long>(keyframe_suppressed),
                static_cast<unsigned long long>(video_send_failures));
    // 静止检测与文字保护各自的账：跳了多少帧、文字区平均占比多少。
    // 与 video_tx 分开一行 —— 老脚本按 "video_tx frames=" 前缀解析，多一个字段已经够冒险，
    // 不该再把两种口径塞进同一行。
    std::printf(
        "video_quality skipped=%llu text_frames=%llu text_coverage_avg=%.3f region_filter=%d "
        "edge_recheck_frames=%llu edge_changed_frames=%llu scattered_bbox=%llu\n",
        static_cast<unsigned long long>(video_skipped_frames),
        static_cast<unsigned long long>(text_filter_frames),
        text_filter_frames == 0 ? 0.0 : text_coverage_sum / static_cast<double>(text_filter_frames),
        active_filter.active() ? 1 : 0, static_cast<unsigned long long>(edge_recheck_frames),
        static_cast<unsigned long long>(edge_changed_frames),
        static_cast<unsigned long long>(scattered_bbox_reports));
    std::fflush(stdout);
    // 全黑帧的账（NYCD-133）：一张「合法但没有任何内容」的帧既不算静止，也不能让
    // capture_degraded 一直是 0。不塞进上面那两行是同一理由（各有老脚本按前缀解析）；
    // frames 含被发送的黑帧，skipped 是其中没编码的。
    std::printf("video_peer recv_frames=%llu feedback_samples=%llu forced=%llu\n",
                static_cast<unsigned long long>(peer_recv_frames_total),
                static_cast<unsigned long long>(feedback_samples_received),
                static_cast<unsigned long long>(peer_norecv_reports));
    std::fflush(stdout);
    std::printf("capture_black frames=%llu skipped=%llu threshold=%u degradations=%u\n",
                static_cast<unsigned long long>(capture_black_frames),
                static_cast<unsigned long long>(capture_black_skipped),
                static_cast<unsigned>(black_frames_to_degrade),
                static_cast<unsigned>(capture_black_degradations));
    std::fflush(stdout);
    // 「最新帧优先」丢了多少、以及拥塞自适应到底有没有接上。老客户端（不发反馈）就是 off，
    // 行为与 schema_rev 17 逐字节一致 —— 这条结论必须能一眼看到，不靠推断。
    // 编码延迟：一帧进来多久能出去。软/硬编的差别在这个数上最直接，而它此前只进过
    // 协议里的 stats.encode_latency_p95_ms，日志里看不到 —— A/B 没法从日志复算。
    // 单独一行，不动 "video_tx frames=" 前缀（老脚本按它解析）。
    if (!encode_latency_us_ring.empty()) {
      std::vector<std::uint32_t> latency(encode_latency_us_ring);
      std::sort(latency.begin(), latency.end());
      const auto percentile = [&latency](std::size_t p) {
        const std::size_t index = (latency.size() * p) / 100u;
        return latency[index < latency.size() ? index : latency.size() - 1];
      };
      std::printf("encoder_latency p50_us=%u p95_us=%u samples=%u\n", percentile(50),
                  percentile(95), static_cast<unsigned>(latency.size()));
    }
    std::printf("video_stale dropped=%llu submitted=%llu\n",
                static_cast<unsigned long long>(frames_dropped_stale),
                static_cast<unsigned long long>(video_submitted));
    std::printf("congestion_control=%s\n", congestion_reported ? "on" : "off");
    std::fflush(stdout);
    log::Event event("video.tx");
    event.Role("host")
        .Count("frames", video_tx_frames)
        .Count("bytes", video_tx_bytes)
        .Count("keyframes", video_tx_keyframes);
    event_sink.Write(event);
  };

  // ---- 恢复动作 ----
  //
  // 两个动作都只做「重建这一件事」，判据（何时该动）留给 FaultBackoff：
  //   * reinit_capture：用**当前级别**重新 Init。DXGI 的复制会话在 ACCESS_LOST 之后必须
  //     重新 Init 才可能恢复（capture_dxgi.cpp 文件头），GDI 的 DIB 表面也只在 Init 里重建；
  //   * rebuild_encoder：销毁并按给定尺寸新建编码器。Encode/Configure 失败之后不重建就只能
  //     永远停在那儿。成功恢复后立刻要一个 IDR：对端解码器的参考帧已经断了。
  //
  // 两者都不改级别：回退到哪一级是启动期探测的结论，中途降级会让「看着还行」的画面质量
  // 悄悄掉一档，而用户没有任何线索。级别升级是另一件事（见报告里的遗留项）。
  const auto release_encoder = [&]() {
    if (video_encoder.encoder != nullptr) {
      video_encoder.encoder->Shutdown();
      delete video_encoder.encoder;
      video_encoder.encoder = nullptr;
    }
  };

  const auto rebuild_encoder = [&](std::uint32_t width, std::uint32_t height, const char* why,
                                   bool planned = false) {
    // 新编码器从 0 开始数：接着会话已经发出去的号往后排，别让对端把新流当成过期帧。
    frame_id_base = frame_id_high_water + 1;
    have_last_keyframe_id = false;  // 序号空间换了，GOP 间距不能拿旧值减
    release_encoder();
    media::EncoderConfig adjusted = encoder_config;
    adjusted.width = static_cast<std::uint16_t>(width);
    adjusted.height = static_cast<std::uint16_t>(height);
    media::VideoEncoder* raw = nullptr;
    const Status created = media::CreateVideoEncoder(adjusted, &raw);
    const char* line = planned ? "encoder_rebuild" : "encoder_recover";
    if (!IsOk(created) || raw == nullptr) {
      ++encoder_rebuild_failures;
      // retry_ms 是下一次尝试的等待窗口：没有它，运维看到的是一串「正在重建」而没有节拍。
      std::printf("%s why=%s size=%ux%u ok=0 reason=%s retry_ms=%u\n", line, why,
                  static_cast<unsigned>(width), static_cast<unsigned>(height),
                  StatusName(created), static_cast<unsigned>(encoder_backoff.retry_delay_ms()));
      std::fflush(stdout);
      return false;
    }
    video_encoder.encoder = raw;
    encoder_config = adjusted;
    encoder_width = width;
    encoder_height = height;
    encoder_streamed = false;
    if (!planned) {
      ++encoder_recoveries;
    }
    std::printf("%s why=%s size=%ux%u ok=1 attempt=%u\n", line, why,
                static_cast<unsigned>(width), static_cast<unsigned>(height),
                static_cast<unsigned>(encoder_backoff.attempts()));
    std::fflush(stdout);
    // 新编码器的第一个包必须是 IDR，否则对端从参考断裂处一路花屏到下一个 GOP。
    if (IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
    // 同上：清零交给第一次真正编码成功的那一帧，不在这里做。
    return true;
  };

  const auto reinit_capture = [&](const char* why) {
    if (capture == nullptr) {
      return false;
    }
    media::CaptureRequest request;
    request.display_id = capture_display_id;
    request.max_fps = config.video_fps;
    request.allow_cursor = !cursor_channel_active;
    request.preferred = capture->level();  // 不升不降：只重建同一级
    const Status status = capture->Init(request);
    if (!IsOk(status)) {
      std::printf("capture_recover why=%s level=%s ok=0 reason=%s retry_ms=%u\n", why,
                  CaptureLevelLabel(capture->level()), StatusName(status),
                  static_cast<unsigned>(capture_backoff.retry_delay_ms()));
      std::fflush(stdout);
      return false;
    }
    ++capture_recoveries;
    std::printf("capture_recover why=%s level=%s ok=1 attempt=%u\n", why,
                CaptureLevelLabel(capture->level()),
                static_cast<unsigned>(capture_backoff.attempts()));
    std::fflush(stdout);
    // 捕获重建期间丢掉的帧让对端的参考帧断了：必须补一个 IDR，否则画面要等下一个 GOP
    // 才回来（30fps × keyframe_interval 60 = 2s 的黑/花屏）。
    if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
    // 注意：这里**不**清零退避。Init 成功只说明「后端接受了重建」，不说明故障过去了 ——
    // 立刻清零会让「重建成功、下一帧又坏」的循环退化成每 2 帧一次 Initialize（30fps 下
    // 每秒 15 次），正是退避要防的那件事。清零交给第一帧真正取到/编码成功的地方。
    return true;
  };

  // 采集调用**超时**的处置（NYCD-134）：换下一档后端，而不是在同一级重试。
  //
  // 为什么不能像别的硬错误那样只 reinit 同一级：超时的阻塞点固定在那一级的调用实现里
  // （WGC 的帧池与 GPU 读回、GDI 的 BitBlt 都可能在驱动里无限等），同一级重建只会再撞一次，
  // 而每撞一次的代价是整个会话循环停住 —— 用户看到的就是「卡住几秒」。
  // 降一档的代价是画面质量/CPU（GDI 走 CPU 复制），换回来的是「不再整进程停顿」。
  const auto fallback_capture = [&](const char* reason) {
    if (capture == nullptr) {
      return false;
    }
    // 锁屏共享期间没有「下一档」：WGC/DXGI/GDI 在安全桌面上全都不成立，
    // 唯一正确的源是共享段。阶梯在这里必须停手，否则会把画面切到一条必然黑屏的后端。
    if (lock_capture_active) {
      return false;
    }
    const CaptureLevel from_level = capture->level();
    const char* from = CaptureLevelLabel(from_level);
    if (config.capture_forced || config.capture_ladder.empty()) {
      // `--capture X` 是用户的显式选择：**不许**偷偷换成别的后端（那会把「我要看 WGC 的
      // 问题」变成「看到的是 GDI」）。如实说没有下一档，交给同一级的退避重建。
      std::printf("capture_fallback from=%s reason=%s to=none forced=1\n", from, reason);
      std::fflush(stdout);
      return false;
    }
    const std::vector<CaptureLevel>& ladder = config.capture_ladder;
    std::size_t from_index = 0;
    bool found = false;
    for (std::size_t i = 0; i < ladder.size(); ++i) {
      if (ladder[i] == from_level) {
        from_index = i;
        found = true;
        break;
      }
    }
    const std::size_t first_candidate = found ? from_index + 1 : 0;
    if (first_candidate >= ladder.size()) {
      // 已经在阶梯的最后一档：没有下一档可降。这里**不打印** to=none —— 每拍都打一行
      // "没有下一档"会把日志灌满，而 `capture_fault ... level=<最后一档>` 已经把这件事说清楚了。
      return false;
    }
    media::CaptureRequest request;
    request.display_id = capture_display_id;
    request.max_fps = config.video_fps;
    request.allow_cursor = !cursor_channel_active;
    for (std::size_t i = first_candidate; i < ladder.size(); ++i) {
      request.preferred = ladder[i];
      if (!IsOk(capture->Init(request))) {
        continue;
      }
      ++capture_recoveries;
      capture_degraded = true;
      std::printf("capture_fallback from=%s reason=%s to=%s\n", from, reason,
                  CaptureLevelLabel(ladder[i]));
      std::fflush(stdout);
      // 换后端期间丢掉的帧让对端的参考帧断了：补一颗 IDR，否则画面要等下一个 GOP。
      if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
        forced_keyframe_pending = true;
      }
      return true;
    }
    std::printf("capture_fallback from=%s reason=%s to=none\n", from, reason);
    std::fflush(stdout);
    return false;
  };

  // 「同一级重建了 3 次还是没有画面」→ 按阶梯**从头再探**一次。
  //
  // 为什么不是继续重建、也不是只往下退一档：NYCD-322 实测锁屏→解锁后 DXGI 的复制会话每帧
  // ACCESS_LOST（0x887A0026），而同一级重建每一次都「成功」（DuplicateOutput 与 Init 都
  // 返回 Ok）——于是 160+ 次重建、12 分钟黑屏；阶梯顶端（WGC）此刻是好的，重启宿主换回
  // WGC 立刻出帧。所以动作是「按阶梯原顺序重探一遍」，跳过刚刚失败的那一级。
  // 阈值与顺序是纯函数（capture_reselect.hpp），预算（<2s）由用例钉着。
  const auto reselect_capture = [&](const char* reason) -> Status {
    if (capture == nullptr) {
      return Status::NotSupported;
    }
    // 锁屏共享期间没有「下一档」：WGC/DXGI/GDI 在安全桌面上全都不成立（同 fallback_capture）。
    if (lock_capture_active) {
      return Status::NotSupported;
    }
    const CaptureLevel from_level = capture->level();
    if (config.capture_forced || config.capture_ladder.empty()) {
      // `--capture X` 是用户的显式选择：**不许**偷偷换成别的后端。
      std::printf("capture_reselect reason=%s from=%s to=none forced=1\n", reason,
                  CaptureLevelLabel(from_level));
      std::fflush(stdout);
      return Status::NotSupported;
    }
    const std::vector<CaptureLevel> candidates =
        CaptureReselectOrder(config.capture_ladder, from_level);
    media::CaptureRequest request;
    request.display_id = capture_display_id;
    request.max_fps = config.video_fps;
    request.allow_cursor = !cursor_channel_active;
    for (const CaptureLevel level : candidates) {
      request.preferred = level;
      if (!IsOk(capture->Init(request))) {
        continue;
      }
      ++capture_recoveries;
      capture_degraded = level != config.capture_ladder.front();
      std::printf("capture_reselect reason=%s from=%s to=%s\n", reason,
                  CaptureLevelLabel(from_level), CaptureLevelLabel(level));
      std::fflush(stdout);
      // 换级期间丢掉的帧让对端的参考帧断了：补一颗 IDR，否则画面要等下一个 GOP 才回来。
      if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
        forced_keyframe_pending = true;
      }
      return Status::Ok;
    }
    std::printf("capture_reselect reason=%s from=%s to=none\n", reason,
                CaptureLevelLabel(from_level));
    std::fflush(stdout);
    return Status::NotSupported;
  };

  // 显示器几何变了没：每秒最多问一次 EnumerateDisplays，连续两次不符才算数。
  //
  // 为什么必须主动比对：分辨率/DPI 变了之后 GDI 的 DIB 表面不会自己重生，BitBlt 仍然
  // **成功**，只是往旧尺寸的表面上裁一块 —— 没有错误码、没有新尺寸，只有「画面定格在
  // 旧分辨率的一角」。这类故障在日志里完全静默，只能靠比对枚举到的几何与出帧尺寸。
  //
  // 只对「整块屏」的级别做这个比对：WgcWindow 抓的是某个窗口，尺寸天然不等于显示器尺寸，
  // 拿它比会每秒重建一次采集。
  const auto display_geometry_changed = [&](std::uint32_t frame_width, std::uint32_t frame_height) {
    if (capture == nullptr) {
      return false;
    }
    const CaptureLevel level = capture->level();
    if (level != CaptureLevel::GdiDesktop && level != CaptureLevel::DxgiDuplication &&
        level != CaptureLevel::WgcDisplay) {
      return false;
    }
    const std::uint64_t now_us = clock.NowUs();
    if (last_geometry_check_us != 0 && now_us - last_geometry_check_us < 1000000ull) {
      return false;
    }
    last_geometry_check_us = now_us;
    const std::vector<DisplayInfo> displays = capture->EnumerateDisplays();
    if (displays.empty()) {
      return false;   // 枚举不出屏表：无从比对，不做结论（也不要去重建一个不知几何的采集）
    }
    bool matched = false;
    for (const DisplayInfo& display : displays) {
      const bool target = capture_display_id == 0 ? display.primary : display.id == capture_display_id;
      if (!target) {
        continue;
      }
      matched = display.width == frame_width && display.height == frame_height;
      if (!matched) {
        std::printf("capture_geometry frame=%ux%u display=%ux%u display_id=%u streak=%u\n",
                    static_cast<unsigned>(frame_width), static_cast<unsigned>(frame_height),
                    static_cast<unsigned>(display.width), static_cast<unsigned>(display.height),
                    static_cast<unsigned>(capture_display_id),
                    static_cast<unsigned>(geometry_mismatch_streak + 1));
        std::fflush(stdout);
      }
      break;
    }
    // 找不到目标屏（枚举表里没有它，例如那块屏刚被拔掉）也按「不符」处理：
    // 继续拿旧表面出帧只会让用户看着一块已经不存在的屏。
    geometry_mismatch_streak = matched ? 0 : geometry_mismatch_streak + 1;
    return geometry_mismatch_streak >= 2;
  };

  // 取编码器已产出的包并发走。video_done 后仍继续 TakePacket：编码器内部有队列，
  // 不排空会让下一次 Encode 返回 Busy，看起来像链路问题。
  const auto drain_encoded = [&]() {
    if (video_encoder.encoder == nullptr) {
      return;
    }
    for (;;) {
      media::EncodedPacket packet{};
      const Status taken = video_encoder.encoder->TakePacket(&packet);
      if (taken == Status::NotFound) {
        break;
      }
      if (!IsOk(taken)) {
        // 取包失败 = 编码器这一路坏了，不是「这条会话不该再有画面」：交给重建逻辑，
        // 由 FaultBackoff 决定什么时候动手（与 Encode 失败同一条通道）。
        std::fprintf(stderr, "host: 取编码包失败（%s）\n", StatusName(taken));
        if (encoder_backoff.NoteFault()) {
          rebuild_encoder(encoder_width, encoder_height, "takepacket");
        }
        break;
      }
      ++video_packets_out;
      if (video_done) {
        continue;
      }
      packet.frame_id = frame_id_base + packet.frame_id;
      if (packet.frame_id > frame_id_high_water) {
        frame_id_high_water = packet.frame_id;
      }
      // 故障注入：模拟链路整帧丢失（诊断/自测专用，默认关闭）。
      // 为什么在上层丢而不是在 SendEncodedFrame 里丢：分片是线上事实，丢帧是会话策略，
      // 把注入点放在策略层才不会污染 wire 层。
      const bool dropped_by_range =
          config.drop_video_count > 0 && packet.frame_id >= config.drop_video_from &&
          packet.frame_id - config.drop_video_from < config.drop_video_count;
      const bool dropped_by_rate =
          config.drop_video_rate_percent > 0 &&
          DropByRate(packet.frame_id, config.drop_video_rate_seed, config.drop_video_rate_percent);
      const bool dropped_by_burst =
          config.drop_video_burst_period > 0 &&
          (packet.frame_id % config.drop_video_burst_period) < config.drop_video_burst_length;
      if (dropped_by_range || dropped_by_rate || dropped_by_burst) {
        std::printf("video_drop frame_id=%u reason=%s\n", packet.frame_id,
                    dropped_by_range ? "range" : (dropped_by_rate ? "rate" : "burst"));
        std::fflush(stdout);
        continue;
      }
      // 围住这一跳的墙钟差 = 本帧在链路上被阻塞的时长（真拥塞的唯一直接证据）。
      const std::uint64_t tx_before_us = clock.NowUs();
      const Status sent = media::SendEncodedFrame(
          send_queue, packet, packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
          static_cast<std::uint16_t>(capture_display_id), 0);
      tx_blocked_us += clock.NowUs() - tx_before_us;
      if (!IsOk(sent)) {
        // 半帧发出去了，对端要等组帧静默超时才会看出"这一帧没了"；面板上必须能数到这条。
        // 不并进 stats.dropped_frames：那一项只记"本端主动丢的最新帧"（五类分账是刻意的，
        // 见 DOC/plan/review-transport-session-security.md §8），链路把帧吃了是另一件事。
        ++video_send_failures;
        std::fprintf(stderr, "host: 视频发送失败（%s），丢弃 frame_id=%u\n", StatusName(sent),
                     packet.frame_id);
        continue;
      }
      if (gap_pending) {
        // 画面回来了：把这段静默的长度写下来 —— 用户报「画面丢了」时唯一能对上时间轴的东西。
        gap_pending = false;
        const std::uint64_t resumed_after_ms =
            last_tx_us == 0 ? 0 : (clock.NowUs() - last_tx_us) / 1000ull;
        std::printf("video_gap resumed_at_frame=%llu silent_ms=%llu\n",
                    static_cast<unsigned long long>(video_tx_frames),
                    static_cast<unsigned long long>(resumed_after_ms));
        std::fflush(stdout);
      }
      last_tx_us = clock.NowUs();
      // 光标打戳用**真的发出去过的那一帧**的 pts（不是最新采集的那一帧）。客户端按
      // `cursor.pts <= 已上屏帧的 pts` 决定画不画（§3.5 的时间对齐），而我们采集到的帧
      // 可能因为静态画面/限流根本没发出去：拿它的 pts 打戳，指针就会永远等在「那一帧」
      // 上，画面越静、指针越不动（2026-12-09 模拟机现场：cursor_rx 每秒 22 条、delta 有值，
      // 屏幕上的箭头却钉在第一次落地的位置上一动不动）。
      cursor_last_pts_us = packet.pts_us;
      ++video_tx_frames;
      video_tx_bytes += packet.size;
      frame_wire_bytes += packet.size;
      // 心跳：首帧建立基线，之后每满 1 秒打一行。数值是「这一秒内」的量，
      // 不是累计值——累计值的差分要 GUI 自己做，而 GUI 断线重连后就对不上了。
      const std::uint64_t live_now_us = last_tx_us;
      if (video_live_last_us == 0) {
        video_live_last_us = live_now_us;
        video_live_last_frames = video_tx_frames;
        video_live_last_bytes = video_tx_bytes;
      } else if (live_now_us - video_live_last_us >= 1000000ull) {
        const double window_s = static_cast<double>(live_now_us - video_live_last_us) / 1e6;
        const double fps = static_cast<double>(video_tx_frames - video_live_last_frames) / window_s;
        const double kbps = static_cast<double>(video_tx_bytes - video_live_last_bytes) * 8.0 /
                            (window_s * 1000.0);
        // 目标三个数是"系统在自动降"的唯一证据：画面变糊时，这一行要能回答降到了多少。
        std::printf(
            "video_live fps=%.1f kbps=%.1f target_kbps=%u fps_target=%u width_target=%u "
            "display_id=%u\n",
            fps, kbps, static_cast<unsigned>(adaptive.target().kbps),
            static_cast<unsigned>(adaptive.target().fps),
            static_cast<unsigned>(adaptive.target().width),
            static_cast<unsigned>(capture_display_id));
        std::fflush(stdout);
        video_live_last_us = live_now_us;
        video_live_last_frames = video_tx_frames;
        video_live_last_bytes = video_tx_bytes;
      }
      if (packet.keyframe) {
        ++video_tx_keyframes;
        last_idr_us = last_tx_us;
        // 关键帧字节数单独打一行：弱网下"关键帧多大"是判断这条链路能不能出画的第一手数字
        // （2026-11-30 的现场是 1080p/169 KB 对 24 KB/s 的链路）。GOP 60 帧，一行/2 秒，不吵。
        std::printf("video_keyframe frame_id=%u bytes=%u\n", packet.frame_id,
                    static_cast<unsigned>(packet.size));
        // GOP 实测（Captain 2026-12-01）：CodecAPI 的 SetValue + GetValue 都回成功**也不代表生效**
        // —— 实测三个档位都回"已验证"，而真正的间距是 30 帧。判据只能是实测间距，且要等
        // 三颗之后再判（前两颗是设置生效前的旧间距）。
        // 现场还发现一条机制：MF 把 GOP 解释成**整秒**（60 帧@30fps=2s 生效；40→1.33s 被抹成 1s；
        // 25→0.83s 也被抹成 1s），所以 "40/25 帧" 的档位在 30fps 下实际都是 30 帧。
        if (have_last_keyframe_id) {
          const std::uint32_t spacing = packet.frame_id - last_keyframe_id;
          ++keyframe_spacing_samples;
          if (keyframe_spacing_samples <= 3) {
            std::printf("keyframe_spacing measured=%u expected=%u samples=%u\n",
                        static_cast<unsigned>(spacing),
                        static_cast<unsigned>(encoder_config.keyframe_interval),
                        static_cast<unsigned>(keyframe_spacing_samples));
            std::fflush(stdout);
          }
          if (keyframe_spacing_samples == 3 && !gop_api_judged) {
            gop_api_judged = true;
            const std::uint32_t expected =
                static_cast<std::uint32_t>(encoder_config.keyframe_interval);
            const bool effective = spacing + 2u >= expected && spacing <= expected + 2u;
            std::printf("gop_api=%s expected=%u measured=%u granularity_note=whole_seconds\n",
                        effective ? "effective" : "ignored", static_cast<unsigned>(expected),
                        static_cast<unsigned>(spacing));
            std::fflush(stdout);
          }
        }
        last_keyframe_id = packet.frame_id;
        have_last_keyframe_id = true;
        std::fflush(stdout);

        // IDR 的账记在**这里**，不是记在"请求"处（2026-12-03，审查 6.3）：请求只是意图，
        // 而闸门的 backoff 判据问的是"距上一颗 IDR 过了多少帧"—— 那个数必须来自一颗真的
        // 发出去的 IDR。请求成功但这一帧被吞掉时，账上多一颗、画面上没有，下一次请求还会
        // 被压 30 帧，弱网下花屏时间被放大。周期性 GOP 出的 IDR 走同一条路。
        idr_tx_frame = video_tx_frames;
        // 自证：对端请求之后，编码器真的在**这一帧**给出了 IDR。
        // 只打印第一个，避免长稳日志被每 60 帧一次的常规 GOP 灌满。
        if (forced_keyframe_pending) {
          forced_keyframe_pending = false;
          std::printf("keyframe_idr frame_id=%u forced=1\n", packet.frame_id);
          std::fflush(stdout);
        }
      }
      if (config.video_frames > 0 && video_tx_frames >= config.video_frames) {
        video_done = true;
        print_video_stats();
      }
    }
  };


  std::uint64_t next_frame_us = clock.NowUs();


  // 缩放状态：缩放后的帧归平台后端所有（下一次 Scale 前有效），这里只是引用。
  media::FrameBuffer scaled_frame{};
  std::uint32_t scaled_src_width = 0;
  std::uint32_t scaled_src_height = 0;
  std::uint32_t scaled_dst_width = 0;
  std::uint32_t scaled_dst_height = 0;
  // 「没有后端」「后端失败」各自只报一次：弱网下每帧都会走到这里，逐帧打印会把
  // 30min 长稳的 stderr 灌满，也会把真正的首因埋掉。
  bool scale_unavailable_reported = false;
  bool scale_failed_reported = false;
  if (config.scale.requested()) {
    // 启动就说清「请求了缩放、本平台有没有」。运维读这一行就能判断：
    // 弱网还是不出画，到底是我们没缩，还是缩了也不够。
    std::printf("video_scale_request max_width=%u scale=%.2f backend=%d\n",
                static_cast<unsigned>(config.scale.max_width), config.scale.factor,
                config.frame_scaler != nullptr ? 1 : 0);
    std::fflush(stdout);
  }

  // 停滞观测：链路活着却一秒都没出帧，就是用户眼里的「画面定格」。留一行日志，
  // 事后才有东西可查（否则只有「画面没了」这句描述）。
  const auto note_stall = [&](std::uint64_t now_us) {
    // 静止跳帧是**产品行为**，不是停滞：链路好好的，只是画面真的没变。
    // 不排除掉它，用户开着一屏静止文档时日志会每 2 秒刷一条 video_stall，把真故障埋掉。
    // 连黑同理但不是同一个理由：它已经有自己那一行（capture_black skipped，每 5 秒一次，
    // 带连黑帧数与静默毫秒），再叠一条 video_stall 只是把同一件事说两遍；而锁屏/关显示器
    // 这种**合法**的黑会因此每 2 秒刷一条，反而埋掉真故障。
    if (!config.video || video_done || capture_idle || static_active || capture_black_active) {
      return;
    }
    const std::uint64_t reference = last_tx_us != 0 ? last_tx_us : next_frame_us;
    if (now_us <= reference || now_us - reference < 1000000ull) {
      return;
    }
    if (stall_reported_us != 0 && now_us - stall_reported_us < 2000000ull) {
      return;
    }
    stall_reported_us = now_us;
    gap_pending = true;
    std::printf(
        "video_stall silent_ms=%llu level=%s encoder=%s capture_faults=%u encoder_faults=%u\n",
        static_cast<unsigned long long>((now_us - reference) / 1000ull),
        capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
        video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                         : "none",
        static_cast<unsigned>(capture_backoff.faults()),
        static_cast<unsigned>(encoder_backoff.faults()));
    std::fflush(stdout);
  };

  // IDR 闸门（2026-12-01 定案 b）：周期 IDR 降到 30 秒保底，恢复靠请求；但"丢帧→请求 IDR→
  // IDR 大几十倍→更丢"是真实雪崩，所以请求侧必须有闸门：
  //   rate   —— 距上一颗按需 IDR 不足 500ms（一颗 IDR 的预算时间量级）时合并请求；
  //   backoff—— 上一颗 IDR 之后 30 帧内又丢包：继续发 IDR 只会更糟，交给 adaptive 降档。
  //
  // 为什么抽成 lambda 而不是留在 keyframe_request 的处理器里：可视区变化（schema_rev 22）
  // 也要请求 IDR，而"一次切换最多一颗"这个保证只能有一处实现 —— 两份实现必然漂移成
  // "缩放时两颗、丢包时一颗"。
  // 为什么 viewport 的输出尺寸变化可以 bypass 闸门：编码器刚被 Configure 成新尺寸，解码器的
  // 参考帧与新几何不匹配，这时压掉 IDR 换来的是长时间黑屏。而**裁剪窗口平移**（缩放倍数不变）
  // 不进这条路：编码器没重配，P 帧照常解，一颗 IDR 都不需要（见 PlanNeedsReconfigure）。
  // `peer_needs_reference`：这条请求来自对端自己说"我的解码器没有参考帧"（Recovery）。
  // 它不是"要不要再发一颗"的判断题，而是对端唯一那个能恢复的出口 —— 判据见 idr_gate.hpp。
  const auto request_idr_gated = [&](const std::string& reason, std::uint32_t frame_id,
                                     bool bypass_gate, bool peer_needs_reference = false) -> Status {
    if (video_encoder.encoder == nullptr) {
      return Status::NotSupported;
    }
    const std::uint64_t gate_now_us = clock.NowUs();
    const std::uint64_t frames_since_idr = video_tx_frames - idr_tx_frame;
    // 判据本身是纯函数（NYCD-150）：静止桌面上「30 帧内又出问题」恒成立，旧的内联版本
    // 因此把对端的恢复请求**永久**压掉。输入全部是本进程已有的事实，没有为它新造指标；
    // 为什么改成"以对端自报的进展为证据"、老客户端为什么不退避 —— 见 idr_gate.hpp 头注释。
    media::IdrRequestInput idr_in;
    idr_in.bypass_gate = bypass_gate;
    idr_in.now_us = gate_now_us;
    idr_in.last_on_demand_us = last_on_demand_idr_us;
    idr_in.frames_since_idr = frames_since_idr;
    idr_in.tx_frames = video_tx_frames;
    idr_in.peer_feedback_seen = feedback_samples_received > 0;
    idr_in.peer_recv_frames = peer_recv_frames_total;
    idr_in.peer_recv_at_last_idr = peer_recv_at_last_idr;
    idr_in.peer_needs_reference = peer_needs_reference;
    const media::IdrVerdict verdict = media::DecideIdrRequest(idr_in);
    if (verdict != media::IdrVerdict::Allow) {
      ++keyframe_suppressed;
      const char* why = (verdict == media::IdrVerdict::Merge) ? "rate" : "backoff";
      if (gate_now_us >= suppressed_report_us + 1000000ull) {
        suppressed_report_us = gate_now_us;
        std::printf("keyframe_suppressed reason=%s total=%llu frames_since_idr=%llu reason_str=%s\n",
                    why, static_cast<unsigned long long>(keyframe_suppressed),
                    static_cast<unsigned long long>(frames_since_idr), reason.c_str());
        std::fflush(stdout);
      }
      return Status::Busy;
    }
    // 只记"请求时刻"（闸门的 500ms 合并窗口用它），不记"出过 IDR 的帧号"——
    // 后者只属于 drain_encoded 里真正产出一颗 IDR 的那一处。
    last_on_demand_idr_us = gate_now_us;
    peer_recv_at_last_idr = peer_recv_frames_total;
    if (forced_keyframe_pending) {
      // 上一颗请求到现在还没兑现就又来了一个：那一颗是"请求了但没产出"，单独记账。
      ++idr_requests_unfulfilled;
    }
    const Status forced = video_encoder.encoder->RequestKeyframe();
    std::printf("keyframe_force reason=%s frame_id=%u encoder=%s\n", reason.c_str(), frame_id,
                IsOk(forced) ? "ok" : StatusName(forced));
    std::fflush(stdout);
    if (!IsOk(forced)) {
      return forced;
    }
    ++keyframe_forces;
    forced_keyframe_pending = true;
    return Status::Ok;
  };

  // ---- 锁屏画面共享（功能 2）----
  //
  // 锁定后：视频源换成 SYSTEM 助手从 Winlogon 安全桌面采来的共享段，输入路由到同一条
  // 共享段的输入环。解锁后换回原来的采集后端。两个指针必须一起切：只切视频 = 看得见
  // 登录框却打不进字；只切输入 = 黑屏盲打。
  //
  // 起共享的失败**必须回报主控端**（schema_rev 32 的 session.lock_share_state）。
  // 起/停两个 lambda 定义在会话对象之前（它们只管媒体与输入指针），所以回报经由这个
  // 空回调转发，会话建好之后才赋上真身。空 = 还没有会话，也就没有主控端可回报。
  std::function<void(protocol::LockSharePhase, protocol::LockShareReason, std::string)>
      publish_lock_share_state;

  const auto stop_lock_screen_share = [&](const char* why, bool unlocked) {
    if (!lock_capture_active) {
      // 共享没起来也要把路由解除/钉住：锁定态下起共享失败时，路由停在
      // (locked, nullptr)；解锁时必须清掉，否则解锁后仍然一个键都进不去。
      input_router.SetLocked(!unlocked, nullptr);
      return;
    }
    (void)pipeline.ReleaseAll(input::ReleaseReason::UserRequest);
    input_router.SetLocked(!unlocked, nullptr);
    if (active_lock_channel != nullptr) {
      active_lock_channel->Stop();
      active_lock_channel = nullptr;
    }
    capture = base_capture;
    lock_capture_active = false;
    geometry_supported = base_geometry_supported;
    capture_geometry_applied = media::FrameGeometry{};
    capture_source_width = 0;
    capture_source_height = 0;
    capture_black_streak = 0;
    capture_black_active = false;
    capture_idle = false;
    capture_failing = false;
    Status reinit = Status::Ok;
    if (capture != nullptr) {
      media::CaptureRequest request;
      request.display_id = capture_display_id;
      request.max_fps = config.video_fps;
      request.allow_cursor = !cursor_channel_active;
      // 锁屏→解锁是一次**桌面切换**：安全桌面期间 DXGI 的复制会话已经作废，而「同一级重建」
      // 在这台机器上会得到一个能 DuplicateOutput、却每帧 ACCESS_LOST 的会话（NYCD-322）。
      // 所以回普通采集时不假设原来那一级还成立，按阶梯从头再探一次（解锁路径 <2s 回画面）。
      if (unlocked && !config.capture_forced) {
        reinit = reselect_capture("desktop_switch");
      } else {
        request.preferred = capture->level();
        reinit = capture->Init(request);
      }
      if (IsOk(reinit) && video_encoder.encoder != nullptr &&
          IsOk(video_encoder.encoder->RequestKeyframe())) {
        forced_keyframe_pending = true;
      }
    }
    std::printf("lock_screen share=off why=%s capture_reinit=%s\n", why, StatusName(reinit));
    std::fflush(stdout);
    if (publish_lock_share_state) {
      // 只有「刚才真的在共享」这一支才推 Stopped：起共享失败时已经推过 Failed，
      // 在这里再推一条 Stopped 会把那条原因抹掉（主控端只剩「共享停了」，没有为什么）。
      publish_lock_share_state(protocol::LockSharePhase::Stopped, protocol::LockShareReason::Ok,
                               std::string());
    }
  };

  const auto start_lock_screen_share = [&]() {
    if (lock_capture_active || !config.video || capture == nullptr) {
      return;
    }
    // 失败回报的唯一出口：分类 + 一句人话一起推给主控端，控制台那一行保持既有格式
    // （运维脚本按 `lock_screen share=` 前缀 grep）。
    const auto report_unavailable = [&](session::LockShareFailure failure, std::string detail,
                                        protocol::LockShareReason wire_reason) {
      std::printf("lock_screen share=unavailable failure=%s detail=%s\n",
                  session::LockShareFailureName(failure),
                  detail.empty() ? "-" : detail.c_str());
      std::fflush(stdout);
      if (publish_lock_share_state) {
        publish_lock_share_state(protocol::LockSharePhase::Failed, wire_reason, std::move(detail));
      }
    };
    session::LockScreenChannel* channel =
        config.session_control != nullptr ? config.session_control->lock_screen() : nullptr;
    if (channel == nullptr) {
      report_unavailable(session::LockShareFailure::Local, "本端没有锁屏画面共享通道（平台不支持）",
                         protocol::LockShareReason::Local);
      return;
    }
    const std::vector<DisplayInfo> displays = capture->EnumerateDisplays();
    const DisplayInfo* chosen = nullptr;
    for (const DisplayInfo& display : displays) {
      if (capture_display_id == 0 ? display.primary : display.id == capture_display_id) {
        chosen = &display;
        break;
      }
    }
    if (chosen == nullptr && !displays.empty()) {
      chosen = &displays.front();
    }
    if (chosen == nullptr || chosen->width == 0 || chosen->height == 0) {
      report_unavailable(session::LockShareFailure::Local, "没有可共享的显示器（采集端没有报出任何屏幕）",
                         protocol::LockShareReason::Local);
      return;
    }
    session::LockScreenTarget target;
    target.x = chosen->x;
    target.y = chosen->y;
    target.width = chosen->width;
    target.height = chosen->height;
    session::LockShareStart start_result;
    const Status started = channel->Start(target, &start_result);
    if (!IsOk(started)) {
      report_unavailable(start_result.failure, start_result.detail,
                         session::LockShareReasonFor(start_result.failure));
      return;
    }
    media::CaptureRequest request;
    request.preferred = CaptureLevel::LockScreen;
    request.display_id = capture_display_id;
    request.max_fps = config.video_fps;
    request.allow_cursor = false;
    const Status inited = channel->capture() != nullptr ? channel->capture()->Init(request)
                                                        : Status::NotSupported;
    if (!IsOk(inited)) {
      channel->Stop();
      report_unavailable(session::LockShareFailure::Local,
                         std::string("共享段采集初始化失败（") + StatusName(inited) + "）",
                         protocol::LockShareReason::Local);
      return;
    }
    (void)pipeline.ReleaseAll(input::ReleaseReason::UserRequest);
    base_capture = capture;
    base_geometry_supported = geometry_supported;
    active_lock_channel = channel;
    capture = channel->capture();
    lock_capture_active = true;
    input_router.SetLocked(true, channel->input());
    geometry_supported = false;
    capture_geometry_applied = media::FrameGeometry{};
    capture_source_width = 0;
    capture_source_height = 0;
    capture_black_streak = 0;
    capture_black_active = false;
    capture_idle = false;
    capture_failing = false;
    if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
    std::printf("lock_screen share=on source=%ux%u at %d,%d display=%u\n",
                static_cast<unsigned>(target.width), static_cast<unsigned>(target.height),
                target.x, target.y, static_cast<unsigned>(capture_display_id));
    std::fflush(stdout);
    if (publish_lock_share_state) {
      publish_lock_share_state(protocol::LockSharePhase::Sharing, protocol::LockShareReason::Ok,
                               std::string());
    }
  };

  struct LockScreenStopGuard {
    session::LockScreenChannel*& channel;
    ~LockScreenStopGuard() {
      if (channel != nullptr) {
        channel->Stop();
        channel = nullptr;
      }
    }
  } lock_screen_stop_guard{active_lock_channel};

  // ---- 自动解锁（功能 2）----
  //
  // 用户口径（2026-12-19）：开关默认关；开启后要**先手动远程解锁成功一次**才学得会口令，
  // 设置页没有密码框。所以这里只做两件事：锁屏时按策略发起一次异步尝试；
  // 手动解锁成功那一刻（见 SetUnlockHandler）把这次的口令学下来。
  //
  // 为什么要异步：一次解锁要等服务起助手进程、逐字符输入、再等 WTS 报解锁（最坏 30s）。
  // 同步做会把会话循环卡住——视频、输入、心跳全部停，主控端看到的是「卡死」，而
  // 实际只是我们在等登录界面。
  // shared_ptr 而不是栈对象：手动解锁的 handler 现在跑在工作线程里（见 SetAsyncUnlockHandler），
  // 会话先结束时 worker 可能还在跑，栈对象会变成悬垂引用。
  auto auto_unlock_policy = std::make_shared<session::AutoUnlockPolicy>(
      session::AutoUnlockPolicy::kDefaultFailureLimit, &g_auto_unlock_failures);
  std::thread auto_unlock_worker;
  std::atomic<bool> auto_unlock_inflight{false};
  const auto auto_unlock_on_locked = [&](const char* trigger) {
    if (config.session_control == nullptr) {
      return;
    }
    if (auto_unlock_inflight.load()) {
      // 上一轮的解锁尝试还没收工（最坏 30s）。**不 join 后再起新的**：那会把会话循环
      // 卡在这里，视频与输入全部停摆。跳过这一轮，让策略在下一轮锁屏再判。
      std::printf("auto_unlock skip trigger=%s reason=busy\n", trigger);
      std::fflush(stdout);
      return;
    }
    const session::AutoUnlockState state = config.session_control->QueryAutoUnlock();
    const session::AutoUnlockDecision decision = auto_unlock_policy->OnLocked(state);
    if (!decision.attempt) {
      std::printf("auto_unlock skip trigger=%s reason=%s enabled=%d learned=%d available=%d\n", trigger,
          decision.reason, state.enabled ? 1 : 0, state.learned ? 1 : 0,
          state.available ? 1 : 0);
      std::fflush(stdout);
      return;
    }
    if (auto_unlock_worker.joinable()) {
      // 上一轮的线程已经结束（inflight 为 false 才会走到这里），join 只是回收句柄。
      auto_unlock_worker.join();
    }
    auto_unlock_inflight.store(true);
    session::SessionControlBackend* backend = config.session_control;
    auto_unlock_worker = std::thread([backend, &auto_unlock_inflight, auto_unlock_policy]() {
      std::string detail;
      session::UnlockResult result = session::UnlockResult::Failed;
      for (int attempt = 1; attempt <= session::kAutoUnlockMaxAttempts; ++attempt) {
        detail.clear();
        result = backend->AutoUnlockSession(&detail);
        // 口令绝不在这里出现：AutoUnlockSession 的 detail 只写结论与原因。
        std::printf("auto_unlock attempt=%d result=%s detail=%s failures=%d\n", attempt,
                    session::UnlockResultName(result), detail.empty() ? "-" : detail.c_str(),
                    auto_unlock_policy->consecutive_failures());
        std::fflush(stdout);
        if (!session::ShouldRetryAutoUnlock(result, attempt)) {
          break;
        }
        // 锁屏瞬间的 Unavailable 多半是助手撞上安全桌面切换（win32=5 → 退出码 4）：
        // 等几百毫秒让系统把输入桌面切回 Winlogon 再试，次数有界（见 ShouldRetryAutoUnlock）。
        std::this_thread::sleep_for(std::chrono::milliseconds(session::kAutoUnlockRetryDelayMs));
      }
      // 预算只在**真的试过**之后才动：口径收在 AutoUnlockAttemptFor 里（Busy/NotLocked
      // → Skipped），宿主不再自己判一遍 —— 同一套判断写在两处，迟早只改一处。
      const session::AutoUnlockAttemptResult attempt = session::AutoUnlockAttemptFor(result);
      auto_unlock_policy->OnAttemptResult(attempt);
      // 用满预算 = 存下来的口令已经被连续否决：在凭据旁留一个只给设置页读的标记，
      // 状态行才能说「口令可能已过期，请重学」。成功一次就撤掉（同一事实的另一半）。
      if (attempt == session::AutoUnlockAttemptResult::Unlocked) {
        backend->SetAutoUnlockCredentialStale(false);
      } else if (auto_unlock_policy->consecutive_failures() >=
                 auto_unlock_policy->failure_limit()) {
        backend->SetAutoUnlockCredentialStale(true);
      }
      auto_unlock_inflight.store(false);
    });
  };
  struct AutoUnlockJoinGuard {
    std::thread& worker;
    ~AutoUnlockJoinGuard() {
      if (worker.joinable()) {
        worker.join();
      }
    }
  } auto_unlock_join_guard{auto_unlock_worker};

  const auto pump_video = [&]() {
    ++pump_video_calls;
    if (video_done) {
      return;
    }
    const std::uint64_t now_us = clock.NowUs();
    if (video_started_us == 0) {
      video_started_us = now_us;
    }
    // --duration-ms：按**时长**收工。帧数（--frames）在静止跳帧生效之后由内容决定，
    // 想量一段固定窗口（例如「静止 60 秒发多少字节」）只能用时长卡。
    if (config.video_duration_ms > 0 &&
        now_us - video_started_us >= static_cast<std::uint64_t>(config.video_duration_ms) * 1000ull) {
      video_done = true;
      print_video_stats();
      return;
    }
    if (now_us < next_frame_us) {
      note_stall(now_us);
      return;
    }
    next_frame_us += frame_interval_us;
    if (next_frame_us <= now_us) {
      next_frame_us = now_us + frame_interval_us;  // 不追帧：慢下来就按当前时刻重新起算
    }

    // 会话开头的第一拍：无条件要一颗 IDR（NYCD-152）。
    //
    // 为什么在这里而不是等对端来要：对端这时还不知道自己缺 IDR（它连解码器都刚起来，
    // 帧还没到过），而等它丢掉几帧再要就是几百毫秒到几秒的黑屏。为什么 bypass 闸门：
    // 这时 `last_on_demand_us` 还是 0，闸门本来就会放行；写成 bypass 是为了让"这一颗是
    // 会话契约的一部分"在代码里说清楚 —— 它不该被将来任何闸门判据压掉。
    if (!session_start_idr_done) {
      session_start_idr_done = true;
      if (video_encoder.encoder != nullptr) {
        (void)request_idr_gated("first_frame_session_start", 0, /*bypass_gate=*/true);
      }
    }

    // ---- 这一拍想要什么几何：必须在 Acquire **之前**定下来（NYCD-114）----
    //
    // 为什么顺序反过来了：WGC 的帧本来就在 D3D11 表面上，只有在我们先说要什么几何时，
    // 它才能在 GPU 上裁好缩好再读回（读回 2.6MB 而不是 8.3MB，省掉 15–19ms 的 CPU
    // HALFTONE —— NYCD-113 的四段测量）。改前「取整帧 → 再拿 CPU 缩」意味着缩放这一跳
    // 永远发生在读回之后，GPU 快路没有入口。
    //
    // 输入（可视区、带宽上限）都是事件处理器写的，与这一帧的内容无关；只有「源多大」
    // 依赖帧本身，所以用上一帧的实测值（capture_source_width/height）。计划仍是**同一个
    // 纯函数**（ComputeViewportCrop / ComputeScaledSize），这里只是把调用点提前，
    // 不是另写一份决策。
    media::CropPlan plan{};
    protocol::ViewportReason plan_reason = protocol::ViewportReason::Normal;
    bool have_plan = false;
    // 目标几何（region + 输出尺寸）。want_resample=false = 整帧原尺寸，不需要任何重采样。
    media::FrameGeometry wanted{};
    bool want_resample = false;
    const auto plan_for = [&](std::uint32_t src_width, std::uint32_t src_height) {
      have_plan = false;
      want_resample = false;
      wanted = media::FrameGeometry{};
      plan = media::CropPlan{};
      plan_reason = protocol::ViewportReason::Normal;
      if (src_width == 0 || src_height == 0) {
        return;
      }
      if (viewport_received) {
        const media::CropRequest request{src_width,
                                         src_height,
                                         viewport_rect,
                                         viewport_device_width,
                                         viewport_device_height,
                                         viewport_client_scale,
                                         active_scale.max_width};
        have_plan = media::ComputeViewportCrop(request, &plan, &plan_reason);
      }
      if (have_plan) {
        wanted.region = media::SourceRegion{plan.source_x, plan.source_y, plan.source_width,
                                            plan.source_height};
        wanted.out_width = plan.out_width;
        wanted.out_height = plan.out_height;
      } else if (active_scale.requested()) {
        std::uint32_t target_width = 0;
        std::uint32_t target_height = 0;
        if (media::ComputeScaledSize(src_width, src_height, active_scale, &target_width, &target_height)) {
          wanted.region = media::SourceRegion::Full(src_width, src_height);
          wanted.out_width = target_width;
          wanted.out_height = target_height;
        }
      }
      // 与改前的 needs_resample 同一判据：整帧 + 输出等于源尺寸 = 这一跳可以整段跳过。
      want_resample = !scale_disabled && wanted.region.width != 0 &&
                      (!wanted.region.IsFull(src_width, src_height) ||
                       wanted.out_width != wanted.region.width || wanted.out_height != wanted.region.height);
    };
    plan_for(capture_source_width, capture_source_height);

    const std::uint8_t* pixels = nullptr;
    std::uint32_t stride = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool from_capture = false;
    bool from_stimulus = false;
    bool capture_delivered = false;  // 这一帧就是目标几何（捕获后端在 GPU 上做完的）
    media::FrameBuffer frame{};
    if (capture != nullptr && config.stimulus_frames.empty() && stimulus.empty() && geometry_supported) {
      // 只在**想要的东西变了**时发请求：既有裁剪又缩放的稳态（30fps）不该每帧问一次。
      const bool identity_now = !want_resample;
      const bool same_as_applied =
          capture_geometry_applied.region.x == wanted.region.x &&
          capture_geometry_applied.region.y == wanted.region.y &&
          capture_geometry_applied.region.width == wanted.region.width &&
          capture_geometry_applied.region.height == wanted.region.height &&
          capture_geometry_applied.out_width == wanted.out_width &&
          capture_geometry_applied.out_height == wanted.out_height;
      if (!same_as_applied) {
        const Status requested = capture->SetFrameGeometry(wanted);
        if (IsOk(requested)) {
          capture_geometry_applied = wanted;
          if (!identity_now) {
            std::printf("capture_geometry_request region=%ux%u+%u+%u dst=%ux%u\n",
                        static_cast<unsigned>(wanted.region.width),
                        static_cast<unsigned>(wanted.region.height),
                        static_cast<unsigned>(wanted.region.x),
                        static_cast<unsigned>(wanted.region.y),
                        static_cast<unsigned>(wanted.out_width),
                        static_cast<unsigned>(wanted.out_height));
            std::fflush(stdout);
          }
        } else if (requested == Status::NotSupported) {
          // 后端明确说做不到：之后不再问，回到「整帧读回 + CPU 缩放」的老路径。
          geometry_supported = false;
          std::printf("capture_geometry_request available=0 level=%s\n",
                      capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
          std::fflush(stdout);
        }
      }
    }
    if (!config.stimulus_frames.empty()) {
      // 序列激励：按会话时间取帧，循环播放。索引由时间决定，跳帧策略不会改变内容进度。
      const std::uint64_t interval_ms =
          config.stimulus_frame_interval_ms == 0 ? 33u : config.stimulus_frame_interval_ms;
      const std::size_t index = static_cast<std::size_t>((now_us / 1000ull) / interval_ms) %
                                config.stimulus_frames.size();
      from_stimulus = true;
      pixels = config.stimulus_frames[index].data();
      width = static_cast<std::uint32_t>(config.stimulus_frame_width);
      height = static_cast<std::uint32_t>(config.stimulus_frame_height);
      stride = width * 4u;
    } else if (!stimulus.empty()) {
      from_stimulus = true;
      pixels = stimulus.data();
      width = static_cast<std::uint32_t>(source_width);
      height = static_cast<std::uint32_t>(source_height);
      stride = width * 4u;
    } else if (capture != nullptr) {
      const Status acquired = capture->Acquire(&frame);
      if (IsOk(acquired) && frame.data != nullptr && frame.width > 0 && frame.height > 0) {
        if (capture_failing) {
          capture_failing = false;
          std::fprintf(stderr, "host: 捕获已恢复\n");
        }
        // 取到帧本身就是「捕获通道健康」的证据：退避清零，下次故障重新从最短窗口起。
        capture_backoff.NoteHealthy();
        capture_idle = false;
        pixels = frame.data;
        stride = frame.stride;
        width = frame.width;
        height = frame.height;
        from_capture = true;
      } else if (acquired == Status::Timeout) {
        // 桌面静止：这一拍没有新帧，不是故障（DXGI/WGC 的 NoFrame 语义），也不算 stall。
        capture_idle = true;
        // 但**静止不等于不用发**：主控端要一颗 IDR 才能起画面，而关键帧只能挂在帧上。
        // 静止超过 2 秒就把最后一帧重新提交一次（同一张图，编码器出的是极小的 P 帧），
        // 并强制要一颗 IDR —— 新连上的 peer 靠它出画面。
        const std::uint64_t idle_now_us = clock.NowUs();
        const std::uint64_t since_tx_us = last_tx_us == 0 ? idle_now_us : idle_now_us - last_tx_us;
        if (!last_frame_copy.empty() && since_tx_us >= 2000000ull) {
          pixels = last_frame_copy.data();
          width = last_frame_width;
          height = last_frame_height;
          stride = last_frame_stride;
          from_capture = false;
          capture_idle = false;
          forced_keyframe_pending = true;
        }
      } else {
        if (lock_capture_active) {
          // 助手退出/共享段失效：这条源没有「重连同一条」的语义（它绑着一次 SYSTEM 投放），
          // 收掉共享、换回普通采集。锁屏仍在时普通采集是黑的，但下一个锁状态拍会重新起。
          // 这一条只补取证，不改判据：`helper_gone`（助手已退出）与其它硬错误在这里
          // 走同一条出口，而 2026-12-21 两轮现场都卡在「宿主 share=lost ↔ 助手宿主要求
          // 停止」谁先谁后上 —— 那一层由 `stop_requested` 那一行 + 助手日志的毫秒
          // 时间戳来定，不靠猜。
          std::printf("lock_screen share=lost reason=%s\n", StatusName(acquired));
          std::fflush(stdout);
          stop_lock_screen_share("capture_fault", false);
          return;
        }
        // 硬错误（IoError/Internal/NotFound）：后端的接口契约是「必须重新 Init」。
        // 只在进入故障时打一行：锁屏/UAC 安全桌面会让 GDI 连续失败几十次，
        // 逐帧打印会灌满 30min 长稳的 stderr，也会掩盖真正的首因。
        if (!capture_failing) {
          capture_failing = true;
          std::fprintf(stderr, "host: 捕获失败（%s），视频降级\n", StatusName(acquired));
          capture_degraded = true;
          std::printf("capture_fault reason=%s level=%s\n", StatusName(acquired),
                      capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
          std::fflush(stdout);
          if (acquired == Status::Busy) {
            // 采集调用**超时**（后端把无限等待改成了有界等待，见 StagingReader::CopyOut）：
            // 这不是"这一拍没帧"，是那一级后端卡住了。降档，不在同一级重试 —— 理由见
            // fallback_capture 的注释。只在**进入**故障的这一拍降一次：每帧都试一遍只会
            // 把日志灌满，而"已经降到最后一档还卡"这件事由上面的 capture_fault 说清楚了。
            (void)fallback_capture("acquire_timeout");
          }
        }
        if (capture_backoff.NoteFault()) {
          // 同一级重建了几次还是没有画面：这一级在**这一次桌面切换之后**已经不成立了
          // （NYCD-322 的 DXGI ACCESS_LOST）。按阶梯从头再探；重探也起不来才回到同级重建。
          if (CaptureReselectDue(CaptureReselectPolicy{}, capture_backoff.attempts()) &&
              IsOk(reselect_capture(StatusName(acquired)))) {
            // 重探自己打 capture_reselect，这里不再补一行。
          } else {
            reinit_capture(StatusName(acquired));
          }
        }
      }
    }
    if (pixels == nullptr || width == 0 || height == 0) {
      note_stall(clock.NowUs());
      return;
    }
    // ---- 判黑：这一帧到底有没有内容（NYCD-133）----
    //
    // 必须在**静止判定之前**判，理由见上面那组变量的注释。为什么放在会话层而不是只在引擎里：
    // 产品的视频路是 `capture->Acquire` 直接取帧（引擎只贡献 capture 后端），所以
    // LinuxMediaEngine::PumpFrame 里那份判黑在产品里一次都没被调用过；而这里拿到的是
    // 采集/激励给出的**源帧**，两个平台、两种来源走的是同一条路。
    // 判源帧而不是缩放过的那张：缩放（含裁剪）不会凭空造出内容，空的缩完还是空的；
    // 而静止判据必须看真正要发出去的那张图，两者的取材点不同是刻意的。
    //
    // 宽高超过 65535 的帧跳过判定（判据接口是 uint16，截断会把一张大图判成"上半截不黑"）：
    // 那种几何本来就过不了编码器。
    FrameVerdict frame_verdict = FrameVerdict::Content;
    if (width <= 65535u && height <= 65535u) {
      const std::size_t pixel_bytes =
          from_capture ? frame.size : static_cast<std::size_t>(stride) * height;
      frame_verdict = black_detector.Inspect(ByteSpan{pixels, pixel_bytes},
                                             static_cast<std::uint16_t>(width),
                                             static_cast<std::uint16_t>(height), stride,
                                             from_capture ? frame.format : PixelFmt::BGRA8);
    }
    // ---- 「对端没有画面」的三档，共用一本账（NYCD-148）----
    //
    // 改前只有 UniformBlack 一档进账，于是另外两种「远端看到的是一片黑」在日志里根本不存在：
    //   * NoData / BlankSurface —— 这块缓冲不合法（短缓冲、宽高为零），比全黑更严重；
    //   * 平均 luma 低于 kUnreadableLumaMean —— 非黑占比被一条亮带/一个烘焙光标顶过 2% 判据，
    //     UniformBlack 判不出来，可远端看到的就是黑屏（现场 `capture_black frames=0` 与
    //     `video_static skipped=1368` 并存的成因之一）。
    //
    // 为什么三档共用同一个连黑计数与阈值：在对端看来它们是同一件事（没有画面），带宽处置也
    // 相同（都不值得重复编码同一张图）；分开计数只会让每档各自再发明一遍阈值。
    const bool black_frame = frame_verdict == FrameVerdict::UniformBlack;
    const bool unusable_frame = frame_verdict == FrameVerdict::NoData ||
                                frame_verdict == FrameVerdict::BlankSurface;
    const float frame_luma_mean = black_detector.stats().last_luma_mean;
    const float frame_non_black = black_detector.stats().last_non_black_ratio;
    const bool dark_frame = !black_frame && !unusable_frame && frame_luma_mean <= kUnreadableLumaMean;
    const bool unreadable_frame = black_frame || unusable_frame || dark_frame;
    if (unusable_frame) {
      ++capture_unusable_frames;
    }
    if (unreadable_frame) {
      ++capture_black_frames;
      if (capture_black_streak != 0xFFFFFFFFu) {
        ++capture_black_streak;
      }
      const std::uint64_t black_now_us = clock.NowUs();
      if (!capture_black_active) {
        // 进黑是**事件**（与 video_static enter 同一理由）：事后要能回答「这几秒宿主在发什么」。
        // verdict / luma_mean / non_black 必须同现：只说「黑」的日志分不出「真全黑」与
        // 「暗到看不清」，而两者的下一步处置（等锁屏解开 vs 换捕获后端）正好相反。
        capture_black_active = true;
        capture_black_since_us = black_now_us;
        capture_black_report_us = black_now_us;
        std::printf(
            "capture_black enter streak=1 frames=%llu level=%s verdict=%s luma_mean=%.1f "
            "non_black=%.4f\n",
            static_cast<unsigned long long>(capture_black_frames),
            capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
            FrameVerdictName(frame_verdict), static_cast<double>(frame_luma_mean),
            static_cast<double>(frame_non_black));
        std::fflush(stdout);
      }
      if (capture_black_streak == black_frames_to_degrade) {
        // 恰好跨过阈值：只报一次。这里改的是**健康指标本身** —— 改前那一栏从不改变，
        // 于是「黑了却报健康」根本无从观察。
        ++capture_black_degradations;
        capture_degraded = true;
        std::printf(
            "capture_black degraded=1 black_frames=%llu streak=%u threshold=%u level=%s verdict=%s "
            "luma_mean=%.1f non_black=%.4f\n",
            static_cast<unsigned long long>(capture_black_frames),
            static_cast<unsigned>(capture_black_streak),
            static_cast<unsigned>(black_frames_to_degrade),
            capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
            FrameVerdictName(frame_verdict), static_cast<double>(frame_luma_mean),
            static_cast<double>(frame_non_black));
        // host_state 是脚本读 capture_degraded 的唯一出口，而它只在启动时打过一次 ——
        // 那一刻还没有任何帧。所以降级必须在这里补一行（同一格式；「取最后一行」才是对的读法，
        // 「取第一行」正是改前假健康的读法）。
        std::printf(
            "host_state capture_level=%s capture_degraded=1 encoder=%s reason=black_frames\n",
            capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
            video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                             : "none");
        std::fflush(stdout);
        // **阶梯往下走**（NYCD-148）。改前这里只「报」不「切」：连黑到阈值只把
        // capture_degraded 置 1，捕获后端一动不动 —— 「这一级交出来的画面不可用」在日志里
        // 喊了，产品却继续用同一级失败。现场 GDI 能出画面（capture_level=gdi 供货正常），
        // 所以降一档是**当场就能恢复**的那条路；不降就只能等下一次会话。
        //
        // 换级会重建后端（buffer 会被 Shutdown 释放），所以这一帧立刻作废、直接返回：
        // 继续用 pixels 是悬垂指针。`--capture X` 显式指定时不换级（用户要看的就是这一级），
        // 那一侧由 fallback_capture 自己如实打 to=none forced=1。
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        const bool switched = fallback_capture("black_frames");
        if (switched) {
          capture_black_streak = 0;  // 换了一级就重新计数：新一级还黑才继续往下走
        }
        return;
      }
      if (unusable_frame) {
        // 缓冲不合法：绝不送进编码器（它会按 stride×height 读一整帧，短缓冲那一下是越界读），
        // 记账后跳过这一拍。
        std::printf("capture_unusable frames=%llu verdict=%s size=%llu stride=%u\n",
                    static_cast<unsigned long long>(capture_unusable_frames),
                    FrameVerdictName(frame_verdict),
                    static_cast<unsigned long long>(from_capture ? frame.size : 0ull),
                    static_cast<unsigned>(stride));
        std::fflush(stdout);
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        note_stall(clock.NowUs());
        return;
      }
    } else if (frame_verdict == FrameVerdict::Content && capture_black_streak != 0) {
      // 画面回来了：清连黑计数、解除「正在黑」标记（恢复路径必须能自愈）。
      // capture_degraded 是**本会话出现过降级**的口径（与捕获级别降级同一个语义），不回落；
      // 瞬时状态由这一行说清。
      std::printf("capture_black leave black_frames=%llu streak=%u after_ms=%llu\n",
                  static_cast<unsigned long long>(capture_black_frames),
                  static_cast<unsigned>(capture_black_streak),
                  static_cast<unsigned long long>((clock.NowUs() - capture_black_since_us) / 1000ull));
      std::fflush(stdout);
      capture_black_streak = 0;
      capture_black_active = false;
    }
    // 捕获后端交出来的就是目标几何：裁剪与缩放都发生在 GPU 上，这一拍没有 CPU 缩放。
    // 判据只看帧自己的宽高 —— 后端逐帧失败时会退回整帧，那时这里自然为 false。
    capture_delivered = !from_stimulus && want_resample && wanted.out_width != 0 &&
                        width == wanted.out_width && height == wanted.out_height;
    if (!capture_delivered && (from_capture || from_stimulus) &&
        (width != capture_source_width || height != capture_source_height)) {
      // 源的几何变了（换分辨率 / 换屏 / 第一次拿到帧 / 激励图首次上屏）：上一份请求按旧源尺寸
      // 算的，作废；用这一帧的实测尺寸重算这一拍的计划（这一帧是整帧，所以照常走 CPU 缩放）。
      // 激励路径（--stimulus-bmp，不建 MediaEngine）也走这里：它的「源」就是那张图。
      capture_source_width = width;
      capture_source_height = height;
      capture_geometry_applied = media::FrameGeometry{};
      plan_for(capture_source_width, capture_source_height);
    }
    // 采集侧计数放在静止判定**之前**：用户问的"为什么只有 4.3fps"要能区分是采集本来就慢，
    // 还是采集很勤但我们主动少发（content_skip）。
    ++capture_frames;
    // 建控制器时几何还没取到（source_width 恒 0），档位表与地板档位都是空的。第一帧到手
    // 就补上，否则"降分辨率"这一步永远不生效，而地板会按"未知宽度"算。
    if (!adaptive_width_known) {
      adaptive_width_known = true;
      adaptive.SetSourceWidth(width);
    }

    // 几何变了就得重建采集：出帧尺寸与枚举到的显示器尺寸对不上时，画面要么被裁在旧尺寸
    // 里，要么整块屏的比例都不一样了。重建后这一帧作废（它还是旧几何的内容）。
    // 几何请求生效时帧尺寸**故意**不等于显示器尺寸，拿它去比会每 5s 重建一次采集。
    // 分辨率变化不会因此漏掉：WGC 重建帧池后 region 越界会被捕获层拒绝并退回整帧，
    // 上面 `width != capture_source_width` 那一段就会重新量源几何。
    if (from_capture && !capture_delivered && !want_resample && display_geometry_changed(width, height)) {
      // 几何不符是**确定事实**，不是抖动，所以不走「连续故障」阈值；但也不能每帧重建：
      // 5s 一次的节拍足够跟上换分辨率，又不会在枚举结果长期对不上时把采集拖进重建风暴。
      constexpr std::uint64_t kGeometryReinitIntervalUs = 5000000ull;
      const std::uint64_t now_geometry_us = clock.NowUs();
      (void)capture->Release(&frame);
      if (last_geometry_reinit_us == 0 ||
          now_geometry_us - last_geometry_reinit_us >= kGeometryReinitIntervalUs) {
        last_geometry_reinit_us = now_geometry_us;
        reinit_capture("geometry");
      }
      note_stall(now_geometry_us);
      return;
    }

    // ---- 可视区裁剪（schema_rev 22）----
    //
    // 每帧都重算计划：它是纯函数，而输入（可视区、带宽上限）两样都可能在这一拍变了。
    // 计划变化分三种，处置完全不同，所以理由要写进 ack（主控端据此决定"等带宽"还是"换手势"）：
    //   * 裁剪窗口变了（用户换了手势/换了缩放）→ 重配编码器 + **无条件**一颗 IDR；
    //   * 只有输出尺寸变了（带宽降档）→ 重配编码器，IDR 走闸门合并（adaptive 本来就要一颗）；
    //   * 与上一份逐字段相同 → 什么都不做，ack 报 Static（拖动抖动都会被合并在这里）。
    //
    // 计划只是**想发什么**（上面已经按这一拍的源几何算好）。真正发出去的是下面 crop/scale
    // 之后的那一帧，日志与 ack 只认它：没有缩放后端、或捕获后端拒绝了几何请求时，计划落不了地，
    // 此时如实说"整帧、原尺寸"。改前这里直接抄 plan，于是 --stimulus-bmp 档（不建
    // MediaEngine）与"平台没有缩放后端"两种情况双双谎报裁剪 —— 主控端按假 out_* 算宽高比，
    // 把 1920 宽的整帧塞进 2x 的可视区框里（2026-12-02，NYCD-105：真机上桌面 100px 方块
    // 变成 63 宽 × 128 高，非等比正是"整帧被拉进框"的形状）。
    const std::uint32_t frame_width = width;
    const std::uint32_t frame_height = height;
    // 「这一帧实际送进编码器的几何」：默认整帧原尺寸，就是上面那两个数原样不动。
    media::CropPlan sent{};
    sent.source_width = frame_width;
    sent.source_height = frame_height;
    sent.out_width = width;
    sent.out_height = height;
    protocol::ViewportReason sent_reason =
        have_plan ? plan_reason : protocol::ViewportReason::Geometry;
    // 计划里的裁剪/缩放是否**真的**作用在这一帧上：false 时 sent 保持整帧，ack 如实回。
    bool plan_landed = false;
    // 这一帧的 pixels 是否被缩放器换成了**另一块内存**（NYCD-150）：换了就必须在送编码器
    // 之前重新判一次黑，否则判的是源帧、发的是另一块，两者可以一黑一亮。
    bool pixels_scaled = false;

    // 降规格：放在几何校验**之后**——那一步比对的是采集源尺寸与显示器尺寸，
    // 拿缩放后的尺寸去比会永远不符，于是每秒重建一次采集。
    //
    // 有可视区计划时走**先 crop 后 scale**：只把可视区那一块重采样到原生像素，
    // 而不是"整帧缩到可视区大小再放大回去"（后者在第一次降采样时就把信息丢了，
    // 这正是改前"放大必糊"的成因）。计划是整帧且输出等于源尺寸时跳过这一跳。
    if (capture_delivered) {
      // 捕获后端已经把裁剪+缩放做完了（GPU）：这一拍没有 CPU 缩放，几何按计划如实上报。
      // 打一行只在尺寸变化时出现的日志 —— 它是「产品里走的是哪条路」的唯一证据。
      if (have_plan) {
        const media::SourceRegion region = wanted.region;
        plan_landed = true;
        sent.source_x = region.x;
        sent.source_y = region.y;
        sent.source_width = region.width;
        sent.source_height = region.height;
        // 「裁了没有」按**源**尺寸判：这里的 frame_width/height 已经是输出尺寸了。
        sent.cropped = !region.IsFull(capture_source_width, capture_source_height);
      }
      if (width != scaled_dst_width || height != scaled_dst_height ||
          capture_source_width != scaled_src_width || capture_source_height != scaled_src_height) {
        scaled_src_width = capture_source_width;
        scaled_src_height = capture_source_height;
        scaled_dst_width = width;
        scaled_dst_height = height;
        std::printf("video_scale src=%ux%u crop=%ux%u dst=%ux%u max_width=%u gpu=1 capture=%s\n",
                    static_cast<unsigned>(capture_source_width),
                    static_cast<unsigned>(capture_source_height),
                    static_cast<unsigned>(wanted.region.width),
                    static_cast<unsigned>(wanted.region.height), static_cast<unsigned>(width),
                    static_cast<unsigned>(height), static_cast<unsigned>(active_scale.max_width),
                    capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
        std::fflush(stdout);
      }
    } else if (have_plan && config.frame_scaler != nullptr) {
      const media::SourceRegion region = wanted.region;
      const bool region_is_full = region.IsFull(frame_width, frame_height);
      if (want_resample) {
        const std::uint32_t scaled_from_width = width;
        const std::uint32_t scaled_from_height = height;
        const Status scaled = config.frame_scaler->Scale(pixels, width, height, stride, region,
                                                         wanted.out_width, wanted.out_height,
                                                         &scaled_frame);
        if (IsOk(scaled) && scaled_frame.data != nullptr) {
          pixels = scaled_frame.data;
          pixels_scaled = true;
          stride = scaled_frame.stride;
          width = scaled_frame.width;
          height = scaled_frame.height;
          plan_landed = true;
          sent.source_x = region.x;
          sent.source_y = region.y;
          sent.source_width = region.width;
          sent.source_height = region.height;
          sent.cropped = !region_is_full;
          if (scaled_from_width != scaled_src_width || scaled_from_height != scaled_src_height ||
              width != scaled_dst_width || height != scaled_dst_height) {
            scaled_src_width = scaled_from_width;
            scaled_src_height = scaled_from_height;
            scaled_dst_width = width;
            scaled_dst_height = height;
            std::printf("video_scale src=%ux%u crop=%ux%u dst=%ux%u max_width=%u\n",
                        static_cast<unsigned>(scaled_from_width),
                        static_cast<unsigned>(scaled_from_height),
                        static_cast<unsigned>(region.width), static_cast<unsigned>(region.height),
                        static_cast<unsigned>(width), static_cast<unsigned>(height),
                        static_cast<unsigned>(active_scale.max_width));
            std::fflush(stdout);
          }
        } else if (!scale_failed_reported) {
          scale_failed_reported = true;
          std::fprintf(stderr, "host: 裁剪缩放失败（%s），仍按原尺寸发送\n", StatusName(scaled));
          std::printf("video_scale failed=%s\n", StatusName(scaled));
          std::fflush(stdout);
        }
      } else {
        // 计划就是"整帧原尺寸"：不重采样也是落地了（sent 已经是这份几何）。
        plan_landed = true;
      }
    } else if (active_scale.requested() && !scale_disabled) {
      const std::uint32_t target_width = wanted.out_width;
      const std::uint32_t target_height = wanted.out_height;
      if (config.frame_scaler == nullptr) {
        if (!scale_unavailable_reported) {
          scale_unavailable_reported = true;
          std::fprintf(stderr,
                       "host: 本平台没有缩放后端（--max-width/--scale 不生效），仍按 %ux%u 发送\n",
                       static_cast<unsigned>(width), static_cast<unsigned>(height));
          std::printf("video_scale available=0\n");
          std::fflush(stdout);
        }
      } else if (target_width != 0 && target_height != 0) {
        const std::uint32_t scaled_from_width = width;
        const std::uint32_t scaled_from_height = height;
        const Status scaled = config.frame_scaler->Scale(
            pixels, width, height, stride, media::SourceRegion::Full(width, height), target_width,
            target_height, &scaled_frame);
        if (IsOk(scaled) && scaled_frame.data != nullptr) {
          pixels = scaled_frame.data;
          pixels_scaled = true;
          stride = scaled_frame.stride;
          width = scaled_frame.width;
          height = scaled_frame.height;
          // 只在尺寸变化时打一行：长稳日志里每帧一行没有信息量。
          if (scaled_from_width != scaled_src_width || scaled_from_height != scaled_src_height ||
              width != scaled_dst_width || height != scaled_dst_height) {
            scaled_src_width = scaled_from_width;
            scaled_src_height = scaled_from_height;
            scaled_dst_width = width;
            scaled_dst_height = height;
            std::printf("video_scale src=%ux%u dst=%ux%u max_width=%u scale=%.2f\n",
                        static_cast<unsigned>(scaled_from_width),
                        static_cast<unsigned>(scaled_from_height), static_cast<unsigned>(width),
                        static_cast<unsigned>(height),
                        static_cast<unsigned>(active_scale.max_width), active_scale.factor);
            std::fflush(stdout);
          }
        } else if (!scale_failed_reported) {
          scale_failed_reported = true;
          std::fprintf(stderr, "host: 缩放失败（%s），仍按原尺寸发送\n", StatusName(scaled));
          std::printf("video_scale failed=%s\n", StatusName(scaled));
          std::fflush(stdout);
        }
      }
    }
    // ---- 判黑必须也落在**这一帧真的要送出去的那块 buffer** 上（NYCD-150）----
    //
    // 上面那次判黑看的是**源帧**。CPU 缩放会把 pixels 换成 scaled_frame —— 两块不同的内存。
    // 缩放器交出一块尺寸正确、内容全 0 的缓冲时（未初始化的目标 buffer / HALFTONE 的目标 DC
    // 没配好 / GPU 读回失败后填零），源帧有内容，于是 `capture_black frames=0`、
    // `capture_degraded=0`、`video_static` 一切照常，而对端拿到的是纯黑。
    // 这就是现场「三层指标全绿而画面全黑」的机制：判据与被判的对象不是同一块内存。
    //
    // GPU 快路（capture_delivered）不走这里：那条路上 width/height 就是 frame 的实测值，
    // pixels 仍是 frame.data，判过的就是发出去的（同一个指针，同一帧）。
    if (pixels_scaled && width <= 65535u && height <= 65535u && scaled_frame.data != nullptr) {
      const FrameVerdict sent_verdict = black_detector.Inspect(
          ByteSpan{pixels, scaled_frame.size}, static_cast<std::uint16_t>(width),
          static_cast<std::uint16_t>(height), stride, PixelFmt::BGRA8);
      const float sent_luma = black_detector.stats().last_luma_mean;
      const bool sent_unreadable = sent_verdict != FrameVerdict::Content ||
                                   sent_luma <= kUnreadableLumaMean;
      if (sent_unreadable) {
        ++capture_scale_black;
        capture_degraded = true;
        const std::uint64_t scale_black_us = clock.NowUs();
        if (scale_black_report_us == 0 || scale_black_us - scale_black_report_us >= 5000000ull) {
          scale_black_report_us = scale_black_us;
          std::printf(
              "capture_scale_black frames=%llu src_luma=%.1f sent_luma=%.1f sent=%ux%u "
              "verdict=%s level=%s\n",
              static_cast<unsigned long long>(capture_scale_black),
              static_cast<double>(frame_luma_mean), static_cast<double>(sent_luma),
              static_cast<unsigned>(width), static_cast<unsigned>(height),
              FrameVerdictName(sent_verdict),
              capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
          std::printf("host_state capture_level=%s capture_degraded=1 encoder=%s reason=scale_black\n",
                      capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
                      video_encoder.encoder != nullptr
                          ? media::EncoderKindName(video_encoder.encoder->kind())
                          : "none");
          std::fflush(stdout);
        }
        // 自愈：不再用这一跳。黑的是缩放器的输出，源帧是好的 —— 继续缩只会每帧丢一张黑图，
        // 而换捕获后端解决不了（GDI 也走同一个 CPU 缩放器）。退回原尺寸发整帧，
        // 代价是带宽，收益是画面回来；下一帧会重算 plan，ack 如实说 Geometry。
        if (!scale_disabled) {
          scale_disabled = true;
          std::fprintf(stderr,
                       "host: 缩放后端交出全黑帧（源 luma=%.1f，输出 luma=%.1f），本次会话不再缩放\n",
                       static_cast<double>(frame_luma_mean), static_cast<double>(sent_luma));
          std::printf("video_scale disabled=1 reason=black_output\n");
          std::fflush(stdout);
        }
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        note_stall(clock.NowUs());
        return;
      }
    }
    // 到这里 width/height 就是编码器马上要吃的那一帧的尺寸 —— ack 的输出尺寸只能来自它。
    sent.out_width = width;
    sent.out_height = height;
    if (have_plan && !plan_landed) {
      // 计划没落地（没有缩放后端 / 缩放失败）：这不是"裁剪生效了"，理由必须是"拒绝了这次裁剪"。
      sent_reason = protocol::ViewportReason::Geometry;
      if (!viewport_crop_unavailable_reported) {
        viewport_crop_unavailable_reported = true;
        std::fprintf(stderr,
                     "host: 可视区裁剪不生效（本平台没有缩放后端），仍按 %ux%u 发整帧\n",
                     static_cast<unsigned>(frame_width), static_cast<unsigned>(frame_height));
        std::printf("viewport_crop unavailable=1 reason=no_frame_scaler\n");
        std::fflush(stdout);
      }
    }
    // "Static" 的判据是**送出的几何**与上一份相同，不是计划相同：没有缩放后端时每一份
    // 计划都落成同一个整帧，反复上报不该被当成几何变化（那会换来一串无意义的 IDR）。
    const bool sent_changed = !have_applied_geometry || !(sent == applied_geometry);
    if (have_plan && sent_changed) {
      // **只有输出尺寸变了才需要 IDR**（见 media::PlanNeedsReconfigure 的说明）。判据用的是
      // `sent.out_*` —— 真正送进编码器那一帧的尺寸，不是计划：计划落不了地时它等于整帧，
      // 那种情况本来就没有编码器重配，也就没有理由要 IDR。
      // 平移（缩放倍数不变）时裁剪窗口变了、输出尺寸不变：编码器与解码器的参考帧一个字节
      // 都没改，P 帧照常解。旧实现在这里按「裁剪矩形变了」绕过闸门要 IDR，于是用户每拖一
      // 下画面就出一颗 1080p 的 IDR —— mf_software 上一颗几十毫秒，拖动因此一顿一顿的。
      const bool out_resized =
          !have_applied_geometry || media::PlanNeedsReconfigure(applied_geometry, sent);
      applied_geometry = sent;
      have_applied_geometry = true;
      ++viewport_applied;
      viewport_refresh_pending = true;
      const bool idr_requested =
          out_resized && IsOk(request_idr_gated("Viewport", 0, /*bypass_gate=*/true));
      viewport_idr += idr_requested ? 1 : 0;
      std::printf(
          "viewport crop=%u,%u,%ux%u out=%ux%u scale=%.2f reason=%s seq=%u apply_ms=%llu%s"
          " idr=%s\n",
          static_cast<unsigned>(sent.source_x), static_cast<unsigned>(sent.source_y),
          static_cast<unsigned>(sent.source_width), static_cast<unsigned>(sent.source_height),
          static_cast<unsigned>(sent.out_width), static_cast<unsigned>(sent.out_height),
          viewport_client_scale, std::string(protocol::ViewportReasonName(sent_reason)).c_str(),
          viewport_seq,
          static_cast<unsigned long long>((clock.NowUs() - viewport_request_us) / 1000ull),
          plan_landed ? "" : " crop_unavailable=1", idr_requested ? "resize" : "no");
      std::fflush(stdout);
    } else if (have_plan && viewport_pending) {
      ++viewport_static;
    }
    if (viewport_pending) {
      viewport_pending = false;
      protocol::ViewportAck ack{};
      ack.seq = viewport_seq;
      // source_* 是**桌面**尺寸，不是这一帧（NYCD-151）。GPU 捕获后端交出来的已经是裁剪+
      // 缩放后的那一块，用 frame_width 会让 crop/source 恒等于整帧 —— 主控端把这一块当成
      // 整块桌面摆放，画面比例与落点一起偏，而 ack 自身看着完全自洽（2026-12-05 现场
      // `整帧 572×1080 → 572×1080`，同时 `ack桌面 572×1080 ≠ 618`）。
      const media::SourceExtent source_extent = media::AckSourceExtent(
          frame_width, frame_height, capture_source_width, capture_source_height);
      ack.source_width =
          static_cast<std::uint16_t>(source_extent.width > 65535u ? 65535u : source_extent.width);
      ack.source_height = static_cast<std::uint16_t>(source_extent.height > 65535u
                                                        ? 65535u
                                                        : source_extent.height);
      ack.crop_x = sent.source_x;
      ack.crop_y = sent.source_y;
      ack.crop_w = sent.source_width;
      ack.crop_h = sent.source_height;
      ack.out_width =
          static_cast<std::uint16_t>(sent.out_width > 65535u ? 65535u : sent.out_width);
      ack.out_height =
          static_cast<std::uint16_t>(sent.out_height > 65535u ? 65535u : sent.out_height);
      // !have_plan（源帧比可编码下限还窄）：照旧报 Geometry，输出尺寸仍是真值。
      ack.reason = have_plan && sent_changed ? sent_reason : protocol::ViewportReason::Static;
      if (!have_plan) {
        ack.reason = protocol::ViewportReason::Geometry;
      }
      // ack 由主循环发：pump_video 定义在 PeerSession 之前（`session` 那时还不存在），
      // 而这里是逐帧热路径 —— 为了发一条每秒最多几条的消息把它整体后移不值得。
      // 主循环在同一拍里紧接着调用 pump_video 之后发出，所以对端看到的时序不变。
      viewport_ack_out = ack;
      viewport_ack_pending = true;
    }

    // ---- 静止判定：没有真实变化就不编码、不发帧 ----
    //
    // 为什么在缩放之后判：判据必须作用在**真正要发出去的那张图**上。在原始分辨率上
    // 「变了」、缩完其实一模一样的情况并不少见（缩放本身就会抹平细小差异），
    // 拿原始图判就是白白多发一帧。
    //
    // 为什么首帧必须发：主控端此刻还没有任何画面。为什么对端请求的关键帧必须发：
    // 那是它解码器参考链断掉之后的唯一恢复手段，跳过它等于让画面永久定格。
    media::ChangeResult change{};
    if (config.static_skip && video_encoder.encoder != nullptr) {
      change = change_detector.Analyze(pixels, width, height, stride);
      last_change = change;
      if (change.edge_checked) {
        ++edge_recheck_frames;
        // 复核只在「格级判没变」时跑，所以这里的 changed 只可能是复核翻回来的。
        if (change.changed) {
          ++edge_changed_frames;
        }
      }
      const std::uint64_t gate_now_us = clock.NowUs();
      // 静止**不发媒体帧**（Captain 2026-12-01 第 4 条「静止心跳不再发全帧」）。
      //
      // 原来每秒补一帧"心跳"是为了让对端知道我还活着 —— 但这一帧几乎总是被编码器当成 IDR：
      // 实测 5 分钟静止桌面出了 10–11 颗，每颗 11.7 KB（1080p 合成图；真实桌面按用户实测
      // 是 60–120 KB）。在旧地板 200 kbps 下每颗就是 0.5–4.8 秒的预算 —— 这正是"画面糊 +
      // 帧率塌到 4.3"的一半。活性改由会话层承担：`session.stats` 每秒一条、TCP 自身的
      // 存活判定、主控端每秒的 video_feedback 都是双向的。媒体帧只在**画面真的变了**
      // （或对端要 IDR、或首帧）时发。
      // 对端有没有画面（NYCD-148）：判据只看接收侧的自报，不看我们自己发了多少。
      // 为什么这个位置：静止闸门是「这一帧要不要走编码器」的唯一决定点，而现场的症状正是
      // 「对端一帧都没解开」却一路走静止跳过 —— 拦在这里才能让「对端黑屏」这一次自我纠正。
      media::PeerPictureGate::Input peer_input;
      peer_input.feedback_seen = feedback_samples_received > 0;
      peer_input.recv_frames = peer_recv_frames_total;
      peer_input.tx_frames = video_tx_frames;
      peer_input.now_us = gate_now_us;
      const media::PeerPictureGate::Decision peer_decision = peer_picture.Observe(peer_input);
      if (peer_decision.force_send) {
        ++peer_norecv_reports;
        if (peer_norecv_report_us == 0 || gate_now_us - peer_norecv_report_us >= 5000000ull) {
          peer_norecv_report_us = gate_now_us;
          std::printf(
              "video_peer_norecv sent=%llu recv=0 samples=%u forced=%llu keyframe=1 "
              "encoder=%s\n",
              static_cast<unsigned long long>(video_tx_frames),
              static_cast<unsigned>(peer_decision.zero_samples),
              static_cast<unsigned long long>(peer_norecv_reports),
              video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                               : "none");
          std::fflush(stdout);
        }
        if (peer_decision.force_keyframe) {
          (void)request_idr_gated("peer_norecv", 0, /*bypass_gate=*/true);
        }
      }
      // 指针也是画面的一部分（2026-12-09 NYCD-200）：后端把光标烘焙进帧时，一次只移动光标、
      // 背景没变的帧可能落在静止判定的阈值以下（细描边被格子均值摊平、25 个采样点又没踩中）。
      // 判据不看像素、只看事实：**上次发帧之后指针被移动过**，就必须发。
      // 不烘焙光标的后端（Linux/X11、桌面壳自己叠本地光标）不受影响：那里的指针不在帧里。
      const bool pointer_needs_frame =
          media::PointerNeedsFrame(capture != nullptr && capture->cursor_baked(),
                                   pipeline.last_pointer_move_us(), last_tx_us);
      const bool must_send = change.changed || !change_detector.static_mode() ||
                             forced_keyframe_pending || video_tx_frames == 0 ||
                             viewport_refresh_pending || peer_decision.force_send ||
                             pointer_needs_frame;
      if (!must_send) {
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        // 「对端没有画面」的帧不走「静止」这条账（NYCD-133，NYCD-148 扩到三档）：它没有被编码，
        // 但**不是**「内容没变、一切正常」。改前两者共用 static_active / video_skipped_frames，
        // 一屏漆黑于是在日志里与一屏静止文档逐字相同（`video_static enter` + `skipped` 一路涨），
        // 而健康那一栏照旧是 0。带宽行为不变（仍然不重复编码一张一模一样的黑图），
        // 变的只是**说法**。三档（全黑/暗到看不清/缓冲不合法）在这里必须同口径 ——
        // 只把 UniformBlack 排除在外，正是「暗到看不清」还会掉进静止账的原因。
        if (unreadable_frame) {
          ++capture_black_skipped;
          const std::uint64_t black_skip_us = clock.NowUs();
          if (black_skip_us - capture_black_report_us >= 5000000ull) {
            // 每 5 秒一行：长稳日志里能看出「黑了多久」，又不至于每秒刷屏。
            capture_black_report_us = black_skip_us;
            std::printf("capture_black skipped=%llu streak=%u silent_ms=%llu\n",
                        static_cast<unsigned long long>(capture_black_skipped),
                        static_cast<unsigned>(capture_black_streak),
                        static_cast<unsigned long long>((black_skip_us - last_tx_us) / 1000ull));
            std::fflush(stdout);
          }
          return;
        }
        ++video_skipped_frames;
        const std::uint64_t skip_now_us = gate_now_us;
        if (!static_active) {
          // 进静止是**事件**：一行日志，事后才能回答「这 60 秒为什么一个字节没发」。
          static_active = true;
          content_static = true;
          static_enter_us = skip_now_us;
          static_report_us = skip_now_us;
          std::printf("video_static enter streak=%u cell_threshold=%u after_frames=%llu\n",
                      static_cast<unsigned>(change_detector.static_streak()),
                      static_cast<unsigned>(change_detector.config().cell_threshold),
                      static_cast<unsigned long long>(video_tx_frames));
          std::fflush(stdout);
        } else if (skip_now_us - static_report_us >= 5000000ull) {
          // 每 5 秒一行心跳：长稳日志里能看出「静止了多久」，又不至于每秒刷屏。
          static_report_us = skip_now_us;
          // luma_mean / non_black 是这两秒**实际采集到的那张图**的实测值（NYCD-148）：
          // 静止那一行原来看不出「对端手里那张图是亮的还是黑的」，于是「一屏静止的桌面」
          // 与「一片漆黑」在这条心跳上逐字相同 —— 现场正是靠这两个数才分得开。
          std::printf("video_static skipped=%llu silent_ms=%llu luma_mean=%.1f non_black=%.4f\n",
                      static_cast<unsigned long long>(video_skipped_frames),
                      static_cast<unsigned long long>((skip_now_us - last_tx_us) / 1000ull),
                      static_cast<double>(black_detector.stats().last_luma_mean),
                      static_cast<double>(black_detector.stats().last_non_black_ratio));
          std::fflush(stdout);
        }
        return;  // 既不编码也不发：这才是「不烧带宽」
      }
      // "离开静止"只在**内容真的变了**（或对端要关键帧/首帧）时发生。原来只要发了帧就清
      // static_active，而心跳每秒发一帧 —— 于是静止态每秒 enter/leave 一次：日志里刷满
      // `video_static enter/leave`，反馈门（status=static_state）也永远踩空（实测 5 分钟
      // 静止桌面里 enter/leave 各 30 次以上）。心跳只是"证明我还活着"，不是"画面变了"。
      const bool static_really_ended = change.changed || forced_keyframe_pending ||
                                       !change_detector.static_mode() || viewport_refresh_pending;
      if (static_active && static_really_ended) {
        static_active = false;
        // 「变化才恢复」的判据是**脏区有多大**，不是"有没有变化"：光标移动、插入符闪烁、
        // 托盘小动效都会让静止判定退出，而画面在用户眼里一动不动。2% 屏是分界：一块光标
        // （现场 32x16@720,448 = 0.08%）远低于它，换窗口/滚动/打字整行都在它之上。
        content_static = change.dirty_area_ratio < media::kContentStaticDirtyRatio;
        const std::uint64_t silent_ms =
            last_tx_us == 0 ? 0 : (clock.NowUs() - last_tx_us) / 1000ull;
        // 字段名按产品口径写全（dirty_*）：这行是「静止了多久 + 哪里在变」的唯一现场，
        // 事后要能拿它回答「刚才那一下是整屏在动还是一小块在动」。
        std::printf(
            "video_static leave skipped=%llu silent_ms=%llu dirty_block_count=%u "
            "dirty_area_ratio=%.4f dirty_bbox=%ux%u@%u,%u dirty_bbox_area_ratio=%.4f "
            "dirty_regions_count=%u dirty_motion_score=%.3f edge_block_count=%u\n",
            static_cast<unsigned long long>(video_skipped_frames),
            static_cast<unsigned long long>(silent_ms),
            static_cast<unsigned>(change.dirty_block_count), change.dirty_area_ratio,
            static_cast<unsigned>(change.dirty_bbox_width),
            static_cast<unsigned>(change.dirty_bbox_height),
            static_cast<unsigned>(change.dirty_bbox_x), static_cast<unsigned>(change.dirty_bbox_y),
            change.dirty_bbox_area_ratio, static_cast<unsigned>(change.dirty_regions_count),
            change.dirty_motion_score, static_cast<unsigned>(change.edge_block_count));
        std::fflush(stdout);
        if (change.dirty_bbox_full_frame) {
          // 脏块分散 → 包围盒盖住大半屏，没有信息量：明确说「这一帧走的是全画面路径」，
          // 而不是让下游拿一个 90% 屏的包围盒当局部区域用。
          ++scattered_bbox_reports;
          std::printf(
              "dirty_bbox full_frame=1 reason=scattered dirty_regions_count=%u "
              "dirty_area_ratio=%.4f dirty_bbox_area_ratio=%.4f\n",
              static_cast<unsigned>(change.dirty_regions_count), change.dirty_area_ratio,
              change.dirty_bbox_area_ratio);
          std::fflush(stdout);
        }
      }
    }

    // ---- 文字区域保护 ----
    //
    // 改的是「编码器将要看到的像素」：文字/边缘块锐化，其余块按档位平滑。
    // 为什么必须写进一份可变缓冲：激励图（--stimulus-bmp）是每帧重复使用的同一块内存，
    // 原地锐化会逐帧叠加，几十帧后画面会变成浮雕 —— 这类缺陷在只看一帧的测试里看不见。
    // ---- 文字保护：两层判据 ----
    //
    // 外层（链路）：目标码率双阈值滞回。只有弱链路上才值得动编码器输入像素。
    // 内层（内容）：文字覆盖率双阈值滞回（进入 4%、退出 1.5%，实测覆盖率见 text_mask.hpp）。
    //   单阈值会在「这一帧 4.9%、下一帧 5.1%」时逐帧开关，主控端看到字一会儿锐一会儿糊。
    // 显式给了强度（--text-protect 1|2）就跳过两层判据按固定强度跑 —— 脚本要可复现。
    bool text_detect_needed = false;
    bool text_force_apply = false;
    if (config.text_protect_auto && !config.region_filter.active()) {
      media::TextProtectEvent kbps_event = media::TextProtectEvent::None;
      const std::uint32_t now_kbps = adaptive.target().kbps;
      const bool weak_link = text_protect_gate.Update(now_kbps, &kbps_event);
      if (kbps_event != media::TextProtectEvent::None) {
        const bool hysteresis =
            kbps_event == media::TextProtectEvent::HoldOn || kbps_event == media::TextProtectEvent::HoldOff;
        std::printf("text_protect %s reason=%s kbps=%u enter=%u exit=%u\n",
                    weak_link ? "on" : "off", hysteresis ? "hysteresis" : "kbps",
                    static_cast<unsigned>(now_kbps),
                    static_cast<unsigned>(text_protect_gate.enter_kbps()),
                    static_cast<unsigned>(text_protect_gate.exit_kbps()));
        std::fflush(stdout);
      }
      text_detect_needed = weak_link;
      if (!weak_link) {
        // 离开弱链路：内层门回到「关」，下次进弱链路时重新按覆盖率决定，
        // 而不是沿用上一段弱链路里的状态。
        coverage_gate.Reset();
      }
    } else if (config.region_filter.active()) {
      text_detect_needed = true;
      text_force_apply = true;
    }

    if (text_detect_needed) {
      std::uint8_t* mutable_pixels = nullptr;
      if (from_capture) {
        mutable_pixels = frame.data;
      } else if (pixels == scaled_frame.data) {
        mutable_pixels = scaled_frame.data;
      } else if (from_stimulus) {
        // 激励图是每帧重复使用的**同一块**内存：先拷一份再改，否则锐化会逐帧叠加。
        stimulus_filtered.assign(pixels, pixels + static_cast<std::size_t>(stride) * height);
        mutable_pixels = stimulus_filtered.data();
        pixels = mutable_pixels;
      }
      if (mutable_pixels != nullptr) {
        media::DetectText(mutable_pixels, width, height, stride, config.text_mask, &text_mask);
        text_coverage_sum += text_mask.coverage();
        ++text_filter_frames;
        bool apply = text_force_apply;
        if (!text_force_apply) {
          const bool previous = coverage_gate.active();
          const bool on = coverage_gate.Update(text_mask.coverage());
          if (on != previous) {
            std::printf("text_protect %s reason=coverage ratio=%.4f enter=%.3f exit=%.3f\n",
                        on ? "on" : "off", text_mask.coverage(), coverage_gate.enter_ratio(),
                        coverage_gate.exit_ratio());
            std::fflush(stdout);
          }
          apply = on;
        }
        // 自动模式用半强度锐化：全强度会把抗锯齿边缘推成锯齿（8 Mbps 实测过冲 P99
        // 5→78，半强度 53）。平涂平滑保持启动参数 —— 它改的是静态外观，不替用户默认打开。
        active_filter.text_sharpen =
            apply ? (text_force_apply ? config.region_filter.text_sharpen : 1u) : 0u;
        active_filter.background_smooth = apply ? config.region_filter.background_smooth : 0u;
        if (active_filter.active()) {
          (void)media::ApplyRegionFilter(text_mask, active_filter, mutable_pixels, width, height,
                                        stride);
        }
      }
    }

    if (video_encoder.encoder == nullptr) {
      // 编码器已经坏了（或从没建起来）：每来一帧都算一次故障，退避窗口到了才重建。
      if (encoder_backoff.NoteFault()) {
        rebuild_encoder(width, height, "unavailable");
      }
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      note_stall(clock.NowUs());
      return;
    }

    if (width != encoder_width || height != encoder_height) {
      // 首帧几何：编码器是按估计尺寸建的（见上面的 initial_width），还没出过任何一帧，
      // 此时 Configure 是初始化而不是「改一个活动对象」，不需要换新也不需要重新要 IDR。
      if (!encoder_streamed) {
        media::EncoderConfig adjusted = encoder_config;
        adjusted.width = static_cast<std::uint16_t>(width);
        adjusted.height = static_cast<std::uint16_t>(height);
        const Status configured = video_encoder.encoder->Configure(adjusted);
        if (!IsOk(configured)) {
          std::fprintf(stderr, "host: 编码器初始化几何 %ux%u 失败（%s）\n",
                       static_cast<unsigned>(width), static_cast<unsigned>(height),
                       StatusName(configured));
          if (from_capture) {
            (void)capture->Release(&frame);
          }
          note_stall(clock.NowUs());
          return;
        }
        encoder_config = adjusted;
        encoder_width = width;
        encoder_height = height;
      } else if (!rebuild_encoder(width, height, "resize", /*planned=*/true)) {
        // 尺寸变了：**新建**一个编码器，不在活动对象上 Configure。
        //
        // 为什么（2026-12-12 三次现场 + 本机复现）：MF 的硬件 MFT 是异步的，我们曾用
        // `MF_TRANSFORM_ASYNC_UNLOCK` 把它当同步用。`Configure` 的 FLUSH → SetOutputType
        // → START，以及 `Shutdown` 后的释放，都会和它自己的 RTWorkQ 工作线程撞上 ——
        // nvEncMFTH264x.dll 里 read/write 0xffffffffffffffff / 0x24，崩溃线程是 RTWorkQ。
        // 平台层现在直接拒绝异步 MFT（见 mf_common.hpp 的 ConfigureSyncTransform），但尺寸
        // 变化仍然只走"新建对象"这一条：不在一个已经出过帧的编码器上改媒体类型。
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        note_stall(clock.NowUs());
        return;
      }
    }
    // 先 drain 再看积压。
    drain_encoded();
    // 最新帧优先：在途的视频已经排了超过「链路 250ms 的量」时，这一帧**直接丢**。
    //
    // ★ NYCD-129 改判据：以前看的是 `channel.stats().send_queue_messages >= 2`，而那个数在
    //   本拍被采样时**恒为 0** —— Tick 刚把整个发送缓冲同步写完并清零，紧接着才轮到 pump_video。
    //   于是"我们产出的比链路送得出去的多"这件事实从来没被记下来过，`frames_dropped_stale`
    //   永远是 0，自适应的三条降档证据全都不响（400 kbps 限速 14 秒、29 个样本、一次 `adaptive
    //   step=` 都没有）。现在视频走分级队列，积压落在视频道上，是一个任何时刻都读得到的实数。
    //
    // 判据用**时间**而不是消息条数：一条 1080p 的帧约 50 条分片，而不同分辨率/内容的帧差三倍，
    // "≥2 条"在不同帧上对应的等待时间相差一个数量级。按链路实测速率折算成毫秒，
    // 含义才与 SendQueue 的 channel_queue_budget_ms 一致（同一个字节预算在快慢链路上
    // 对应的时间差三个数量级）。速率未知（会话刚开始）时给一个大预算：宁可短暂多压一点，
    // 也不要在还不知道带宽的时候把画面全丢光。
    const std::size_t video_queued_bytes = send_queue.stats().video.queued_bytes;
    if (video_queued_bytes >= VideoBacklogLimit(feedback_link_kbps)) {
      ++frames_dropped_stale;
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      return;
    }

    // 超出码率预算就不发这一帧。为什么在编码之前判：编了再丢是白花 CPU，而且帧率也不会降。
    // 为什么必须在这里判：编码器自己在不可压内容上根本不执行码控（BitrateBudget 头注释的实测）。
    if (!bitrate_budget.TryAdmit(clock.NowUs() / 1000ull, last_frame_bytes)) {
      ++frames_skipped_budget;
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      // 每 30 次打一行：这是'目标码率真的在管住实际输出'的唯一直接证据，但不能刷屏。
      if (frames_skipped_budget % 30u == 1u) {
        std::printf("video_budget refused=%llu cap_kbps=%u target_kbps=%u last_frame_bytes=%u"
                    "%c",
                    static_cast<unsigned long long>(frames_skipped_budget),
                    static_cast<unsigned>(bitrate_budget.cap_kbps()),
                    static_cast<unsigned>(bitrate_budget.target_kbps()),
                    static_cast<unsigned>(last_frame_bytes), 10);
        std::fflush(stdout);
      }
      return;
    }
    const std::size_t bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    const std::uint64_t pts_us = video_frame_index * frame_interval_us;
    // 这里**不**给光标打戳：这一帧还没发出去（限流/静态跳过都可能让它留在本地），
    // 用它的 pts 打戳会让主控端把光标一直等在一帧永远不会上屏的画面上。
    // 打戳在 drain_encoded 里「真的发出去」之后做（见 cursor_last_pts_us 的声明处）。
    cursor_frame_width = width;
    cursor_frame_height = height;
    ++video_submitted;
    const std::uint64_t encode_start_us = clock.NowUs();
    Status encoded = video_encoder.encoder->Encode(MakeSpan(pixels, bytes), stride, pts_us);
    for (int retry = 0; encoded == Status::Busy && retry < 5; ++retry) {
      drain_encoded();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      encoded = video_encoder.encoder->Encode(MakeSpan(pixels, bytes), stride, pts_us);
    }
    // 缓存这一帧（见 last_frame_copy 的声明处）：静止时靠它重新提交。
    if (bytes > 0 && bytes <= static_cast<std::size_t>(stride) * height) {
      last_frame_copy.assign(pixels, pixels + bytes);
      last_frame_width = width;
      last_frame_height = height;
      last_frame_stride = stride;
    }
    if (from_capture) {
      (void)capture->Release(&frame);
    }
    {
      // 编码耗时按「提交到返回」记（不含后续 drain）：用户看到的延迟大头是编码+发送队列，
      // 这一项是唯一能判断"是不是编码器跟不上"的数。
      const std::uint64_t encode_us = clock.NowUs() - encode_start_us;
      const std::uint32_t encode_us32 =
          static_cast<std::uint32_t>(encode_us > 0xFFFFFFFFull ? 0xFFFFFFFFull : encode_us);
      encode_latency_us_ring.push_back(encode_us32);
      if (encode_latency_us_ring.size() > 120) {
        encode_latency_us_ring.erase(encode_latency_us_ring.begin());
      }
    }
    if (!IsOk(encoded)) {
      std::fprintf(stderr, "host: 编码失败（%s）\n", StatusName(encoded));
      // 同上：Encode 失败是「编码器这一路坏了」，不是「这条会话不该再有画面」。
      if (encoder_backoff.NoteFault()) {
        rebuild_encoder(width, height, "encode");
      }
      note_stall(clock.NowUs());
      return;
    }
    encoder_backoff.NoteHealthy();
    encoder_streamed = true;
    // 这一帧真的编码了（并且马上要发出去）：把它的亮度格记为基线。
    // 注意顺序 —— 必须在 Encode 成功之后，否则「编码失败被跳过」的那些帧会污染基线，
    // 下次明明该发的变化会被判成没变。
    if (config.static_skip) {
      change_detector.Commit();
    }
    // 这一帧已经带上了新计划的内容：清掉「必须发一帧」的标记。放在 Encode 成功之后，
    // 编码失败/被丢帧时它仍然挂着，下一拍会重试。
    viewport_refresh_pending = false;
    ++video_frame_index;
    drain_encoded();
    // 按**真实**字节数记账：估计值只用来判'放不放行'，账只记一次。
    bitrate_budget.Commit(clock.NowUs() / 1000ull,
                          static_cast<std::uint32_t>(frame_wire_bytes > 0xFFFFFFFFull
                                                            ? 0xFFFFFFFFull
                                                            : frame_wire_bytes));
    last_frame_bytes = static_cast<std::uint32_t>(frame_wire_bytes > 0xFFFFFFFFull
                                                       ? 0xFFFFFFFFull
                                                       : frame_wire_bytes);
    frame_wire_bytes = 0;
  };


  std::uint32_t handled = 0;

  // 兼容既有 runner/smoke：客户端暂不发 hello/start；这里沿用旧语义。
  // 版学校验仍然生效：一旦收到 hello，低版本会被 VERSION_UNSUPPORTED 拒绝。
  PeerSessionConfig session_config;
  session_config.local_role = protocol::Role::Host;
  session_config.auto_active = true;
  PeerSession session(*channel, clock, session_config);

  // ---- 文件互传（schema_rev 21）----
  //
  // 所有出站控制消息与视频/文件块都经过同一个分级队列：Input.reliable 插在最前，
  // 文件块每 8 块让一次视频（口径见 transport/send_queue.hpp）。
  session.SetSendQueue(&send_queue);

  // ---- 光标通道（schema_rev 26，NYCD-201）----
  //
  // 发送侧的取舍（单槽只保留最新 / 形状按内容哈希去重 / 归一化）全在
  // session::CursorChannelSender 里；这里只做编排：谁触发协商、几何从哪里来、每拍采一次。
  CursorChannelSender cursor_channel(session, clock);
  // 客户端的第一条 cursor_shape_request（shape_id = 0）就是「我支持光标通道」的声明。
  // 在它到达之前**保持烘焙** —— 老客户端所以一个指针都不会丢（它不认这条消息，只会照旧
  // 从视频像素里看指针）。
  const auto activate_cursor_channel = [&]() {
    if (cursor_channel_active) {
      return;
    }
    // 没有采集后端（激励图 / 纯回显）时画面里本来就不含指针，烘焙这件事不存在：
    // 只要有一个光标来源就可以开通道。要求「必须有 capture」会把 --stimulus-bmp
    // 这条验收路径整条堵死（合成源永远发不出去）。
    if (config.cursor_source == nullptr) {
      std::printf("cursor_channel active=0 reason=%s\n",
                  "no_cursor_source");
      std::fflush(stdout);
      return;
    }
    if (capture != nullptr && capture->cursor_baked()) {
      const Status stopped = capture->SetCursorBaking(false);
      if (!IsOk(stopped)) {
        // 后端没有这条开关（WGC 拿不到 session2 的老系统）：保持烘焙并放弃光标通道。
        // 假装关掉就是两个光标 —— 「宁可两个也不能一个都没有」里的那"两个"只该出现在
        // 协商失败这一种情况里，而不该是我们自己造出来的。
        std::printf("cursor_channel active=0 reason=backend_baked status=%s\n",
                    StatusName(stopped));
        std::fflush(stdout);
        return;
      }
    }
    cursor_channel_active = true;
    // 用 Reactivate：回退之后被控端已经重新烘焙过指针，客户端的 last_sent/几何都作废，
    // 第一条状态必须真的上线（否则用户要继续等一次指针移动才看得见指针）。
    cursor_channel.Reactivate();
    // 让主控端知道烘焙已经关掉：cursor_baked 只出现在 session.start 上（rev 7 的字段，
    // 语义在这里变成「这个后端会不会把指针画进帧」）。单屏主机也要发这一条 —— 主控端
    // 靠它才敢画本地合成光标，靠屏表判断该不该发会让单屏用户永远看不到指针。
    protocol::Start report{};
    report.session_id = cursor_session_id;
    report.role = protocol::Role::Host;
    report.profile = protocol::ProfileId::Office;
    report.display_id = capture_display_id;
    // 没有采集后端（激励图 / 纯回显）时不存在烘焙这回事：`capture` 为空是合法状态，
    // 这里直接解引用过一次空指针（2026-12-09 模拟机取证时 nycdesk_host 0xc0000005，
    // 读地址 0x0）。
    report.cursor_baked = capture != nullptr && capture->cursor_baked();
    report.displays = host_displays;
    (void)session.SendStart(report);
    std::printf("cursor_channel active=1 baked=%d transform_version=%u\n",
                report.cursor_baked ? 1 : 0,
                static_cast<unsigned>(cursor_channel.stats().transform_version));
    std::fflush(stdout);
  };
  session.SetCursorShapeRequestHandler([&](const protocol::CursorShapeRequest& request) {
    if (request.shape_id == 0) {
      activate_cursor_channel();
      return;
    }
    cursor_channel.OnShapeRequest(request);
  });

  FileReceivePolicy file_policy;
  file_policy.enabled = config.allow_file_transfer;
  file_policy.directory = config.file_recv_dir;
  file_policy.max_bytes = config.file_max_bytes;
  FileTransferReceiver file_receiver(send_queue, clock, file_policy);
  std::uint64_t file_recv_reported = 0;
  file_receiver.set_progress_handler([&](std::uint64_t received, std::uint64_t /*total*/) {
    LogFileProgress("recv", received, &file_recv_reported);
  });
  file_receiver.set_result_handler([](const FileReceiveResult& result) {
    LogFileReceiveResult(result);
  });

  FileTransferSender file_sender(send_queue, clock);
  const bool file_send_requested = !config.send_file.empty();
  // --send-file 的结局可能在会话线程（file_sender）或文件通道工作线程上产生，
  // 用共享原子状态收口，会话线程只读它决定何时退出与退出码。
  struct FileSendCompletion {
    std::atomic<bool> finished{false};
    std::atomic<bool> ok{false};
  };
  auto file_send_completion = std::make_shared<FileSendCompletion>();
  std::string send_file_name;
  if (file_send_requested) {
    const std::size_t slash = config.send_file.find_last_of("/\\");
    send_file_name =
        slash == std::string::npos ? config.send_file : config.send_file.substr(slash + 1);
  }

  // 文件管理器（schema_rev 30，NYCD-234）：浏览/下载/上传落点的根。
  // enabled 与文件通道是**同一个开关**：能看见文件名不比"能收文件"更轻，一条通道不该
  // 出现"能传不能看"的半开状态（与 rev 21 的"能发不能收"同一条纪律）。
  FileBrowser file_browser(config.file_browse_root, config.allow_file_transfer);
  // 上传落点的解析器：会话内文件族与独立文件通道**共用同一个**（越界/符号链接跳出的判定
  // 只有一份）。两处各写一份的代价是"同一条路径在两条通道上一个被拒、一个被接受"。
  const FileTransferReceiver::TargetResolver resolve_upload_target =
      [&file_browser](const std::string& target_dir, std::string* absolute,
                      protocol::FileRejectReason* reason, std::string* detail) {
        return file_browser.ResolveUploadTarget(target_dir, absolute, reason, detail);
      };
  file_receiver.set_target_resolver(resolve_upload_target);

  // ---- 独立文件通道（schema_rev 33，NYCD-328）----
  //
  // 顺序：先开服务（或拿到壳注入的那一个），再下发令牌。令牌必须由**已认证的会话**下发，
  // 所以这一段只能放在 SRP 之后 —— 它现在就在 SRP 之后（本函数前半段已经跑完握手）。
  FileChannelServer owned_file_server;
  FileChannelServer* file_server = config.file_channel_server;
  if (file_server == nullptr && config.allow_file_transfer && config.file_channel) {
    FileChannelServerConfig file_config;
    file_config.bind_addr = config.bind_addr;
    file_config.port = config.file_port;
    file_config.tls_identity = config.tls_identity;
    file_config.max_bytes = config.file_max_bytes;
    file_config.journal_path = config.file_channel_journal;
    if (IsOk(owned_file_server.Open(file_config))) {
      file_server = &owned_file_server;
    }
  }
  // 每场会话结束都必须 EndSession：revolve 令牌、关闭本场文件通道连接、清掉捕获会话栈
  // 对象（file_browser）的 resolver，并等 worker 真正离开——否则下一场会 BUSY 或悬垂。
  struct FileChannelSessionScope {
    FileChannelServer* server{nullptr};
    ~FileChannelSessionScope() {
      if (server != nullptr) {
        server->EndSession();
      }
    }
  } file_channel_session_scope;
  bool file_channel_ready = false;
  if (config.allow_file_transfer) {
    protocol::FileChannel announce{};
    announce.max_tasks = kFileChannelMaxTasks;
    announce.max_bytes = config.file_max_bytes;
    if (file_server != nullptr && file_server->open()) {
      // 文件通道上的收发结果单独打一行（`file_channel_recv_done` / `file_channel_send_done`）：
      // 与会话内文件族的 `file_recv_done` 分开，才能从日志回答"这份文件到底走了哪条连接"。
      // 格式与失败分支都复用 LogFile*Result（只换前缀）—— 两处各写一份 printf 迟早分歧，
      // 而分歧的表现是"日志里 _done 次数对不上"，正好是 E2E 唯一在看的那个数。
      file_server->set_receive_result_sink([](const FileReceiveResult& result) {
        LogFileReceiveResult(result, "file_channel");
      });
      file_server->set_send_result_sink([file_send_completion, file_send_requested,
                                         send_file_name](const FileSendResult& result) {
        LogFileSendResult(result, "file_channel");
        if (file_send_requested && result.name == send_file_name) {
          file_send_completion->ok.store(result.ok);
          file_send_completion->finished.store(true);
        }
      });
      file_channel_session_scope.server = file_server;
      const std::string token = file_server->BeginSession(file_policy, resolve_upload_target);
      if (!token.empty()) {
        announce.available = true;
        announce.port = file_server->port();
        announce.token = token;
        announce.expires_ms = kFileChannelTokenTtlMs;
        file_channel_ready = true;
      } else {
        announce.available = false;
        announce.port = 0;
        announce.expires_ms = 0;
        announce.reason = "token generation failed";
      }
    } else {
      announce.available = false;
      announce.port = 0;
      announce.expires_ms = 0;
      announce.reason = "file channel listener unavailable";
    }
    (void)session.SendFileChannel(announce);
    // 证据行：文件通道到底开没开、在哪个端口，必须能在宿主日志里对上。
    // 令牌**不进日志**（它是这条新监听面的唯一门槛）。
    if (file_channel_ready) {
      std::printf("file_channel=ready port=%u max_tasks=%u\n",
                  static_cast<unsigned>(announce.port),
                  static_cast<unsigned>(announce.max_tasks));
    } else {
      std::printf("file_channel=unavailable reason=%s\n", announce.reason.c_str());
    }
    std::fflush(stdout);
  }
  // 每次浏览请求一行：界面上的"列不出来 / 点下载没反应"必须能在宿主日志里对上原因
  // （越界、不存在、没开通道、窗口被占）。成功时的列目录不打 —— 翻页会把它刷成噪声，
  // 而成功的证据在客户端的列表里。
  const auto log_browse = [](const char* kind, const std::string& path,
                             const std::string& result, const std::string& detail) {
    std::printf("file_browse kind=%s path=%s result=%s detail=%s\n", kind, path.c_str(),
                result.c_str(), detail.c_str());
    std::fflush(stdout);
  };
  session.SetFileListHandler(
      [&file_browser, &log_browse](const protocol::FileList& request,
                                   protocol::FileList* response) {
        file_browser.OnList(request, response);
        if (!response->error_code.empty()) {
          log_browse("list", request.path, response->error_code, response->message);
        }
      });
  session.SetFileGetHandler(
      [&file_browser, &file_sender, &log_browse, file_server, file_channel_ready](
          const protocol::FileGet& request, protocol::FileGet* response) {
        std::string absolute;
        if (!file_browser.OnGet(request, response, &absolute)) {
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        // 独立文件通道已连上：字节走那条连接（画面/输入不受影响），这里只投递请求。
        // 没连上（老主控端、或文件通道还没建起来）就退回会话内文件族 —— 功能仍然可用，
        // 只是与画面共用一条链路。
        if (file_channel_ready && file_server != nullptr && file_server->connected()) {
          if (file_server->RequestSend(absolute, request.offset)) {
            log_browse("get", request.path, "ok", "file_channel");
            return;
          }
        }
        if (file_sender.active()) {
          // 窗口信用是整条通道的：同一时刻只能有一份在传（排队反而更慢，界面也只有一行进度）。
          response->error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileBusy));
          response->message = "another transfer is already active";
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        const Status offered =
            file_sender.Offer(absolute, FileDirection::HostToClient, request.offset);
        if (!IsOk(offered)) {
          response->error_code = std::string(
              protocol::ErrorCodeName(offered == Status::NotFound
                                          ? protocol::ErrorCode::FileNotFound
                                      : offered == Status::AccessDenied
                                          ? protocol::ErrorCode::FileAccessDenied
                                      : offered == Status::Busy ? protocol::ErrorCode::FileBusy
                                                                : protocol::ErrorCode::Internal));
          response->message = std::string("cannot read this file: ") + StatusName(offered);
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        log_browse("get", request.path, "ok", "");
      });
  // 文件管理器的写操作（schema_rev 31，NYCD-264）：与 file_browser 同一个根、同一个开关。
  // 能看见目录却删不掉，或能删却不用同一个边界，都是把"管理"拆成两套权限事实。
  FileManager file_manager(config.file_browse_root, config.allow_file_transfer);
  session.SetFileMkdirHandler(
      [&file_manager, &log_browse](const protocol::FileMkdir& request,
                                   protocol::FileMkdir* response) {
        file_manager.OnMkdir(request, response);
        if (!response->ok) {
          log_browse("mkdir", request.path, response->error_code, response->message);
        }
      });
  session.SetFileDeleteHandler(
      [&file_manager, &log_browse](const protocol::FileDelete& request,
                                   protocol::FileDelete* response) {
        file_manager.OnDelete(request, response);
        if (!response->ok) {
          log_browse("delete", request.path, response->error_code, response->message);
        }
      });
  session.SetFileMoveHandler(
      [&file_manager, &log_browse](const protocol::FileMove& request,
                                   protocol::FileMove* response) {
        file_manager.OnMove(request, response);
        if (!response->ok) {
          log_browse("move", request.from + " -> " + request.to, response->error_code,
                     response->message);
        }
      });
  session.SetFileRenameHandler(
      [&file_manager, &log_browse](const protocol::FileRename& request,
                                   protocol::FileRename* response) {
        file_manager.OnRename(request, response);
        if (!response->ok) {
          log_browse("rename", request.path, response->error_code, response->message);
        }
      });
  session.SetFileStatHandler(
      [&file_manager](const protocol::FileStat& request, protocol::FileStat* response) {
        file_manager.OnStat(request, response);
      });
  session.SetFileCopyStartHandler(
      [&file_manager, &log_browse](const protocol::FileCopyStart& request,
                                   protocol::FileCopyStart* response) {
        file_manager.OnCopyStart(request, response);
        if (!response->ok) {
          log_browse("copy", request.dest_dir, response->error_code, response->message);
        }
      });
  bool file_offer_sent = false;
  // --send-file 的公告宽限起点（0 = 还没开始计）。与客户端
  // FileTransferBridge::kFileChannelAnnounceGraceMs 同一条理由：通道 ready 之后主控端
  // 还要拨号，而这一行就在循环第一拍 —— 不等的话 --send-file 永远走会话内文件族。
  std::uint64_t file_send_grace_ms = 0;
  std::uint64_t file_send_reported = 0;
  file_sender.set_progress_handler([&](std::uint64_t sent, std::uint64_t /*total*/) {
    LogFileProgress("send", sent, &file_send_reported);
  });
  file_sender.set_result_handler([file_send_completion, file_send_requested,
                                  send_file_name](const FileSendResult& result) {
    LogFileSendResult(result);
    if (file_send_requested && result.name == send_file_name) {
      file_send_completion->ok.store(result.ok);
      file_send_completion->finished.store(true);
    }
  });

  WireFileTransferHandlers(session, file_sender, file_receiver);

  // ---- 剪贴板（schema_rev 34，NYCD-328 阶段二）----
  //
  // 延迟渲染：通知只带格式，内容在对端 clipboard_get 时才读。所以这里没有"推送内容"
  // 的路径 —— 唯一的出口是 OnGet 里按块调 send_sink。
  //
  // 后端为空（Linux 本版）时仍然接线：收到对端通知照常记下（界面能显示"远端有内容"），
  // 但本端读不出内容时如实回 CLIPBOARD_UNAVAILABLE。**不**因为后端缺失就把整族消息关掉 ——
  // 那会让主控端看到"对端不支持剪贴板"，而事实是"对端能看不能给"。
  ClipboardChannel clipboard_channel(config.allow_clipboard ? config.clipboard_backend : nullptr);
  // --pull-clipboard 的一次性状态：收到对端通知 → 发 clipboard_get → 收到内容写本机剪贴板
  // → 收工（与 --send-file 同一条 CLI 口径）。只在会话线程上读写，不跨线程。
  bool clipboard_pull_requested = false;
  bool clipboard_pull_finished = false;
  bool clipboard_pull_ok = false;
  std::uint32_t clipboard_pull_skipped_seq = 0;
  if (config.allow_clipboard) {
    clipboard_channel.set_notice_sink([&session](const protocol::Clipboard& notice) {
      (void)session.SendClipboard(notice);
    });
    clipboard_channel.set_send_sink([&session](const protocol::ClipboardData& data) {
      (void)session.SendClipboardData(data);
    });
    // 收到主控端发来的内容 = 主控端用户点了"粘贴到被控端"。写本机剪贴板并打一行证据：
    // "点了没反应"与"写了但用户没找到"必须能从日志区分开。
    clipboard_channel.set_data_sink([&clipboard_channel, &clipboard_pull_finished,
                                     &clipboard_pull_ok](const protocol::ClipboardData& data) {
      const Status applied = clipboard_channel.ApplyRemote(data);
      std::printf("clipboard_data format=%.*s total=%u err=%s\n",
                  static_cast<int>(protocol::ClipboardFormatName(data.format).size()),
                  protocol::ClipboardFormatName(data.format).data(),
                  static_cast<unsigned>(data.total), data.error_code.c_str());
      std::printf("clipboard_apply format=%s ok=%d detail=%s\n",
                  std::string(protocol::ClipboardFormatName(data.format)).c_str(),
                  IsOk(applied) ? 1 : 0,
                  data.error_code.empty() ? StatusName(applied) : data.error_code.c_str());
      std::fflush(stdout);
      clipboard_pull_finished = true;
      clipboard_pull_ok = IsOk(applied);
    });
    // 剪贴板里的文件走浏览根相对路径：越界判定只有 FileBrowser 一份。
    clipboard_channel.set_path_mapper(
        [&file_browser](const std::string& absolute, std::string* relative) {
          return BrowseRelativeOf(file_browser.root(), absolute, relative);
        });
    session.SetClipboardHandler([&clipboard_channel](const protocol::Clipboard& notice) {
      clipboard_channel.OnNotice(notice);
      std::string formats;
      for (const protocol::ClipboardFormat format : notice.formats) {
        if (!formats.empty()) {
          formats += ",";
        }
        formats.append(protocol::ClipboardFormatName(format));
      }
      std::printf("clipboard_notice seq=%u formats=[%s]\n",
                  static_cast<unsigned>(notice.seq), formats.c_str());
      std::fflush(stdout);
    });
    session.SetClipboardGetHandler([&clipboard_channel](const protocol::ClipboardGet& request) {
      clipboard_channel.OnGet(request);
    });
    session.SetClipboardDataHandler([&clipboard_channel](const protocol::ClipboardData& data) {
      clipboard_channel.OnData(data);
    });
    // 证据行：剪贴板到底开没开、后端在不在。**不**打内容（剪贴板里可能是密码）。
    std::printf("clipboard=%s backend=%s\n",
                config.clipboard_backend != nullptr ? "enabled" : "enabled_no_backend",
                config.clipboard_backend != nullptr ? "native" : "none");
    std::fflush(stdout);
  } else {
    std::printf("clipboard=disabled\n");
    std::fflush(stdout);
  }

  // 证据行：宿主对文件通道的态度必须是可查的，而不是"看代码才知道默认拒绝"。
  // browse_root 一并打出来：越界被拒时，第一个要回答的问题就是"根到底在哪"。
  std::printf("file_transfer=%s recv_dir=%s send_file=%s browse_root=%s\n",
              config.allow_file_transfer ? "enabled" : "disabled",
              config.file_recv_dir.c_str(), config.send_file.c_str(),
              config.file_browse_root.c_str());
  std::fflush(stdout);
  // 一条 camera_state 的**唯一**出口：协议回报、日志行、可见指示三件事必须同时发生，
  // 分开写就会出现「客户端收到 denied、宿主日志里没有」这种事后无法取证的状态。
  //
  // 拆成 report / publish 两层是**必须**的，不是洁癖：camera_start/stop 的响应由 PeerSession
  // 在处理器返回后统一发出，处理器里再 publish 一次，线上就有两条一模一样的 camera_state
  // （2026-12-09 用 CLI 实测：一次 camera_start 收到两条 Streaming）。客户端的状态机是幂等的，
  // 所以它不会坏，但它让「一条状态 = 一次状态变化」这个前提失效 —— 排查时数状态条数会数错。
  // 与麦克风那一路同构（见 report_audio_state）。
  const auto report_camera_state = [&](const protocol::CameraState& state) {
    PrintCameraStateLine(state);
    log::Event camera_event("camera.state");
    camera_event.Role("host")
        .Text("state", std::string(protocol::CameraStreamStateName(state.state)))
        .Text("camera_id", state.camera_id)
        .Text("error_code", state.error_code);
    event_sink.Write(camera_event);
    if (state.state == protocol::CameraStreamState::Denied) {
      // 隐私审计行：未授权时的请求必须留下这一行（谁在什么时候要过摄像头）。
      std::printf("camera_denied camera_id=%s reason=%s", state.camera_id.c_str(),
                  state.error_code.c_str());
      std::fflush(stdout);
    }
    // 可见指示（CLI 形态）：GUI 壳会把同一状态画到托盘/状态栏。指示与状态同源，
    // 不允许壳自己猜一个。
    std::printf("camera_indicator state=%.*s user_visible=1\n",
                static_cast<int>(protocol::CameraStreamStateName(state.state).size()),
                protocol::CameraStreamStateName(state.state).data());
    std::fflush(stdout);
  };
  // 主动推送（不是对某条请求的响应）：记账 + 上线。
  const auto publish_camera_state = [&](const protocol::CameraState& state) {
    report_camera_state(state);
    (void)session.SendCameraState(state);
  };

  // 设备表：会话建立时推一次（未授权也推 —— allowed=false 与空表是两件事，客户端要能
  // 区分「这台机器没有摄像头」与「对方没允许」）。
  const auto announce_camera_list = [&]() {
    std::vector<media::CameraDeviceInfo> devices;
    (void)camera.ListDevices(&devices);
    protocol::CameraList list{};
    list.allowed = camera.allowed();
    for (const media::CameraDeviceInfo& device : devices) {
      protocol::CameraDevice item{};
      item.camera_id = device.camera_id;
      item.name = device.name;
      for (const media::CameraFormatInfo& format : device.formats) {
        protocol::CameraFormat entry{};
        entry.width = format.width;
        entry.height = format.height;
        entry.max_fps = format.max_fps;
        item.formats.push_back(entry);
      }
      list.cameras.push_back(std::move(item));
    }
    (void)session.SendCameraList(list);
    std::printf("camera_list allowed=%d cameras=%u\n"
, camera.allowed() ? 1 : 0,
                static_cast<unsigned>(list.cameras.size()));
    std::fflush(stdout);
  };

  // 一条 audio_state 的**唯一**出口：协议回报、日志行、可见指示三件事必须同时发生。
  // 与 publish_camera_state 同构；多做的唯一一件事是把 ASC 填进 streaming 状态 ——
  // 主控端没有 ASC 就建不起 MediaCodec（Android 的 csd-0），而会话层不持有编码器，
  // 所以只能在这个"编码器已经存在"的出口补上。
  //
  // ★ 为什么要拆成两个：audio_start/stop 的响应由 PeerSession **在处理器返回后**统一发出，
  //   而"设备消失 / 编码器建不起来 / 发送失败"这几条只有我们自己知道、必须主动发。
  //   合成一个"记账 + 发送"的 lambda 会让每个请求在线上产生两条一模一样的 audio_state
  //   （实测：客户端收到 2 条 denied，用例红）。摄像头那一路今天就是这个形状，留待
  //   合并前统一处理（不在本任务范围内改它）。
  const auto report_audio_state = [&](protocol::AudioState state) {
    PrintAudioStateLine(state);
    log::Event audio_event("audio.state");
    audio_event.Role("host")
        .Text("state", std::string(protocol::AudioStreamStateName(state.state)))
        .Text("audio_id", state.audio_id)
        .Text("error_code", state.error_code);
    event_sink.Write(audio_event);
    if (state.state == protocol::AudioStreamState::Denied) {
      // 隐私审计行：未授权时的请求必须留下这一行（谁在什么时候要过麦克风）。
      std::printf("audio_denied audio_id=%s reason=%s\n", state.audio_id.c_str(),
                  state.message.c_str());
      std::fflush(stdout);
    }
    // 可见指示：与摄像头同一条纪律 —— 用户必须能从本机看到"麦克风正在被远端使用"。
    std::printf("audio_indicator state=%.*s user_visible=1\n",
                static_cast<int>(protocol::AudioStreamStateName(state.state).size()),
                protocol::AudioStreamStateName(state.state).data());
    std::fflush(stdout);
  };
  // 主动推送（不是对某条请求的响应）：记账 + 上线。
  const auto publish_audio_state = [&](protocol::AudioState state) {
    report_audio_state(state);
    (void)session.SendAudioState(state);
  };

  // 设备表：会话建立时推一次（未授权也推 —— allowed=false 与空表是两件事，主控端要能
  // 区分「这台机器没有麦克风」与「对方没允许打开麦克风」）。
  const auto announce_audio_list = [&]() {
    std::vector<media::AudioDeviceInfo> devices;
    (void)audio.ListDevices(&devices);
    protocol::AudioList list{};
    list.allowed = audio.allowed();
    for (const media::AudioDeviceInfo& device : devices) {
      protocol::AudioDevice item{};
      item.audio_id = device.audio_id;
      item.name = device.name;
      item.is_default = device.is_default;
      list.devices.push_back(std::move(item));
    }
    (void)session.SendAudioList(list);
    PrintAudioListLine(list);
  };

  // 多屏：主控端在会话中用 session.start(display_id) 请求换采集目标 —— 这是「观看目标」
  // 唯一的重定向入口。只切输入不切采集的话，点击会落到一块**画面里看不见**的屏上，
  // 用户看不到自己点到哪，比不切更糟。
  //
  // 失败必须回滚并如实回一条 session.error：CaptureBackend::Init 内部会先关掉上一套
  // 采集会话，吞掉失败等于把视频永久定格在最后一帧，而界面上看不出发生了什么。
  const auto switch_capture_display = [&](const protocol::Start& start) {
    const std::uint32_t requested = start.display_id;
    // 回一条 START，把本机屏表交给主控端（schema_rev 10）。主控端发 START 就是在问
    // 「你有哪些屏 / 我要这块」——屏表原先只在 signaling.register 上，直连的主控端
    // （桌面壳）结构上拿不到。空表（单屏）不发，保持单屏主机的线上字节不变。
    if (!host_displays.empty()) {
      protocol::Start report{};
      report.session_id = start.session_id;
      // 光标通道回的那条 START 沿用**客户端自报**的会话标识：同一场会话里两条 START 用两个
      // id，客户端会以为这是另一条会话（TOFU/能力缓存都可能按 id 存）。
      cursor_session_id = start.session_id;
      report.role = protocol::Role::Host;
      report.profile = protocol::ProfileId::Office;
      report.display_id = capture_display_id;
      report.cursor_baked = capture != nullptr && capture->cursor_baked();
      report.displays = host_displays;
      if (IsOk(session.SendStart(report))) {
        // 证据行：主控端能不能给出选屏入口，取决于这一行有没有真的发出去。
        std::printf("displays_report count=%u\n", static_cast<unsigned>(host_displays.size()));
        std::fflush(stdout);
      } else {
        std::fprintf(stderr, "host: 屏表回报失败\n");
      }
    }
    if (requested == capture_display_id) {
      return;  // 同一块屏：不重建采集（每次重建都是一份完整捕获会话 + 关键帧）
    }
    if (capture == nullptr) {
      // 激励图 / 捕获已降级时没有可切换的对象。照实说，不假装切成功。
      std::fprintf(stderr, "host: 收到切屏请求 display_id=%u，但本端没有真实捕获，忽略\n",
                   static_cast<unsigned>(requested));
      return;
    }
    media::CaptureRequest request;
    request.display_id = requested;
    request.max_fps = config.video_fps;
    request.allow_cursor = !cursor_channel_active;
    request.preferred = capture->level();
    const Status switched = capture->Init(request);
    if (!IsOk(switched)) {
      media::CaptureRequest rollback;
      rollback.display_id = capture_display_id;
      rollback.max_fps = config.video_fps;
      rollback.allow_cursor = !cursor_channel_active;
      rollback.preferred = capture->level();
      const Status restored = capture->Init(rollback);
      std::fprintf(stderr, "host: 切屏到 display_id=%u 失败（%s），%s\n", static_cast<unsigned>(requested),
                   StatusName(switched), IsOk(restored) ? "已回到原目标" : "回滚失败，视频降级");
      if (!IsOk(restored)) {
        capture_degraded = true;
        video_done = true;
      }
      (void)session.SendError(protocol::ErrorCode::CaptureFailed,
                              "requested display_id is not available on this host", false);
      return;
    }
    capture_display_id = requested;
    std::printf("display_switch display_id=%u level=%s\n", static_cast<unsigned>(requested),
                CaptureLevelLabel(capture->level()));
    std::fflush(stdout);
    // 换屏后画面内容整体变了：不主动出 IDR，主控端要等下一个 GOP 才能看到新屏。
    if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
  };
  session.SetStartHandler(switch_capture_display);

  // ---- 摄像头消息接线（schema_rev 21）----
  session.SetCameraStartHandler(
      [&](const protocol::CameraStart& request, protocol::CameraState* response) {
        std::printf("camera_request camera_id=%s width=%u height=%u fps=%u kbps=%u allow=%d\n"
,
                    request.camera_id.c_str(), static_cast<unsigned>(request.width),
                    static_cast<unsigned>(request.height), static_cast<unsigned>(request.fps),
                    static_cast<unsigned>(request.kbps), config.allow_camera ? 1 : 0);
        std::fflush(stdout);
        *response = camera.Start(request);
        // 只记账，不发：响应由 PeerSession 在处理器返回后统一发出（发两次 = 线上两条同样的状态）。
        report_camera_state(*response);
        if (camera.streaming()) {
          // 每次起流都重建编码器：分辨率的参考链上一段已经不存在了，复用旧实例只会
          // 让客户端先花屏一段再自愈（而且 IDR 未必紧接着出现）。
          release_camera_encoder();
          (void)ensure_camera_encoder(camera.effective_width(), camera.effective_height());
          next_camera_us = clock.NowUs();
          camera_frame_index = 0;
          camera_tx_frames = 0;
          camera_tx_bytes = 0;
          camera_tx_keyframes = 0;
          camera_congested = false;
        }
      });
  session.SetCameraStopHandler(
      [&](const protocol::CameraStop& request, protocol::CameraState* response) {
        std::printf("camera_stop camera_id=%s detail=%s\n"
, request.camera_id.c_str(),
                    request.detail.c_str());
        std::fflush(stdout);
        *response = camera.Stop(request.detail);
        release_camera_encoder();
        next_camera_us = 0;
        report_camera_state(*response);
      });

  // ---- 麦克风消息接线（schema_rev 24）----
  session.SetAudioStartHandler(
      [&](const protocol::AudioStart& request, protocol::AudioState* response) {
        std::printf("audio_request audio_id=%s kbps=%u allow=%d\n", request.audio_id.c_str(),
                    static_cast<unsigned>(request.kbps), config.allow_audio ? 1 : 0);
        std::fflush(stdout);
        *response = audio.Start(request);
        if (audio.streaming()) {
          // 每次起流都重建 AAC 编码器：码率/采样率是这一段会话的属性，复用上一段的实例
          // 会让客户端先收到几条与它手里的 ASC 不一致的帧。
          release_audio_encoder();
          if (!ensure_audio_encoder()) {
            (void)audio.Stop("audio encoder unavailable");
            response->state = protocol::AudioStreamState::Error;
            response->error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::CaptureFailed));
            response->message = "this build has no AAC encoder";
          } else {
            audio_frame_index = 0;
            audio_tx_frames = 0;
            audio_tx_bytes = 0;
            audio_send_failures = 0;
            audio_dropped_frames = 0;
            audio_have_first_pts = false;
            audio_agc.Reset();
            // ASC 必须随这条 streaming 状态一起到客户端（MediaCodec 的 csd-0），
            // 而发送在 PeerSession 那一侧、处理器返回之后 —— 所以在这里填好。
            if (audio_encoder.encoder != nullptr) {
              (void)audio_encoder.encoder->AudioSpecificConfig(&response->asc);
            }
          }
        }
        report_audio_state(*response);
      });
  session.SetAudioStopHandler(
      [&](const protocol::AudioStop& request, protocol::AudioState* response) {
        std::printf("audio_stop audio_id=%s detail=%s\n", request.audio_id.c_str(),
                    request.detail.c_str());
        std::fflush(stdout);
        *response = audio.Stop(request.detail);
        release_audio_encoder();
        report_audio_state(*response);
      });

  // 被控端外放静音（schema_rev 29，COL-255）：协议 → 平台后端 → 回包 的翻译。
  //
  // 三条纪律：
  //   1. 回包里的 muted 是**回读到的真实状态**（ApplyHostMute 负责回读），不是回显请求；
  //      回显会让「界面上已静音、房间里还在响」永远绿。
  //   2. 每个动作一行 host_audio 日志（含平台原始码）：用户说"点了没反应"时，日志必须能
  //      直接回答是没收到、还是平台拒绝了。
  //   3. 没有后端不是失败而是**不支持**：Linux 本版就是这条路径，主控端据此显示
  //      「被控端不支持」而不是让用户一直点。
  session.SetHostAudioHandler(
      [&config](const protocol::HostAudio& request, protocol::HostAudioState* state) {
        std::uint32_t os_error = 0;
        *state = session::ApplyHostMute(config.host_mute, request, &os_error);
        session::PrintHostMuteLine(*state, os_error);
        if (!state->ok && state->error_code == protocol::ErrorCodeName(protocol::ErrorCode::HostAudioFailed)) {
          // 额外一行 stderr：失败与"不支持"必须能从日志里分开，否则运维会把一次设备切换
          // 当成"这台机器永远不支持静音"。
          std::fprintf(stderr, "host_audio failed os_error=%u\n",
                       static_cast<unsigned>(os_error));
        }
      });

  // 把 pipeline 统计推给主控端（Q1：注入失败可观测）。
  //
  // 为什么必须推而不是等主控端查：注入失败是**事件**不是状态。用户点了一下、系统
  // 因 UIPI 静默丢弃，这一刻就过去了；等用户觉得「没反应」再去查，已经错过现场。
  //
  // 为什么不再每条输入都推：Android 拖动 60–120 事件/秒，统计和视频帧挤同一条 TCP，
  // 每条推一次等于把一份 60–120 条/秒的 JSON 压在控制通道上。节奏交给
  // input::InputStatsThrottle（1s 或 20 条，rejected 类事件例外立刻推），
  // 理由写在那份头文件里。
  input::InputStatsThrottle stats_throttle;
  const auto push_input_stats = [&pipeline, &channel, &clock, &stats_throttle]() {
    const input::InputStats& local = pipeline.stats();
    protocol::InputStats message{};
    message.applied = local.applied;
    message.dropped_stale = local.dropped_stale;
    message.rejected = local.rejected;
    message.delivery_errors = local.delivery_errors;
    message.text_applied = local.text_applied;
    message.text_rejected = local.text_rejected;
    message.release_all_count = local.release_all_count;
    const std::string encoded = protocol::EncodeInputStats(message);
    // 推送失败不改变会话结果：这是诊断通道，断了不该把正常会话判成失败。
    // 但也不静默——留一行 stderr，避免「UI 一直不更新」变成无从下手的问题。
    const Status sent = channel->SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
    if (!IsOk(sent)) {
      std::fprintf(stderr, "host: input_stats 推送失败（%s）\n", StatusName(sent));
      return;  // 没发出去就不算推过：下一拍/收尾会重试
    }
    stats_throttle.MarkPushed(local, NowMs(clock));
  };
  // 每条输入/文本处理完调一次；是否真发由节流器决定（rejected 变化必发）。
  const auto maybe_push_input_stats = [&pipeline, &clock, &stats_throttle, &push_input_stats]() {
    if (stats_throttle.ShouldPushNow(pipeline.stats(), NowMs(clock))) {
      push_input_stats();
    }
  };
  // 会话收尾：终值补一条。通道已关就没什么可补的，也不必留一行假错误。
  const auto flush_input_stats = [&pipeline, &channel, &stats_throttle, &push_input_stats]() {
    if (channel->state() != transport::ChannelState::Open) {
      return;
    }
    if (stats_throttle.NeedsFinalPush(pipeline.stats())) {
      push_input_stats();
    }
  };
  // 收尾只走这一个入口：终值既进日志（给人看）也推给主控端（给界面看）。
  // 分成两句写迟早会漏一边——「日志里有、界面上没有」正是 Q1 要消灭的形态。
  const auto finish_input_stats = [&print_input_stats, &flush_input_stats]() {
    print_input_stats();
    flush_input_stats();
  };

  // schema_rev 7（Q2）：每 16 条输入回一条 input_ack，主控端据此测往返延迟。
  //
  // 为什么采样而不是每条都回：Android 拖动 60–120 事件/秒，每条回一次等于给控制通道
  // 再压一份同频 JSON；而延迟是给人看的指标，1/16 采样（拖动时仍有 4–8 条/秒）足够。
  // 为什么回显主控端的 seq 而不是这里的时间戳：两端单调时钟不同源，时间戳相减得到的是
  // 「时钟差 + 延迟」。回 seq 让主控端用自己记录的发送时刻做差，才是真往返。
  constexpr std::uint32_t kAckSample = 16;
  std::uint32_t ack_counter = 0;
  const auto maybe_send_input_ack = [&](const protocol::Input& input) {
    if (++ack_counter % kAckSample != 0) {
      return;
    }
    protocol::InputAck ack{};
    ack.seq = input.seq;
    ack.host_recv_us = clock.NowUs();
    const std::string encoded = protocol::EncodeInputAck(ack);
    // 与 input_stats 同一条纪律：诊断通道发不出去不改会话结果，但留一行 stderr，
    // 免得「延迟一直不显示」变成无从下手的问题。
    const Status sent = channel->SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
    if (!IsOk(sent)) {
      std::fprintf(stderr, "host: input_ack 发送失败（%s）\n", StatusName(sent));
    }
  };

  // keyframe_request（id=7）落到编码器：这是「组帧器判定要重同步」与「MFT 真的出 IDR」
  // 之间唯一的一跳。没有这一跳，线上消息收得再对，画面也不会恢复。
  //
  // `stream_id` 必须原样分派（NYCD-256）：桌面与摄像头是两个编码器、两条独立的参考链，
  // 给桌面流要的那颗 IDR **到不了**摄像头那块解码器。改前这条请求一概落到桌面编码器，
  // 于是「主控端为摄像头要 IDR」的结果是桌面白吃一颗大包、摄像头照旧冻着 —— 而这条请求
  // 正是主控端手上唯一那个能恢复的出口。
  session.SetKeyframeRequestHandler([&](const protocol::KeyframeRequest& request) {
    const std::string reason(protocol::KeyframeReasonName(request.reason));
    // Recovery = 对端明确说"我没有参考帧"（新建/重置过的解码器）：这种情况下按帧数退避
    // 只会闩死（COL-264，锁屏销毁 Surface 之后新解码器永远等不到 IDR）。这条判据两路同源。
    const bool needs_reference = request.reason == protocol::KeyframeReason::Recovery;
    if (request.stream_id == kCameraStreamId) {
      return request_camera_idr_gated(reason, request.frame_id, needs_reference);
    }
    if (video_encoder.encoder == nullptr) {
      // 没有编码器 = 本端不产生视频，请求无处落地。如实说 NotSupported，不假装 Ok。
      std::printf("keyframe_force reason=%s frame_id=%u encoder=none\n", reason.c_str(),
                  request.frame_id);
      std::fflush(stdout);
      return Status::NotSupported;
    }
    // 闸门的判据与日志都在 request_idr_gated 里（pump_video 之前），这里只负责取名。
    return request_idr_gated(reason, request.frame_id, /*bypass_gate=*/false, needs_reference);
  });

  // 可视区（schema_rev 22）：主控端发来的几何先落到状态里，真正的重配发生在下一拍
  // pump_video —— 那里才有当前采集帧的宽高（裁剪矩形必须按**真实的**源帧算）。
  // 会话层不认识编码器，所以这里只存不下决定。
  session.SetViewportHandler([&](const protocol::Viewport& viewport) {
    viewport_received = true;
    viewport_pending = true;
    viewport_rect.left = viewport.left;
    viewport_rect.top = viewport.top;
    viewport_rect.width = viewport.width;
    viewport_rect.height = viewport.height;
    viewport_device_width = viewport.device_px_width;
    viewport_device_height = viewport.device_px_height;
    viewport_client_scale = static_cast<double>(viewport.scale);
    viewport_seq = viewport.seq;
    viewport_request_us = clock.NowUs();
    // 主控端上报的可视区像素宽度就是这一轮「最多发多宽」，它取代 --max-width 的静态上限
    // （即 ToDesk 那条「传输分辨率跟随控制端窗口」）。裁剪开启之后这个上限仍然生效，
    // 只是作用在**输出**上：带宽不足只降输出，裁剪窗口不动。
    // 可视区只改**上限**，不改当前档位（2026-12-09 NYCD-200）：旧实现每次上报都
    // `RestoreResolution()` 直接跳回最高档，于是「拥塞降一档」与「上报拉回最高档」两套策略
    // 在同一秒里各拉一次 —— 现场一分钟内 1920<->1280<->960<->1920 切了一百多次，每次都要
    // 重配编码器 + 请求 IDR，画面与指针一起抖。现在升/降档只由自适应那一个决策器做，
    // 这里的上限变化只在**真的改了输出宽度**时留一行日志。
    if (viewport.device_px_width > 0) {
      const std::uint32_t previous_width = active_scale.max_width;
      adaptive.SetMaxWidth(viewport.device_px_width);
      active_scale.max_width = adaptive.target().width;
      if (active_scale.max_width != previous_width) {
        std::printf("adaptive step=resolution from=%u to=%u reason=viewport_cap target_kbps=%u "
                    "target_fps=%u target_width=%u measured_kbps=%u\n",
                    static_cast<unsigned>(previous_width),
                    static_cast<unsigned>(active_scale.max_width),
                    static_cast<unsigned>(adaptive.target().kbps),
                    static_cast<unsigned>(adaptive.target().fps),
                    static_cast<unsigned>(adaptive.target().width),
                    static_cast<unsigned>(adaptive.measured_kbps()));
        std::fflush(stdout);
      }
    }
  });

  // 拥塞自适应（schema_rev 18）：接收端每秒一次 video_feedback，落到控制器上。
  // 第一条反馈到达 = congestion_control 真的启用；老客户端永远不发这条，于是这里一次
  // 都不会进，目标也永远停在上限上 —— 这就是"老客户端逐字节一致"的落地点。
  session.SetVideoFeedbackHandler([&](const protocol::VideoFeedback& feedback) {
    if (!congestion_reported) {
      congestion_reported = true;
      std::printf("congestion_control=on\n");
      std::fflush(stdout);
    }
    // 静止跳帧期间的样本**不能**当链路测量（Captain 2026-11-30 语义 1）：静止桌面上
    // 每秒只有 1 帧心跳，实测 40 kbps 是**我们主动少发**的结果，不是链路给不出带宽。
    // 喂进去会让控制器把好链路一路按到地板（30→15→10fps→540 宽），恢复时再慢慢爬 ——
    // 用户看到的是"什么都没动，画面却越来越糊"。判据用"这一秒有没有被我们跳过帧"，
    // 不用"实测低"，因为实测低本身正是要排除的那个假象。
    last_rx_frames = feedback.recv_frames;
    // 累计值：判据要的是「从会话开始到现在一帧都没有」，而不是「这一秒收了 0 帧」
    // （静止桌面上后者完全正常）。饱和加法：长稳会话里它只用于 == 0 的比较。
    if (peer_recv_frames_total <= 0xFFFFFFFFFFFFull) {
      peer_recv_frames_total += feedback.recv_frames;
    }
    last_rx_partial_drops = feedback.partial_frame_drops;
    last_rx_idle_ms = feedback.idle_ms;
    last_rx_rtt_ms = feedback.rtt_ms;
    last_rx_lost = feedback.lost_frames;
    last_rx_late_dropped = feedback.late_dropped;
    last_rx_superseded = feedback.superseded;
    media::FeedbackGateInput gate_input{};
    gate_input.static_active = static_active;
    gate_input.content_static = content_static;
    gate_input.skipped_in_window = video_skipped_frames - feedback_skipped_mark;
    gate_input.submitted_in_window = video_tx_frames - feedback_tx_mark;
    gate_input.lost_frames = feedback.lost_frames;
    // 发送侧的证据：本拍**在途视频**折成链路时间是多少毫秒（视频道积压字节 / 实测速率）。
    // 用状态量而不是"这一秒丢了几帧"：丢帧速率会被链路拖住的抓帧能力压下去（见
    // feedback_gate.hpp 头注释 2026-12-04 那段）。
    gate_input.video_backlog_ms = VideoBacklogMs(send_queue.stats().video.queued_bytes, feedback_link_kbps);
    // 本窗口里发送被阻塞的累计毫秒。**不进 feedback_gate**：2026-12-04 实测限速到
    // 400 kbps 时它为 12.7 s/30 s（阻塞是真的，但它是"一帧写多久"，不是"我们有没有把
    // 东西丢掉"）。它留在这里是诊断：报告里「哪一段被堵」那条结论就是它给的。
    const std::uint64_t blocked_delta_us =
        tx_blocked_us >= feedback_blocked_mark ? tx_blocked_us - feedback_blocked_mark : 0;
    const unsigned long long blocked_ms = blocked_delta_us / 1000ull;
    gate_input.idle_ms = feedback.idle_ms;
    feedback_blocked_mark = tx_blocked_us;
    // 反馈样本的**到达处理时刻**（墙钟）：三列时刻表的第三列。每一条都打，不去重 ——
    // 去重之后就数不出"这一秒到底到了几个样本"，而那个数正是 NYCD-128 §3.4 的判断依据。
    const transport::ChannelStats fb_channel = channel->stats();
    std::printf(
        "fb_rx wall_us=%llu n=%llu interval_ms=%u recv_bytes=%llu recv_frames=%u lost=%u "
        "idle_ms=%u submitted=%llu backlog_ms=%llu txbuf=%llu rx_queue=%llu tx_blocked_us=%llu "
        "flush_max_us=%llu stall_ms=%llu\n",
        static_cast<unsigned long long>(WallUs()),
        static_cast<unsigned long long>(feedback_samples_received),
        static_cast<unsigned>(feedback.interval_ms),
        static_cast<unsigned long long>(feedback.recv_bytes),
        static_cast<unsigned>(feedback.recv_frames),
        static_cast<unsigned>(feedback.lost_frames),
        static_cast<unsigned>(feedback.idle_ms),
        static_cast<unsigned long long>(gate_input.submitted_in_window),
        static_cast<unsigned long long>(gate_input.video_backlog_ms),
        static_cast<unsigned long long>(fb_channel.send_queue_bytes),
        static_cast<unsigned long long>(fb_channel.rx_queue_messages),
        static_cast<unsigned long long>(fb_channel.tx_blocked_us),
        static_cast<unsigned long long>(fb_channel.tx_blocked_max_us),
        static_cast<unsigned long long>(fb_channel.tx_stall_ms));
    std::fflush(stdout);
    ++feedback_samples_received;
    const media::FeedbackGateResult gate = media::GateFeedback(gate_input);
    if (gate.ignore) {
      if (!feedback_skip_reported) {
        feedback_skip_reported = true;
        std::printf("adaptive sample_ignored reason=%s skipped=%llu submitted=%llu "
                    "lost=%u backlog_ms=%u blocked_ms=%u sends_fail=%llu recv_kbps=%llu\n",
                    gate.reason, static_cast<unsigned long long>(video_skipped_frames),
                    static_cast<unsigned long long>(gate_input.submitted_in_window),
                    static_cast<unsigned>(feedback.lost_frames),
                    static_cast<unsigned>(gate_input.video_backlog_ms),
                    static_cast<unsigned>(blocked_ms),
                    static_cast<unsigned long long>(video_send_failures),
                    static_cast<unsigned long long>(
                        feedback.interval_ms == 0
                            ? 0
                            : feedback.recv_bytes * 8ull / feedback.interval_ms));
        std::fflush(stdout);
      }
      return;
    }
    feedback_skip_reported = false;
    // 被接受的样本才推进"上一拍发到哪一帧"的水位。**忽略的样本不推**：链路把会话循环堵住时，
    // 两个样本会挤在同一拍里被读到，第二个的差分恒为 0，于是被判成 rx_idle 丢掉 ——
    // 实测 29 个样本里有 2 个是这么没的，而它们的"本窗口发了 N 帧"其实是同一个事实。
    // 把水位留给下一个被接受的样本，它就看得到真实的 N。
    feedback_skipped_mark = video_skipped_frames;
    feedback_tx_mark = video_tx_frames;
    if (feedback.interval_ms > 0 && feedback.recv_bytes > 0) {
      const std::uint64_t kbps = feedback.recv_bytes * 8000ull / feedback.interval_ms;
      feedback_link_kbps = static_cast<std::uint32_t>(kbps > 0xFFFFFFFFull ? 0xFFFFFFFFull : kbps);
    }
    const std::uint32_t lost = gate.evidence;
    if (!adaptive.OnFeedback(feedback.recv_bytes, feedback.interval_ms, feedback.recv_frames,
                             lost, feedback.rtt_ms, clock.NowUs() / 1000ull)) {
      return;
    }
    apply_adaptive();
  });

  // 会话控制（schema_rev 12）：锁屏与隐私遮罩。
  //
  // 为什么这两条落在 runner 而不是 PeerSession：PeerSession 只负责「这条消息归谁」，
  // 平台后端与证据日志属于会话层。两边各自不知道自己不该知道的事，判断点就只有一处。
  //
  // 锁屏的证据日志刻意在**调用前后各一行**（requested / ok|failed err=）：
  // 「点了没反应」时，用户能给的只有一句话，日志必须能直接回答是没收到、还是系统拒绝了、
  // 还是被拒绝在别处（err= 就是 GetLastError 的原文）。
  session.SetLockScreenHandler(
      [&config, auto_unlock_policy](const protocol::LockScreen& request,
                                    protocol::LockScreenAck* ack) {
        std::printf("session_lock requested seq=%u\n", request.seq);
        std::fflush(stdout);
        std::uint32_t os_error = 0;
        const Status locked = config.session_control != nullptr
                                  ? config.session_control->LockScreen(&os_error)
                                  : Status::NotSupported;
        ack->ok = IsOk(locked);
        ack->lock_error = os_error;
        if (IsOk(locked)) {
          std::printf("session_lock ok seq=%u\n", request.seq);
          // 这一轮锁屏是主控端点出来的：自动解锁（如果开着）不许立刻把它撤销，
          // 否则功能 3 与功能 2 互相打架，用户看到的是「点了锁屏又自己开了」。
          auto_unlock_policy->SuppressNextLock();
        } else {
          ack->error_code = config.session_control == nullptr
                                ? std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported))
                                : std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
          ack->message = config.session_control == nullptr
                             ? "this host has no session-control backend"
                             : "LockWorkStation failed on this host";
          std::printf("session_lock failed err=%u status=%s\n", static_cast<unsigned>(os_error),
                      StatusName(locked));
        }
        std::fflush(stdout);
      });

  // 隐私遮罩：状态机在 common（session_control.cpp），这里只做「协议 -> 状态机 -> ack」
  // 的翻译，并把结果打进日志。capture_excluded=0 是**降级**（远端也会看到黑屏），
  // 这一行是事后判断「那次隐私屏到底有没有用」的唯一证据。
  PrivacyScreenControl privacy_control(config.session_control);
  session.SetPrivacyScreenHandler(
      [&config, &privacy_control](const protocol::PrivacyScreen& request,
                                  protocol::PrivacyScreenAck* ack) {
        const PrivacyScreenControl::Update update = privacy_control.Set(request.enabled);
        ack->ok = update.ok;
        ack->enabled = update.enabled;
        ack->capture_excluded = update.capture_excluded;
        if (!update.ok) {
          ack->error_code = config.session_control == nullptr
                                ? std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported))
                                : std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
          ack->message = config.session_control == nullptr
                             ? "this host has no session-control backend"
                             : "privacy screen could not be applied";
        }
        std::printf(
            "privacy_screen requested enabled=%d ok=%d applied=%d capture_excluded=%d outcome=%s err=%u\n",
            request.enabled ? 1 : 0, update.ok ? 1 : 0, update.enabled ? 1 : 0,
            update.capture_excluded ? 1 : 0, PrivacyScreenOutcomeName(update.outcome),
            static_cast<unsigned>(update.os_error));
        std::fflush(stdout);
      });

  // 远程解锁（schema_rev 14）：协议 -> 平台后端 -> ack 的翻译。
  //
  // 三条纪律写在这里，因为这三条都在本函数里才成立：
  //   1. 口令**不进日志、不进 ack.message**，本函数只打印 seq 与结论；
  //   2. 只有平台后端回 Unlocked 才 ack ok=true —— 助手进程「退出码 0」不等于会话真的开了，
  //      平台的判据是 WTSSessionInfoEx 的 SessionFlags，不看画面；
  //   3. 每一种失败回各自的错误码：混成一个，用户就会去重试一个永远不会成功的口令，
  //      而 Windows 的账户锁定策略会把这种重试变成事故。
  // 异步：handler 跑在工作线程里，ack 由会话循环在下一拍发出。
  //
  // 为什么不能同步（2026-12-21 窗口 4 的 W3-host.log 实测）：同步 handler 把会话循环占了
  // 9.6 秒（`host_slow_tick dur_us=9611063`），期间不 Tick 也不读对端心跳，`peer_idle_ms`
  // 涨到 9185 —— 传输层按 heartbeat×miss=9s 判死对端，通道关闭，循环下一拍走
  // `release_all("通道关闭")` → `serve_session_end`，用户被踢回主页还要手动重连。
  // 失败要等满 9s、成功秒回，所以**只有失败路径会断**：失败重试是解锁场景的常态路径，
  // 把它放大成断连是错的。挪出循环之后，失败只是「这次没解开」，通道与画面都还在。
  session.SetAsyncUnlockHandler(
      [backend = config.session_control, auto_unlock_policy](
          const protocol::Unlock& request, session::PeerSession::UnlockCompletion done) {
    protocol::UnlockAck ack{};
    ack.ok = false;
    ack.action = protocol::ControlAction::Unlock;
    ack.seq = request.seq;
    std::printf("session_unlock requested seq=%u\n", request.seq);
    // 口令在每一跳只打长度：现场「手动打字能解锁、解锁按钮报密码错误」说明注入这条路上
    // 某一跳把字符串弄坏了（截断/编码转换），长度会先变。**绝不打印文，也不打可穷举的指纹。**
    LogUnlockHop(request);
    std::fflush(stdout);
    if (backend == nullptr) {
      ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      ack.message = "this host has no session-control backend";
      std::printf("session_unlock failed seq=%u reason=no_backend\n", request.seq);
      std::fflush(stdout);
      // 异步路径下 ack 只能由这里交回去：漏掉 done() 就是「主控端永远等不到回执」。
      done(ack);
      return;
    }
    std::string detail;
    const UnlockResult result = PerformUnlock(backend, request, &detail);
    ack.ok = result == UnlockResult::Unlocked;
    protocol::ErrorCode code = protocol::ErrorCode::UnlockFailed;
    switch (result) {
      case UnlockResult::Unlocked:
        break;
      case UnlockResult::WrongPassword:
        code = protocol::ErrorCode::UnlockWrongPassword;
        break;
      case UnlockResult::NotLocked:
        code = protocol::ErrorCode::UnlockNotLocked;
        break;
      case UnlockResult::Unavailable:
        code = protocol::ErrorCode::UnlockUnavailable;
        break;
      case UnlockResult::Disabled:
        code = protocol::ErrorCode::UnlockDisabled;
        break;
      case UnlockResult::Failed:
        code = protocol::ErrorCode::UnlockFailed;
        break;
      case UnlockResult::NotSupported:
        code = protocol::ErrorCode::CapabilityUnsupported;
        break;
      case UnlockResult::Busy:
        // 另一次解锁正在进行：带上平台层那句「请稍后重试」，让用户知道不是口令问题。
        code = protocol::ErrorCode::UnlockFailed;
        break;
    }
    if (!ack.ok) {
      ack.error_code = std::string(protocol::ErrorCodeName(code));
      // detail 是平台层给的原因原文（不含口令）。空时退化成错误码名，便于线上一眼认出。
      ack.message = detail.empty() ? std::string(protocol::ErrorCodeName(code)) : detail;
    }
    std::printf("session_unlock seq=%u result=%s ok=%d\n", request.seq, UnlockResultName(result),
                ack.ok ? 1 : 0);

    if (result == UnlockResult::Unlocked) {
      // 学习（功能 2）：**只有解锁成功**才把这次的口令加密存下来。失败那次不写 ——
      // 存一个错口令等于以后每次锁屏都去撞一次账户锁定策略。
      // 捕获点就是这里：口令是会话层收到的、即将交给注入路径的那份，不新增任何钩子。
      std::string learn_detail;
      bool learned_now = false;
      const Status learned =
          LearnAutoUnlockFromRequest(backend, request, &learn_detail, &learned_now);
      std::printf("session_unlock seq=%u auto_unlock_learn result=%s learned=%d detail=%s\n",
                  request.seq, IsOk(learned) ? "ok" : StatusName(learned), learned_now ? 1 : 0,
                  learn_detail.empty() ? "-" : learn_detail.c_str());
      if (learned_now) {
        // 新凭据落盘：上一份口令的连续失败不再属于任何东西。不归零的话，用户清掉旧口令、
        // 重新学会之后，下一次锁屏仍会被旧的失败数静默停手。
        auto_unlock_policy->OnLearned();
      }
    }
    done(ack);
    std::fflush(stdout);
  });

  // 开关族（schema_rev 14）：客户端设置页读的是**服务实查**的真值，不是宿主缓存。
  // 为什么连 set 也回真值：落盘可能失败、另一台主控端可能同时改过，回显入参就是撒谎。
  session.SetUnlockServiceHandler([&config](bool set, bool enabled,
                                     protocol::UnlockServiceState* state) {
    if (config.session_control == nullptr) {
      state->running = false;
      state->available = false;
      state->reason = "this host has no session-control backend";
      std::printf("session_unlock_service set=%d ok=0 reason=no_backend\n", set ? 1 : 0);
      std::fflush(stdout);
      return;
    }
    session::UnlockServiceState truth;
    if (set) {
      const Status applied = config.session_control->SetUnlockServiceEnabled(enabled, &truth);
      if (!IsOk(applied)) {
        state->running = truth.running;
        state->available = truth.available;
        state->reason = truth.reason.empty() ? std::string("unlock service rejected the change")
                                             : truth.reason;
        std::printf("session_unlock_service set=1 ok=0 status=%s\n", StatusName(applied));
        std::fflush(stdout);
        return;
      }
    } else {
      truth = config.session_control->QueryUnlockService();
    }
    state->running = truth.running;
    state->available = truth.available;
    state->reason = truth.reason;
    std::printf("session_unlock_service set=%d installed=%d running=%d available=%d\n",
                set ? 1 : 0, truth.installed ? 1 : 0, truth.running ? 1 : 0,
                truth.available ? 1 : 0);
    std::fflush(stdout);
  });

  // 遮罩绝不许留在用户屏幕上：进程退出、收到 Bye、链路断掉、跑满消息数，四条路径
  // 最后都从这里出去。用 RAII 而不是在四个 return 前各写一句 —— 那种写法漏一处就是
  // 一层擦不掉的黑窗口，而且只有用户看得见。
  struct PrivacyRevertOnExit {
    PrivacyScreenControl* control{nullptr};
    ~PrivacyRevertOnExit() {
      if (control != nullptr && control->active()) {
        control->Shutdown();
        std::printf("privacy_screen session_end reverted=1\n");
        std::fflush(stdout);
      }
    }
  } privacy_revert{&privacy_control};

  // 会话锁状态推送（schema_rev 13）：宿主说真话，客户端不猜。
  //
  // 为什么把「平台线程报变化」与「会话线程发消息」拆成两段：平台回调来自它自己的消息循环
  // 线程，在它上面直接发消息会跨线程动 channel（那是单线程对象，客户端与宿主都只有一条）。
  // 所以回调只落一个原子量，由会话主循环每拍取走 —— 与 input_stats 的节流推送同一条路。
  SessionLockMonitor lock_monitor(config.session_control);
  std::atomic<int> pending_lock_state{-1};
  std::uint32_t lock_state_seq = 0;
  // 共享助手看门狗的重试节奏（见主循环里那一段）。3s 起翻倍、30s 封顶。
  // 3s → 1s：真机日志里成功的那几次都在锁屏后 3–13 秒内完成，而 `service_busy` 一次退避
  // 3 秒就把重试推到窗口边上。1s 起、翻倍到 30s，13 秒内能试到 3 次（1+2+4），原来只有 1 次。
  constexpr std::uint64_t kLockShareRetryMinMs = 1000;
  constexpr std::uint64_t kLockShareRetryMaxMs = 30000;
  std::uint64_t lock_share_retry_ms = kLockShareRetryMinMs;
  std::uint64_t lock_share_retry_at_ms = 0;
  std::uint64_t lock_share_watchdog_log_ms = 0;
  // 解锁确认的时间戳（0 = 没有待确认的解锁）。见主循环里那一段的理由。
  std::uint64_t pending_unlock_ms = 0;
  const bool lock_watch = lock_monitor.Start(
      [&pending_lock_state](bool locked) { pending_lock_state.store(locked ? 1 : 0); });
  // source 一列必须在：通知与 500ms 轮询是两条时间线，出问题时先看这里，
  // 否则「状态推送迟到」只能靠猜是哪一种通道。
  std::printf("session_lock_watch watching=%d source=%s\n", lock_watch ? 1 : 0,
              !lock_watch ? "none"
                          : (config.session_control != nullptr && config.session_control->LockStateWatchPolls()
                                 ? "poll"
                                 : "notification"));
  std::fflush(stdout);

  std::uint32_t lock_share_state_seq = 0;
  publish_lock_share_state = [&](protocol::LockSharePhase phase, protocol::LockShareReason reason,
                                 std::string detail) {
    protocol::LockShareState message{};
    message.action = protocol::ControlAction::LockShareState;
    message.state = phase;
    message.reason = reason;
    message.seq = ++lock_share_state_seq;
    message.message = std::move(detail);
    const Status sent = session.SendLockShareState(message);
    std::printf("lock_share_state pushed state=%s reason=%s seq=%u sent=%s\n",
                std::string(protocol::LockSharePhaseName(message.state)).c_str(),
                std::string(protocol::LockShareReasonName(message.reason)).c_str(), message.seq,
                IsOk(sent) ? "ok" : StatusName(sent));
    std::fflush(stdout);
  };

  auto push_lock_state = [&](bool locked) {
    protocol::LockState message{};
    message.action = protocol::ControlAction::LockState;
    message.state =
        locked ? protocol::SessionLockState::Locked : protocol::SessionLockState::Unlocked;
    message.seq = ++lock_state_seq;
    const Status sent = session.SendLockState(message);
    std::printf("lock_state pushed state=%s seq=%u sent=%s\n",
                std::string(protocol::SessionLockStateName(message.state)).c_str(), message.seq,
                IsOk(sent) ? "ok" : StatusName(sent));
    std::fflush(stdout);
  };
  if (lock_watch && lock_monitor.known()) {
    // 会话一建立就先报当前状态：客户端据此决定「已锁屏 / 可控制」。
    // 拿不到 initial（known()==false）时**不发**：猜一个 false 会让客户端在真正锁着的
    // 被控端上显示「控制可用」，而那正是这条消息要消灭的那种谎。
    push_lock_state(lock_monitor.locked());
    pending_lock_state.store(-1);  // 初值已经发过，别在下一拍重复
    if (lock_monitor.locked()) {
      // 连上时被控端已经锁着：先把输入钉死在「拒绝本地」这一态，再尝试起共享。
      // 顺序不能反——起共享失败（服务没装/没有会话）时若没先锁上，口令会落到本机后端。
      input_router.SetLocked(true, nullptr);
      // **共享先起，自动解锁后跑。**
      //
      // 2026-12-23 对齐全部首帧，0 例外：`幕布已掀 ok=1 desktop=Default`（共享助手在
      // 幕布态掀一下 → 系统自己切 Winlogon）→ 首帧 `luma=15.9`，18/18 成功；
      // 而解锁助手自己 `SwitchDesktop(Winlogon)`（`switched=1`）→ 之后整段锁屏会话
      // 一路纯黑、不可逆。所以必须先让共享助手把幕布掀开，解锁助手才有一个能渲染的桌面。
      start_lock_screen_share();
      auto_unlock_on_locked("session_start");
    }
  }

  // CONFIG（id=5）能力判定（F31 的消费侧，也是 CAPABILITY_UNSUPPORTED 的生产产出点）：
  // 判据是「平台 QueryCaps 的真值 vs 请求」，会话层只负责把结果翻译成错误码。
  session.SetConfigHandler([&config](const protocol::Config& requested) {
    if (!config.encoder_caps_known) {
      return Status::NotSupported;
    }
    return media::ValidateConfigAgainstCaps(config.encoder_caps, requested);
  });

  Status echo_status = Status::Ok;
  session.SetInputHandler([&](const protocol::Input& input, const std::string& /*direction*/) {
    if (config.echo_input) {
      // 解码后再编码打印：与线上 Input 字段一一对应，不含配对码/密钥等敏感信息。
      // at_us 追加在行尾而不是行首：既有 E2E 脚本按 `input_rx ` 前缀计数/筛选，插在
      // JSON 前面会让它们一条都匹配不到。fflush 是必须的：重定向到文件时若不刷，
      // 只有进程正常退出才落盘，联调时「输入已经进来了但日志里看不见」。
      const std::string encoded = protocol::EncodeInput(input);
      std::printf("input_rx %s at_us=%llu\n", encoded.c_str(),
                  static_cast<unsigned long long>(WallClockUs()));
      std::fflush(stdout);
    }
    // 合成光标源（只服务 --cursor-synthetic，见 synthetic_cursor.hpp）：把这条输入的位置
    // 当成本机指针位置。真实指针的移动需要注入，而测试禁止注入 —— 这一句是验收链路上
    // 唯一的替身，其余（归一化、形状、单槽、客户端合成）全是生产代码。
    if (auto* synthetic = dynamic_cast<SyntheticCursorSource*>(config.cursor_source)) {
      if (input.kind == protocol::InputKind::MouseMove) {
        synthetic->SetPositionNorm(input.x_norm, input.y_norm);
      }
    }
    const Status applied = pipeline.Apply(input);
    if (!IsOk(applied)) {
      std::fprintf(stderr, "host: 输入被策略层拒绝（%s）\n", StatusName(applied));
    }
    // 宿主没有渲染帧循环，按消息处理节奏 Flush 最接近「每条输入尽快生效」。
    const Status flushed = pipeline.Flush();
    if (!IsOk(flushed)) {
      std::fprintf(stderr, "host: 移动下发失败（%s）\n", StatusName(flushed));
    }
    // 每条输入处理完过一遍节流器：rejected/delivery_errors 一变就立刻推
    // （UIPI 拒绝、非法扫描码必须在这一刻就让主控端知道），其余计数按窗口走。
    maybe_push_input_stats();
    maybe_send_input_ack(input);
    if (config.echo) {
      // 解码后再编码：这一来一回就是 P1-3 要验的"协议闭环"。
      const std::string encoded = protocol::EncodeInput(input);
      const Status sent = channel->SendMessage(MakeSpan(
          reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
      if (!IsOk(sent)) {
        std::fprintf(stderr, "host: 回声失败（%s）\n", StatusName(sent));
        echo_status = sent;
      }
    }
    ++handled;
    return Status::Ok;
  });

  session.SetTextHandler([&](const protocol::Text& text, const std::string& /*direction*/) {
    if (config.echo_input) {
      // 与 input_rx 同风格打印，便于 E2E 断言「文本真的到了 host」。
      // 只打印长度与 seq，不打印内容原文——文本可能含用户输入的敏感信息，
      // 落进日志就是泄漏（与 secret 门禁的意图一致）。
      std::printf("text_rx seq=%u len=%zu replace_len=%u\n", text.seq, text.text.size(),
                  text.replace_len);
    }
    const Status applied = pipeline.ApplyText(text);
    if (!IsOk(applied)) {
      std::fprintf(stderr, "host: 文本注入被拒绝（%s）\n", StatusName(applied));
    }
    const Status flushed = pipeline.Flush();
    if (!IsOk(flushed)) {
      std::fprintf(stderr, "host: 文本后移动下发失败（%s）\n", StatusName(flushed));
    }
    // 文本通道的 text_applied / text_rejected 也要让主控端看到：
    // 「平台不支持文本注入」在 UI 上表现为「中文打不进去」，没有这条推送就只能
    // 去翻 host 日志才知道是 NotSupported 而不是编码问题。
    maybe_push_input_stats();
    ++handled;
    return Status::Ok;
  });

  session.SetReleaseHandler([&](const ReleaseEvent& event) {
    // 只有「会话真的结束了」才动注入状态，而那一步在**每条会话出口**上各做一次（见主循环
    // 的 Bye / 通道关闭 / 外部停 / 跑满四条出口）；这里只负责把「哪一类事件」说清楚。
    //
    // SilentTimeout 绝不在这里放键（2026-12-03，审查 1.1）：它说的是"这个方向 3 秒没收到
    // 字节"（防半开 socket），而此刻用户可能正按着左键拖窗口。把链路活性接到注入状态上，
    // 用户看到的是"拖到一半掉下来"。要"失联就放键"就得另立判据（"持续无流量 **且** 有按住物"），
    // 不能复用这 3 秒。
    if (event.cause == ReleaseCause::SilentTimeout) {
      std::fprintf(stderr, "host: 方向 %s 静默超时（不放键：链路活性不等于会话结束）\n",
                   event.direction.c_str());
    }
  });

  // session.error（id=10）：**可继续**的错误在这里只上报，不结束会话（NYCD-87）。
  // 致命错误由会话层先回调、再按 PeerError 结束 —— 两件事分开，日志里才看得出
  // 「对端报了错」与「会话因此结束」是同一条还是两条。
  session.SetErrorHandler([&event_sink](const protocol::Error& error) {
    ReportPeerError(event_sink, "host", error);
  });

  // 自适应目标的回报节拍（schema_rev 18）：1s 一次，且**只在自适应真的启用后**才发。
  // 固定码率的老客户端场景线上一字节都不多，与 rev 17 完全一致。
  std::uint64_t last_stats_push_ms = 0;
  // 会话开始时的三级诊断（一次）：静止场景可能整场没有一次自适应变化，这几行是唯一的依据。
  {
    const media::AdaptiveTarget& t = adaptive.target();
    std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                            "bitrate_kbps", config.video_bitrate_kbps, t.kbps, -1, nullptr})
                            .c_str());
    std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                            "fps", config.video_fps, t.fps, -1, nullptr})
                            .c_str());
    std::printf("%s\n",
                media::FormatParamTrace(media::ParamTrace{
                    "max_width",
                    config.scale.max_width == 0 ? source_width : config.scale.max_width,
                    t.width == 0 ? source_width : t.width, -1, nullptr})
                    .c_str());
    // 静止心跳不再是"每秒一帧"：现在是 0（完全不发媒体帧，活性交给会话层），
    // 三级诊断照实说这件事，省得下一个人看日志时以为参数丢了。
    std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                            "static_media_heartbeat_fps", 0, 0, -1, nullptr})
                            .c_str());
    std::fflush(stdout);
  }
  std::uint64_t qos_last_push_ms = 0;
  std::uint64_t qos_last_capture = 0;
  std::uint64_t qos_last_submit = 0;
  std::uint64_t qos_last_bytes = 0;

  // 摄像头编码包 → 线上（stream_id=1）。发送失败按「先丢帧、再降帧率、最后降分辨率」
  // 处理，并且**只动摄像头这一路**的编码器与节奏 —— 桌面的码率/帧率不在这里被碰。
  const auto drain_camera_encoded = [&]() {
    if (camera_encoder.encoder == nullptr) {
      return;
    }
    for (;;) {
      media::EncodedPacket packet{};
      const Status taken = camera_encoder.encoder->TakePacket(&packet);
      if (taken == Status::NotFound) {
        break;
      }
      if (!IsOk(taken)) {
        release_camera_encoder();
        break;
      }
      // 摄像头走自己的道（SendClass::Camera）：与桌面同一条道时，桌面那一路的积压会
      // 让摄像头的每一片都在 SendFront 上撞 Busy（实测 15 fps 下 0 帧发出）。
      media::EncodedPacket wire{};
      wire.data = packet.data;
      wire.size = packet.size;
      wire.pts_us = packet.pts_us;
      // ★ 关键帧位必须跟着帧走。2026-12-09 实测：漏掉这一行之后，摄像头每一片在线上都是
      // 「delta」，而主控端的 KeyframeGate 只从 IDR 起解 —— 帧到得整整齐齐、装配计数一路涨
      // （assembled_frames=1764），解码器却一个输出都不给，界面上是「已开、等待画面」，
      // 日志里**没有一行错误**。这条字段是「能不能出画面」的唯一开关，不是可选的元数据。
      wire.keyframe = packet.keyframe;
      const Status sent = media::SendMediaPacket(
          send_queue, transport::SendClass::Camera, protocol::MediaKind::Video, wire,
          packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
          /*display_id=*/0, kCameraStreamId, /*duration_ms=*/0);
      if (!IsOk(sent)) {
        ++camera_send_failures;
        const CameraAdjustment adjustment = camera.NoteCongestion();
        camera_congested = true;
        if (adjustment == CameraAdjustment::ResolutionChanged) {
          release_camera_encoder();
          (void)ensure_camera_encoder(camera.effective_width(), camera.effective_height());
        } else if (camera_encoder.encoder != nullptr) {
          camera_encoder_config.fps = camera.effective_fps();
          (void)camera_encoder.encoder->Configure(camera_encoder_config);
        }
        protocol::CameraState state{};
        state.state = protocol::CameraStreamState::Streaming;
        state.camera_id = camera.active_camera_id();
        state.width = camera.effective_width();
        state.height = camera.effective_height();
        state.fps = camera.effective_fps();
        state.kbps = camera.effective_kbps();
        publish_camera_state(state);
        const char* step = adjustment == CameraAdjustment::ResolutionChanged ? "resolution"
                           : adjustment == CameraAdjustment::FpsChanged        ? "fps"
                                                                               : "none";
        std::printf("camera_adapt step=%s reason=send_backpressure fps=%u width=%u height=%u\n",
                    step, static_cast<unsigned>(camera.effective_fps()),
                    static_cast<unsigned>(camera.effective_width()),
                    static_cast<unsigned>(camera.effective_height()));
        std::fflush(stdout);
        continue;
      }
      if (camera_congested) {
        camera_congested = false;
        if (camera.NoteRecovered() == CameraAdjustment::FpsChanged &&
            camera_encoder.encoder != nullptr) {
          camera_encoder_config.fps = camera.effective_fps();
          (void)camera_encoder.encoder->Configure(camera_encoder_config);
        }
        std::printf("camera_recover fps=%u\n", static_cast<unsigned>(camera.effective_fps()));
        std::fflush(stdout);
      }
      ++camera_tx_frames;
      camera_tx_bytes += packet.size;
      if (packet.keyframe) {
        ++camera_tx_keyframes;
        // 与桌面那条同一口径：账记在**真的交出去**的那一帧上（请求只是意图）。
        camera_idr_tx_frame = camera_tx_frames;
        if (camera_forced_keyframe_pending) {
          camera_forced_keyframe_pending = false;
          std::printf("camera_keyframe_idr stream=%u frame_id=%u forced=1\n",
                      static_cast<unsigned>(kCameraStreamId), packet.frame_id);
          std::fflush(stdout);
        }
      }
    }
  };

  const auto pump_camera = [&]() {
    // 摄像头按**自己的节拍**取帧，不再看桌面这一拍有没有帧。
    //
    // 老规则是"桌面这一拍有帧 → 摄像头这一拍不动"，实机上后果是：桌面有动作时（正是用户
    // 最需要摄像头的时候）每一拍都有桌面帧，于是 camera 一拍都不跑；桌面静止一两秒后才
    // 偶尔跑一次，用户看到的是"摄像头已打开、画面偶尔跳一下"。桌面优先应该体现在**发送
    // 队列的优先级**上（Camera 排在 Video 之前、有保底一条），而不是体现在"这一拍不许取帧"。
    if (!camera.streaming()) {
      return;
    }
    const std::uint64_t now_us = clock.NowUs();
    if (next_camera_us != 0 && now_us < next_camera_us) {
      return;
    }
    media::FrameBuffer frame{};
    const Status acquired = camera.Acquire(&frame);
    if (acquired == Status::NotFound) {
      return;  // 这一拍设备没有新帧：正常，不是错误
    }
    if (!IsOk(acquired)) {
      std::printf("camera_fault acquire=%s\n", StatusName(acquired));
      std::fflush(stdout);
      return;
    }
    const std::uint16_t fps = std::max<std::uint16_t>(1, camera.effective_fps());
    next_camera_us = now_us + 1000000ull / static_cast<std::uint64_t>(fps);
    if (!ensure_camera_encoder(frame.width, frame.height)) {
      camera.Release(&frame);
      return;
    }
    // 最新帧优先：**摄像头自己的道**积压超过预算时丢这一帧。
    //
    // 判据只看 camera 道（CameraBacklogLimit），不看桌面那一路 —— 桌面有积压就去丢摄像头
    // 的帧，正是"摄像头 0 帧"那条现场结论（见 CameraBacklogLimit 的注释）。桌面那一路的
    // 优先级由发送队列保证，不由这里保证。
    if (send_queue.stats().camera.queued_bytes >=
        CameraBacklogLimit(camera.effective_kbps())) {
      ++camera_dropped_stale;
      camera.Release(&frame);
      return;
    }
    const std::size_t bytes = static_cast<std::size_t>(frame.stride) * frame.height;
    const std::uint64_t pts_us =
        camera_frame_index * (1000000ull / static_cast<std::uint64_t>(fps));
    Status encoded =
        camera_encoder.encoder->Encode(MakeSpan(frame.data, bytes), frame.stride, pts_us);
    camera.Release(&frame);
    if (!IsOk(encoded)) {
      std::printf("camera_fault encode=%s\n", StatusName(encoded));
      std::fflush(stdout);
      release_camera_encoder();
      return;
    }
    ++camera_frame_index;
    drain_camera_encoded();
  };
  // 音频编码帧 → 线上（kind=Audio、stream_id=3、Audio 道）。
  //
  // 为什么走 SendMediaPacket 而不是自己拼包头：20 字节头的字段口径是协议事实，
  // 第二个实现者迟早把 frag_total/frag_index 写成别的口径，而症状是「对端每隔几帧
  // 乱一下」，最难归因。为什么发送失败只记账不重试：音频帧有**时效**，重试一帧 21ms
  // 前的音频只会把延迟越推越大；丢帧由 audio_dropped_frames 如实记账。
  const auto drain_audio_encoded = [&]() {
    if (audio_encoder.encoder == nullptr) {
      return;
    }
    for (;;) {
      media::AudioEncodedPacket packet{};
      const Status taken = audio_encoder.encoder->TakePacket(&packet);
      if (taken == Status::NotFound) {
        break;
      }
      const std::uint64_t taken_us = clock.NowUs();
      const std::uint64_t submit_us = audio_last_submit_us;
      if (!IsOk(taken)) {
        ++audio_send_failures;
        release_audio_encoder();
        break;
      }
      media::EncodedPacket wire{};
      wire.data = packet.data;
      wire.size = packet.size;
      wire.pts_us = packet.pts_us;
      const std::uint8_t duration_ms = static_cast<std::uint8_t>(media::AudioFrameDurationMs(
          packet.frame_id, media::kAacFrameSamples, audio.sample_rate()));
      const Status sent = media::SendMediaPacket(
          send_queue, transport::SendClass::Audio, protocol::MediaKind::Audio, wire,
          packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
          /*display_id=*/0, kAudioStreamId, duration_ms);
      if (!IsOk(sent)) {
        ++audio_send_failures;
        ++audio_dropped_frames;
        std::printf("audio_send_failed frame_id=%u reason=%s\n", packet.frame_id,
                    StatusName(sent));
        std::fflush(stdout);
        continue;
      }
      ++audio_tx_frames;
      audio_tx_bytes += packet.size;
      // 分段延迟（两个都只在本端时钟上量，不含网络）：
      //   enc_ms   = 提交编码 → 取到包（含 AAC 的 1024 样本成帧，48 kHz 下约 21 ms）
      //   queue_ms = 取到包 → 真正写进发送队列（背压时是唯一会变大的那一段）
      // 用户说"声音越来越晚"时，要看的是 queue_ms 在涨还是在 enc_ms 在涨 ——
      // 两者一个怪链路、一个怪本机。
      ++audio_live_window_latency_frames;
      audio_live_window_enc_us += submit_us == 0 || taken_us < submit_us ? 0 : taken_us - submit_us;
      const std::uint64_t sent_us = clock.NowUs();
      audio_live_window_queue_us += sent_us < taken_us ? 0 : sent_us - taken_us;
      ++audio_live_window_frames;
      audio_live_window_bytes += packet.size;
    }
  };

  // 每一拍都跑，**不看**桌面这一拍有没有帧（与 pump_camera 的桌面优先相反，理由见声明处）。
  const auto pump_audio = [&]() {
    if (!audio.streaming()) {
      return;
    }
    // 设备在推流中消失：如实回报并收工，**不发静音**。
    protocol::AudioState lost{};
    if (audio.TakeDeviceLost(&lost)) {
      release_audio_encoder();
      publish_audio_state(lost);
      return;
    }
    if (!ensure_audio_encoder()) {
      release_audio_encoder();
      protocol::AudioState failed{};
      failed.state = protocol::AudioStreamState::Error;
      failed.audio_id = audio.active_audio_id();
      failed.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::CaptureFailed));
      failed.message = "audio encoder could not be created";
      (void)audio.Stop("audio encoder unavailable");
      publish_audio_state(failed);
      return;
    }
    for (;;) {
      media::PcmBlock block{};
      const Status got = audio.Acquire(&block);
      if (got == Status::NotFound) {
        break;  // 这一拍还没有新数据：不是错误
      }
      if (!IsOk(got)) {
        // 采集侧的硬错误：停流并如实回报（不许继续空转，也不许发静音）。
        const protocol::AudioState failed = audio.Stop(StatusName(got));
        release_audio_encoder();
        publish_audio_state(failed);
        return;
      }
      if (!audio_have_first_pts) {
        audio_first_pts_us = block.timestamp_us;
        audio_have_first_pts = true;
      }
      const std::uint64_t pts_us =
          block.timestamp_us >= audio_first_pts_us ? block.timestamp_us - audio_first_pts_us : 0;
      // 增益与电平：两级都作用在**复制出来**的 PCM 上（后端的缓冲是只读视图）。
      const std::uint8_t channels = audio.channels() == 0 ? 1 : audio.channels();
      const std::size_t sample_count =
          static_cast<std::size_t>(block.frames) * static_cast<std::size_t>(channels);
      audio_gain_buffer.resize(sample_count);
      std::memcpy(audio_gain_buffer.data(), block.data, sample_count * sizeof(std::int16_t));
      const media::PcmLevel level = media::MeasurePcm(audio_gain_buffer.data(), sample_count);
      const media::GainResult gain =
          audio_agc.Process(audio_gain_buffer.data(), sample_count, config.audio_gain_db);
      // 电平按平方和累计，再在 audio_live 那一行开方 —— 平均的是功率，不是 dB。
      // "平均 dB" 在安静段会被一个很低的数拉下去，读起来像"麦克风坏了"。
      const double block_power =
          level.rms_dbfs <= media::kSilentDbfs ? 0.0 : std::pow(10.0, level.rms_dbfs / 10.0);
      audio_live_window_sum_squares += block_power * static_cast<double>(sample_count);
      audio_live_window_samples += sample_count;
      audio_level_sum_squares += block_power * static_cast<double>(sample_count);
      audio_level_samples += sample_count;
      if (level.peak_dbfs > audio_live_window_peak_dbfs) {
        audio_live_window_peak_dbfs = level.peak_dbfs;
      }
      if (level.peak_dbfs > audio_level_peak_dbfs) {
        audio_level_peak_dbfs = level.peak_dbfs;
      }
      audio_live_window_limited += gain.limited_blocks;
      audio_live_window_clipped += gain.clipped_samples;
      audio_gain_limited_blocks += gain.limited_blocks;
      audio_gain_clipped_samples += gain.clipped_samples;
      if (!audio_gain_seen) {
        audio_gain_applied_db_min = gain.applied_db;
        audio_gain_applied_db_max = gain.applied_db;
        audio_gain_seen = true;
      } else {
        audio_gain_applied_db_min = std::min(audio_gain_applied_db_min, gain.applied_db);
        audio_gain_applied_db_max = std::max(audio_gain_applied_db_max, gain.applied_db);
      }
      audio_last_submit_us = clock.NowUs();
      const Status encoded = audio_encoder.encoder->Encode(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(audio_gain_buffer.data()),
                   sample_count * sizeof(std::int16_t)),
          block.frames, pts_us);
      if (!IsOk(encoded)) {
        std::printf("audio_fault encode=%s\n", StatusName(encoded));
        std::fflush(stdout);
        release_audio_encoder();
        const protocol::AudioState failed = audio.Stop("encode failed");
        publish_audio_state(failed);
        return;
      }
      drain_audio_encoded();
    }
  };
  // 未授权也推一次（allowed=false + 空表）：主控端在用户点之前就能给出可执行文案
  // 「对方未允许打开麦克风」，而不是让用户点了才收到一条 denied。摄像头那边只在授权时推，
  // 因为它的设备表本身就是隐私；麦克风的 allowed 位不泄露设备数量，推出去没有代价。
  announce_audio_list();
  if (config.allow_camera) {
    announce_camera_list();
  }
  // 外放静音的初值（schema_rev 29）：会话一建立就推一条真实状态，主控端的按钮从第一帧
  // 起就是真的。不推的话按钮只能先画一个猜出来的"未静音"，而那个猜测与真实状态一致只是
  // 巧合 —— 设备可能早就在系统里被静音了。
  {
    std::uint32_t os_error = 0;
    const protocol::HostAudioState initial = session::QueryHostMute(config.host_mute, &os_error);
    session::PrintHostMuteLine(initial, os_error);
    (void)session.SendHostAudioState(initial);
  }
  // 单拍时长（NYCD-134）：量的是**一整轮会话循环** —— 读 socket、采集、编码、发送全都在一轮里。
  //
  // 为什么要重开一只表：宿主此前唯一的慢拍证据 `host_slow_tick` 的计时区间只有
  // `session.Pump()`，而**所有采集调用都在紧随其后的 `pump_video()` 里**。于是 NYCD-132
  // 实测到的「整个进程停 7–9 秒」在日志里无家可归，只能从 `level=wgc` 这个后端名去猜；
  // 猜错的方向（"WGC 卡住了主循环"）被写进了报告，而那条路上一个计时点都没有。
  media::TickSpanWindow loop_span;
  media::TickSpanBudget loop_span_budget{};
  std::uint64_t loop_span_window_us = clock.NowUs();
  // RAII 而不是在循环末尾累加：这一轮里有好几个 `return` 出口（父进程退出、Bye、通道关闭），
  // 手写累加必然漏一条，而漏的那条恰好是"会话被某一跳堵住"最可能走的那条。
  struct LoopSpanMark {
    SteadyClock& clock_ref;
    media::TickSpanWindow& window;
    const std::uint64_t begin_us;
    std::uint64_t pump_us{0};
    ~LoopSpanMark() {
      const std::uint64_t dur_us = clock_ref.NowUs() - begin_us;
      if (dur_us >= 100000ull) {
        // `pump_us` 与 `dur_us` 一起打，是为了把「读/写 socket 堵住」与「采集/编码堵住」
        // 当场分开：这两个数相差一个大数时，问题不在同一层。
        std::printf("host_slow_loop dur_us=%llu pump_us=%llu\n",
                    static_cast<unsigned long long>(dur_us),
                    static_cast<unsigned long long>(pump_us));
        std::fflush(stdout);
      }
      window.Add(dur_us);
    }
  };
  // ---- 会话存活与自家卡死：判活的节拍必须在这条循环**之外** ----
  //
  // 为什么不能留在循环里（2026-12-10，COL-242 现场）：唯一的判活是 `session.Pump()` 里的
  // 心跳超时，而 Pump 和采集/编码在**同一个线程**上。现场那条宿主（pid=14956）的循环卡在
  // GDI 回退后的重配里 16 分钟：进程 CPU 冻在 224.3s、日志停在 10:15、对端那条 TCP 一直
  // 停在 CLOSE_WAIT（FIN 早就到了，没人再读），界面全程写着「被控制中」，而单会话宿主
  // 也不再接第二条连接 —— 用户切了移动网络之后怎么重连都进不来。
  //
  // 两个时刻由循环每拍刷新，看门狗只读原子量：①这一拍是什么时候；②最后一次收到字节是什么
  // 时候。两个判据的处置不同，别把它们并成一条：
  //   * 对端静默 → 关通道，让循环走既有出口（放键、统计、等下一场）。**不在这里放键**：
  //     键的释放只在会话出口做一次，两处都做会放两遍。
  //   * 循环卡死 → 本进程已经没有收工的能力（出口代码永远走不到），只能打一行
  //     `session.end reason=host_stalled` 后直接退出，由壳按「配对码不变」重启。
  std::atomic<std::uint64_t> watch_loop_ms{NowMs(clock)};
  std::atomic<std::uint64_t> watch_peer_ms{NowMs(clock)};
  std::atomic<std::uint64_t> watch_received{0};
  std::atomic<bool> watch_stop{false};
  std::atomic<bool> watch_peer_ended{false};
  // 心跳要读的几格（2026-12-12）：只放原子量，看门狗绝不碰会话线程的容器/指针。
  // capture 用 +1 编码：0 = 没有后端，n = CaptureLevel(n-1)。
  std::atomic<std::uint64_t> watch_frame_id{0};
  std::atomic<std::uint64_t> watch_video_q{0};
  std::atomic<std::uint64_t> watch_tx_q{0};
  std::atomic<int> watch_capture{0};
  std::atomic<int> watch_encoder{0};
  std::thread watchdog([&]() {
    const std::uint32_t silent_limit = config.PeerSilentLimit();
    const std::uint32_t stall_limit = config.host_stall_exit_ms;
    if (silent_limit == 0 && stall_limit == 0) {
      return;
    }
    // 每 5 秒一行心跳：**这条线程不参与会话循环**，所以循环卡死时它还在打 —— 这正是
    // 15:00 那次现场缺的东西（进程冻结 4 分钟，外面只看得到"端口还在 listen"）。
    // 心跳不读会话线程的容器/指针，只读上面那几格原子量；读到的 frame_id 最多比现实晚一拍。
    std::uint64_t next_heartbeat_ms = 0;
    while (!watch_stop.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (watch_stop.load()) {
        break;
      }
      const std::uint64_t now = NowMs(clock);
      const std::uint64_t loop_ms = watch_loop_ms.load();
      const std::uint64_t peer_ms = watch_peer_ms.load();
      const std::uint64_t loop_idle = now >= loop_ms ? now - loop_ms : 0;
      const std::uint64_t peer_idle = now >= peer_ms ? now - peer_ms : 0;
      if (now >= next_heartbeat_ms) {
        next_heartbeat_ms = now + 5000ull;
        const int capture_code = watch_capture.load();
        const int encoder_code = watch_encoder.load();
        std::printf(
            "host_heartbeat state=session loop_idle_ms=%llu peer_idle_ms=%llu frame_id=%llu "
            "video_q=%llu tx_q=%llu capture=%s encoder=%s\n",
            static_cast<unsigned long long>(loop_idle),
            static_cast<unsigned long long>(peer_idle),
            static_cast<unsigned long long>(watch_frame_id.load()),
            static_cast<unsigned long long>(watch_video_q.load()),
            static_cast<unsigned long long>(watch_tx_q.load()),
            capture_code > 0 ? CaptureLevelLabel(static_cast<CaptureLevel>(capture_code - 1)) : "none",
            media::EncoderKindName(static_cast<media::EncoderKind>(encoder_code)));
        std::fflush(stdout);
      }
      if (stall_limit != 0 && loop_idle >= stall_limit) {
        // 不打 EventSink：那是有锁的两个 ostream 写入，而卡死的循环随时可能回来插一脚。
        std::printf("session.end reason=host_stalled loop_idle_ms=%llu peer_idle_ms=%llu\n",
                    static_cast<unsigned long long>(loop_idle),
                    static_cast<unsigned long long>(peer_idle));
        std::fflush(stdout);
        // 退出码 70 与 0/1/3 都不冲突：壳按「异常退出」走自愈重启，配对码不变。
        std::_Exit(kHostStalledExitCode);
      }
      if (silent_limit != 0 && peer_idle >= silent_limit &&
          !watch_peer_ended.exchange(true)) {
        std::printf("session.end reason=peer_silent silent_ms=%llu loop_idle_ms=%llu\n",
                    static_cast<unsigned long long>(peer_idle),
                    static_cast<unsigned long long>(loop_idle));
        std::fflush(stdout);
        channel->Close();
      }
    }
  });
  struct WatchdogJoin {
    std::thread& thread;
    std::atomic<bool>& stop;
    ~WatchdogJoin() {
      stop.store(true);
      if (thread.joinable()) {
        thread.join();
      }
    }
  } watchdog_join{watchdog, watch_stop};
  while (config.max_messages == 0 || handled < config.max_messages) {
    LoopSpanMark loop_span_mark{clock, loop_span, clock.NowUs()};
    if (config.stop_requested != nullptr && config.stop_requested->load()) {
      // 外部要求停（桌面壳退出 → 父进程看门狗置位）。**不能**在这里 _exit：
      // 放键（release_all）、关通道、会话日志都得照常走完 —— 强杀会把按下的键留在
      // 本机（远端松手的那条 keyup 不会再来了），也会让上层丢掉"这条会话怎么结束的"。
      release_all("父进程退出", input::ReleaseReason::SessionClosed);
      finish_input_stats();
      print_video_stats();
      emit_session_done(nullptr);
      return Status::Ok;
    }
    ++loop_iters;
    // 慢拍留痕：会话循环被某一跳同步堵住时，这里会打出被堵了多久、堵的是多少字节。
    // 2026-12-04 归因（反馈样本迟到 = Tick 的同步写堵住了读）靠的就是这一行。
    const std::uint64_t tick_begin_us = clock.NowUs();
    const transport::ChannelStats tick_before = channel->stats();
    const std::size_t txbuf_before = tick_before.send_queue_bytes;
    (void)session.Pump();
    // 看门狗的两个时刻（见上面那段注释）：这一拍什么时候跑过、最后一次真的收到字节是什么时候。
    // 用 bytes_received 而不是"有没有消息"：心跳帧也算活着，这正是心跳要证明的事。
    const std::uint64_t loop_now_ms = NowMs(clock);
    watch_loop_ms.store(loop_now_ms);
    watch_frame_id.store(static_cast<std::uint64_t>(video_frame_index));
    watch_video_q.store(static_cast<std::uint64_t>(send_queue.stats().video.queued_bytes));
    watch_tx_q.store(static_cast<std::uint64_t>(channel->stats().send_queue_bytes));
    watch_capture.store(capture != nullptr ? static_cast<int>(capture->level()) + 1 : 0);
    watch_encoder.store(video_encoder.encoder != nullptr
                            ? static_cast<int>(video_encoder.encoder->kind())
                            : static_cast<int>(media::EncoderKind::None));
    const std::uint64_t received_now = channel->stats().bytes_received;
    if (received_now != watch_received.load()) {
      watch_received.store(received_now);
      watch_peer_ms.store(loop_now_ms);
    }
    const std::uint64_t tick_us = clock.NowUs() - tick_begin_us;
    // 记录每一拍（上界 kTickUsWindowCap）：验收要的是这一跳的**分布**，
    // 见 tick_us_window 的注释。超上限后不再采集，宁可少报也不让诊断拖垮会话循环。
    if (tick_us_window.size() < kTickUsWindowCap) {
      tick_us_window.push_back(tick_us > 0xFFFFFFFFull ? 0xFFFFFFFFu
                                                       : static_cast<std::uint32_t>(tick_us));
    }
    // 整拍台账（NYCD-134）：loop_span 记的是「一整轮循环」的时长，pump_us 只是其中
    // 花在会话泵上的一段。两者都要：慢拍拍得出来，还得答得出慢在哪一段。
    loop_span_mark.pump_us = tick_us;
    if (tick_us >= 100000ull) {
      // `blocked_us` 是这一拍里**花在写 socket 上**的时间（ChannelStats::tx_blocked_us 的差分）。
      // 慢拍必须分得清"写不出去"与"别的原因"：NYCD-132 的验收就是"慢拍不许由写造成"，
      // 而慢拍的总时长回答不了这件事（实测有一次 7 秒的慢拍全程一个字节都没写）。
      const transport::ChannelStats tick_after = channel->stats();
      const std::uint64_t blocked_us = tick_after.tx_blocked_us > tick_before.tx_blocked_us
                                           ? tick_after.tx_blocked_us - tick_before.tx_blocked_us
                                           : 0;
      std::printf("host_slow_tick dur_us=%llu blocked_us=%llu txbuf_before=%llu txbuf_after=%llu "
                  "backlog_ms=%llu limit=%llu\n",
                  static_cast<unsigned long long>(tick_us),
                  static_cast<unsigned long long>(blocked_us),
                  static_cast<unsigned long long>(txbuf_before),
                  static_cast<unsigned long long>(tick_after.send_queue_bytes),
                  static_cast<unsigned long long>(
                      VideoBacklogMs(send_queue.stats().video.queued_bytes, feedback_link_kbps)),
                  static_cast<unsigned long long>(
                      VideoBacklogLimit(feedback_link_kbps)));
      std::fflush(stdout);
    }
    pump_video();
    // 光标采样（schema_rev 26）：**独立于视频的每一拍**，所以视频卡到 3 fps 时光标仍然
    // 60 Hz 地动（这正是用户实测的那条「指针不跟手」的修复点）。
    if (cursor_channel_active && config.cursor_source != nullptr) {
      // 目标屏的虚拟桌面矩形：归一坐标相对它（与 session.input 同一口径，§3.4/§3.6）。
      const protocol::Display* target = nullptr;
      for (const protocol::Display& display : host_displays) {
        if (display.id == capture_display_id) {
          target = &display;
          break;
        }
      }
      // display_id 0 是「主屏」别名（协议口径）：平台 id 从 1 起，所以 0 按第一块屏解释。
      if (target == nullptr && capture_display_id == 0 && !host_displays.empty()) {
        target = &host_displays.front();
      }
      // 没有采集（`--echo-only --stimulus-bmp`）时没有屏表，但**帧尺寸就是那块桌面**：
      // 归一坐标相对整帧，合成源必须知道它多大才算得出像素。少了这一步的表现是
      // `cursor_tx rows=0`（2026-12-09 模拟机取证就卡在这里：通道开着、一行都没发）。
      // 合成源需要知道目标屏的尺寸才能把归一坐标换算成像素（真实来源直接读 OS 坐标）。
      if (auto* synthetic = dynamic_cast<SyntheticCursorSource*>(config.cursor_source)) {
        if (target != nullptr) {
          synthetic->SetDisplay(target->x, target->y, target->width, target->height);
        } else if (cursor_frame_width > 0 && cursor_frame_height > 0) {
          synthetic->SetDisplay(0, 0, cursor_frame_width, cursor_frame_height);
        }
      }
      CursorFrameGeometry geometry{};
      geometry.display_id = capture_display_id;
      if (target == nullptr && cursor_frame_width > 0 && cursor_frame_height > 0) {
        geometry.display_width = cursor_frame_width;
        geometry.display_height = cursor_frame_height;
      }
      if (target != nullptr) {
        geometry.display_x = target->x;
        geometry.display_y = target->y;
        geometry.display_width = target->width;
        geometry.display_height = target->height;
      }
      geometry.frame_width = cursor_frame_width;
      geometry.frame_height = cursor_frame_height;
      geometry.video_pts_us = cursor_last_pts_us;
      cursor_channel.OnGeometry(geometry);
      cursor_channel.Poll(*config.cursor_source);
      // 运行期回退（schema_rev 27，COL-228）：3 秒没有 cursor 上线（心跳也没发出去）或
      // 这一轮出现过发送失败 → 切回烘焙，并显式告诉主控端"指针现在在哪"。
      //
      // 为什么必须发消息而不是让主控端自己超时：只有被控端知道**烘焙有没有真的切回来**
      // （WGC 拿不到 IGraphicsCaptureSession2 时切不回来）。报 baked=true 而实际没烘焙，
      // 用户就一个指针都没有；报 baked=false 却烘焙了，就是两个指针 —— 两种都违反 §3.7。
      if (cursor_channel_active) {
        const std::optional<protocol::CursorFallbackReason> reason =
            cursor_channel.NeedsFallback(clock.NowUs());
        if (reason.has_value()) {
          protocol::CursorFallback fallback{};
          // 能不能把指针交回给视频，取决于**采集后端在不在**：没有采集（激励图 / 纯回显）
          // 时没有任何东西会把指针画进帧里，这时只能如实报 baked=false，让主控端继续画
          // 本地光标。报 true 的后果是"回退之后一个指针都没有"，比回退本身更糟。
          bool baked = false;
          if (capture != nullptr) {
            const Status back = capture->SetCursorBaking(true);
            if (!IsOk(back)) {
              std::fprintf(stderr,
                           "host: 回退时重新烘焙失败（%s），主控端继续画本地光标\n",
                           StatusName(back));
            }
            baked = capture->cursor_baked();
          }
          fallback.baked = baked;
          fallback.reason = *reason;
          fallback.last_seq = cursor_channel.stats().last_seq;
          fallback.timestamp_us = clock.NowUs();
          const Status told = session.SendCursorFallback(fallback);
          std::printf("cursor_fallback reason=%s baked=%d last_seq=%u sent=%d\n",
                      std::string(protocol::CursorFallbackReasonName(*reason)).c_str(),
                      baked ? 1 : 0, static_cast<unsigned>(fallback.last_seq),
                      IsOk(told) ? 1 : 0);
          std::fflush(stdout);
          // 通道置回未激活：客户端重发协商信号（cursor_shape_request{0}）就重新激活。
          // 一次回退不许把通道锁死（§3.7 第 2 条的恢复要求）。
          cursor_channel_active = false;
        }
      }
      // 每秒一行的读数：与有没有发生回退无关，验收按它读每秒条数。
      const std::uint64_t cursor_now_ms = clock.NowUs() / 1000ull;
      if (cursor_now_ms - cursor_report_ms >= 1000ull) {
        cursor_report_ms = cursor_now_ms;
        cursor_channel.Report();
      }
    }
    if (viewport_ack_pending) {
      viewport_ack_pending = false;
      (void)session.SendViewportAck(viewport_ack_out);
    }
    if (file_send_requested && !file_offer_sent &&
        channel->state() == transport::ChannelState::Open) {
      // 独立文件通道已连上：字节走那条连接（与 file_get 的落点同一条判断）。
      //
      // 两件事必须同时做，否则通道建好了却一次都没用上（NYCD-328 的 E2E 正是这么假绿过）：
      //   ① 通道连上就走它；
      //   ② 通道还没连上时先等一瞬（主控端要拨号），不能第一拍就落回会话内。
      const std::uint64_t send_now_ms = NowMs(clock);
      if (file_send_grace_ms == 0) {
        file_send_grace_ms = send_now_ms;
      }
      const bool channel_ready =
          file_channel_ready && file_server != nullptr && file_server->connected();
      // 宽限 1 秒：通道永远不来（老主控端 / 中继模式）时照常退回，不让用户一直等。
      const bool grace_over = send_now_ms - file_send_grace_ms >= 1000u;
      if (!channel_ready && !grace_over) {
        // 还在拨号：这一拍什么都不做，下一拍再看。
      } else if (channel_ready && file_server->RequestSend(config.send_file, 0)) {
        file_offer_sent = true;
        std::printf("file_offer name=%s direction=host_to_client via=file_channel\n",
                    config.send_file.c_str());
        std::fflush(stdout);
      } else {
        const Status offered = file_sender.Offer(config.send_file, FileDirection::HostToClient);
        if (IsOk(offered)) {
          file_offer_sent = true;
          std::printf("file_offer name=%s direction=host_to_client\n",
                      file_sender.name().c_str());
          std::fflush(stdout);
        } else if (offered != Status::Busy) {
          // 打不开/读不了：立刻定性失败，不要每拍重试同一个坏路径。
          std::fprintf(stderr, "host: --send-file 无法发送 %s（%s）\n",
                       config.send_file.c_str(), StatusName(offered));
          file_offer_sent = true;
          file_send_completion->ok.store(false);
          file_send_completion->finished.store(true);
        }
      }
    }
    (void)file_sender.Pump();
    // 剪贴板：本端序号变了就推一条通知（节流在 Poll 里，250ms 一次纯读）。
    if (config.allow_clipboard) {
      (void)clipboard_channel.Poll(NowMs(clock));
      // --pull-clipboard：收到对端通知后拉一次内容写进本机剪贴板（与 --send-file 同一条
      // CLI 口径：做完就收工）。放在会话线程的循环里，与 OnNotice 同一线程访问 channel。
      if (config.pull_clipboard && !clipboard_pull_requested && clipboard_channel.has_remote()) {
        protocol::ClipboardGet request{};
        if (clipboard_channel.BuildPasteRequest(&request)) {
          const Status sent = session.SendClipboardGet(request);
          clipboard_pull_requested = true;
          if (IsOk(sent)) {
            std::printf("clipboard_get sent seq=%u format=%.*s\n",
                        static_cast<unsigned>(request.seq),
                        static_cast<int>(protocol::ClipboardFormatName(request.format).size()),
                        protocol::ClipboardFormatName(request.format).data());
          } else {
            std::printf("clipboard_get failed seq=%u format=%.*s status=%s\n",
                        static_cast<unsigned>(request.seq),
                        static_cast<int>(protocol::ClipboardFormatName(request.format).size()),
                        protocol::ClipboardFormatName(request.format).data(),
                        StatusName(sent));
            clipboard_pull_finished = true;
            clipboard_pull_ok = false;
          }
          std::fflush(stdout);
        } else if (clipboard_pull_skipped_seq != clipboard_channel.remote().seq) {
          clipboard_pull_skipped_seq = clipboard_channel.remote().seq;
          std::printf("clipboard_pull skipped reason=no_supported_format seq=%u\n",
                      static_cast<unsigned>(clipboard_channel.remote().seq));
          std::fflush(stdout);
        }
      }
    }
    // 复制按拍推进：每拍最多 2ms / 4MB（见 FileManager::PumpCopy 的两个上限）。
    // 事件只入发送队列，真正写 socket 由下面的 send_queue.Pump 统一做。
    file_manager.PumpCopy(
        NowMs(clock), 2000,
        [&session](const protocol::FileCopyProgress& progress) {
          (void)session.SendFileCopyProgress(progress);
        },
        [&session](const protocol::FileCopyDone& done) {
          (void)session.SendFileCopyDone(done);
        });
    (void)send_queue.Pump();
    if (file_send_requested && file_send_completion->finished.load()) {
      // --send-file 的 CLI 口径：这一份文件传完（成功或失败）就收工。常驻宿主不会走这里。
      break;
    }
    if (config.pull_clipboard && clipboard_pull_finished) {
      // --pull-clipboard 的 CLI 口径：这一份拉完（成功或失败）就收工。常驻宿主不会走这里。
      break;
    }
    pump_camera();
    pump_audio();
    // 摄像头每秒一行：**与有没有发出帧无关**。
    //
    // 逐流可观测是这次任务的要求，而"摄像头 0 帧"那次现场拿不到任何证据，正是因为老写法
    // 只在发帧成功时打日志。这里带上 queued（自己这条道的积压）、target（编码器承诺）、
    // dropped_stale（本端主动丢）与 state（会话状态机），四者合起来才能区分
    // "没开""开但没帧可采""采到了但发不出去"。
    // 麦克风每秒一行，判据同摄像头那条：**与有没有发出帧无关**。
    //
    // 「声音特别小」只能靠 rms_dbfs 说话：没有这个数，谁也分不清是麦克风电平低、
    // 系统采集音量低、还是编码器把它压了。gain_applied_db 与 gain_db 的差、
    // 以及 limited/clipped 两列，回答的是「调大之后为什么有杂音」——
    // 限幅次数在涨说明加得太多了，削顶样本非 0 说明这一层有问题。
    if (config.allow_audio) {
      const std::uint64_t audio_now_ms = clock.NowUs() / 1000ull;
      if (audio_live_window_ms == 0) {
        audio_live_window_ms = audio_now_ms;
      } else if (audio_now_ms - audio_live_window_ms >= 1000ull) {
        const double window_s = static_cast<double>(audio_now_ms - audio_live_window_ms) / 1000.0;
        const double audio_fps = static_cast<double>(audio_live_window_frames) / window_s;
        const double audio_kbps =
            static_cast<double>(audio_live_window_bytes) * 8.0 / (window_s * 1000.0);
        const double window_rms_dbfs =
            audio_live_window_samples == 0
                ? media::kSilentDbfs
                : media::AmplitudeToDbfs(
                      std::sqrt(audio_live_window_sum_squares /
                                static_cast<double>(audio_live_window_samples)));
        const double latency_frames = static_cast<double>(
            audio_live_window_latency_frames == 0 ? 1 : audio_live_window_latency_frames);
        const std::string_view audio_state_name = protocol::AudioStreamStateName(audio.state());
        std::printf(
            "audio_live fps=%.1f kbps=%.1f rms_dbfs=%.1f peak_dbfs=%.1f agc_db=%.1f gain_db=%.1f "
            "gain_applied_db=%.1f gain_limited=%llu clipped=%llu enc_ms=%.1f queue_ms=%.1f "
            "state=%.*s\n",
            audio_fps, audio_kbps, window_rms_dbfs, audio_live_window_peak_dbfs, audio_agc.gainDb(),
            config.audio_gain_db, audio_gain_seen ? audio_gain_applied_db_max : 0.0,
            static_cast<unsigned long long>(audio_live_window_limited),
            static_cast<unsigned long long>(audio_live_window_clipped),
            static_cast<double>(audio_live_window_enc_us) / 1000.0 / latency_frames,
            static_cast<double>(audio_live_window_queue_us) / 1000.0 / latency_frames,
            static_cast<int>(audio_state_name.size()), audio_state_name.data());
        std::fflush(stdout);
        audio_live_window_ms = audio_now_ms;
        audio_live_window_frames = 0;
        audio_live_window_bytes = 0;
        audio_live_window_samples = 0;
        audio_live_window_sum_squares = 0.0;
        audio_live_window_peak_dbfs = media::kSilentDbfs;
        audio_live_window_limited = 0;
        audio_live_window_clipped = 0;
        audio_live_window_enc_us = 0;
        audio_live_window_queue_us = 0;
        audio_live_window_latency_frames = 0;
      }
    }
    if (config.allow_camera) {
      const std::uint64_t camera_now_ms = clock.NowUs() / 1000ull;
      if (camera_live_last_ms == 0) {
        camera_live_last_ms = camera_now_ms;
        camera_live_last_frames = camera_tx_frames;
        camera_live_last_bytes = camera_tx_bytes;
      } else if (camera_now_ms - camera_live_last_ms >= 1000ull) {
        const double window_s = static_cast<double>(camera_now_ms - camera_live_last_ms) / 1000.0;
        const double camera_fps =
            static_cast<double>(camera_tx_frames - camera_live_last_frames) / window_s;
        const double camera_kbps = static_cast<double>(camera_tx_bytes - camera_live_last_bytes) *
                                   8.0 / (window_s * 1000.0);
        const std::string_view camera_state_name = protocol::CameraStreamStateName(camera.state());
        std::printf(
            "camera_live fps=%.1f kbps=%.1f target_fps=%u target_kbps=%u queued_bytes=%llu "
            "dropped_stale=%llu send_failures=%llu state=%.*s\n",
            camera_fps, camera_kbps, static_cast<unsigned>(camera.effective_fps()),
            static_cast<unsigned>(camera.effective_kbps()),
            static_cast<unsigned long long>(send_queue.stats().camera.queued_bytes),
            static_cast<unsigned long long>(camera_dropped_stale),
            static_cast<unsigned long long>(camera_send_failures),
            static_cast<int>(camera_state_name.size()), camera_state_name.data());
        std::fflush(stdout);
        camera_live_last_ms = camera_now_ms;
        camera_live_last_frames = camera_tx_frames;
        camera_live_last_bytes = camera_tx_bytes;
      }
    }
    if (config.video && congestion_reported) {
      const std::uint64_t stats_now_ms = clock.NowUs() / 1000ull;
      if (stats_now_ms - last_stats_push_ms >= 1000ull) {
        last_stats_push_ms = stats_now_ms;
        protocol::Stats stats{};
        const media::AdaptiveTarget& target = adaptive.target();
        stats.fps = target.fps;
        stats.bitrate_kbps = target.kbps;
        // dropped_frames 是 legacy 单值。用户评审第 2 条明确「禁止再合并成一个 dropped」：
        // 这里只保留"发送队列积压丢掉的最新帧"（本端策略丢的），链路丢帧在 partial_frame_drops
        // 与 rx 侧字段里，静止跳帧在 content_skip 里，三者不再相加。
        stats.dropped_frames = static_cast<std::uint32_t>(frames_dropped_stale);
        // ---- QoS 五类计数（每秒增量）----
        const std::uint64_t qos_elapsed_ms =
            qos_last_push_ms == 0 ? 0 : stats_now_ms - qos_last_push_ms;
        const auto per_second = [qos_elapsed_ms](std::uint64_t now, std::uint64_t prev,
                                                 std::uint64_t scale) -> std::uint64_t {
          if (qos_elapsed_ms == 0 || now < prev) {
            return 0;
          }
          return (now - prev) * 1000ull * scale / qos_elapsed_ms;
        };
        stats.capture_fps = static_cast<std::uint16_t>(
            per_second(capture_frames, qos_last_capture, 1) > 65535ull
                ? 65535ull
                : per_second(capture_frames, qos_last_capture, 1));
        stats.encoder_submit_fps = static_cast<std::uint16_t>(
            per_second(video_submitted, qos_last_submit, 1) > 65535ull
                ? 65535ull
                : per_second(video_submitted, qos_last_submit, 1));
        stats.content_skip = static_cast<std::uint32_t>(video_skipped_frames);
        stats.encoded_kbps = static_cast<std::uint32_t>(per_second(video_tx_bytes, qos_last_bytes, 8ull));
        stats.tx_frames = static_cast<std::uint32_t>(video_tx_frames);
        stats.encoder_queue_depth = static_cast<std::uint32_t>(
            video_submitted > video_packets_out ? video_submitted - video_packets_out : 0);
        if (!encode_latency_us_ring.empty()) {
          std::vector<std::uint32_t> sorted(encode_latency_us_ring);
          std::sort(sorted.begin(), sorted.end());
          const std::size_t idx = (sorted.size() * 95u) / 100u;
          const std::uint32_t p95_us = sorted[idx < sorted.size() ? idx : sorted.size() - 1];
          const std::uint32_t p95_ms = p95_us / 1000u;
          stats.encode_latency_p95_ms =
              static_cast<std::uint16_t>(p95_ms > 65535u ? 65535u : p95_ms);
        }
        stats.rx_frames = last_rx_frames;
        stats.rx_decode_frames = last_rx_frames;
        stats.partial_frame_drops = last_rx_partial_drops;
        stats.lost = last_rx_lost;
        stats.late_dropped = last_rx_late_dropped;
        stats.superseded = last_rx_superseded;
        stats.idle_ms = last_rx_idle_ms;
        stats.rtt_ms = last_rx_rtt_ms;
        stats.adaptive_floor_kbps = adaptive.bitrate_floor_kbps();
        qos_last_push_ms = stats_now_ms;
        qos_last_capture = capture_frames;
        qos_last_submit = video_submitted;
        qos_last_bytes = video_tx_bytes;
        stats.target_kbps = target.kbps;
        stats.target_fps = target.fps;
        stats.target_width = static_cast<std::uint16_t>(target.width <= 65535u ? target.width : 0u);
        // 编码侧内容判定（schema_rev 21）：面板要回答「省了多少、有没有误判」，
        // 这些数字只存在于这里。跳过帧数用累计值，节省字节按已发帧平均大小估算
        // （精确值要逐帧重编码才知道，那条路成本远大于收益）。
        stats.dirty_block_count = last_change.dirty_block_count;
        stats.dirty_area_ratio = static_cast<float>(last_change.dirty_area_ratio);
        stats.dirty_bbox_area_ratio = static_cast<float>(last_change.dirty_bbox_area_ratio);
        stats.dirty_regions_count = static_cast<std::uint16_t>(
            last_change.dirty_regions_count > 65535u ? 65535u : last_change.dirty_regions_count);
        stats.dirty_motion_score = static_cast<float>(last_change.dirty_motion_score);
        const std::uint64_t average_frame_bytes =
            video_tx_frames == 0 ? 0 : video_tx_bytes / video_tx_frames;
        stats.bytes_saved = video_skipped_frames * average_frame_bytes;
        if (target.width > 0 && source_width > 0 && source_height > 0) {
          const std::uint32_t scaled_height =
              static_cast<std::uint32_t>(source_height) * target.width /
              static_cast<std::uint32_t>(source_width);
          stats.target_height = static_cast<std::uint16_t>(scaled_height & ~1u);
        }
        (void)session.SendStats(stats);
        // 每秒一行"会话循环长什么样"：拍数 + 每一跳花掉的时间 + 视频各路计数。
        // 为什么要它：`video_live` 只告诉你"发出去了多少帧"，说不出"为什么只有 2 fps"。
        // 2026-12-04 的归因（反馈样本迟到是 Tick 的同步写堵住了读）就是从这一行读出来的。
        const transport::ChannelStats tick_channel = channel->stats();
        const std::size_t tick_lane_bytes = send_queue.stats().video.queued_bytes;
        // 这一秒里 `session.Pump()` 的分布：验收判据是 p90 ≤ 50 ms、max ≤ 200 ms（NYCD-132）。
        // 改前这里只打 ≥100 ms 的单点（host_slow_tick），答不出"是常态还是意外"。
        const std::uint32_t tick_p50_us = PercentileMs(tick_us_window, 50.0);
        const std::uint32_t tick_p90_us = PercentileMs(tick_us_window, 90.0);
        std::uint32_t tick_max_us = 0;
        for (const std::uint32_t value : tick_us_window) {
          if (value > tick_max_us) {
            tick_max_us = value;
          }
        }
        std::printf(
            "host_tick iters=%llu flush_us=%llu rx_msgs=%llu video_calls=%llu capture=%llu "
            "submit=%llu tx=%llu stale=%llu budget=%llu skip=%llu lane=%llu rate=%llu "
            "limit=%llu txbuf=%llu tick_p50_us=%u tick_p90_us=%u tick_max_us=%u stall_ms=%llu"
            " txerr=%llu dropped=%llu wall_us=%llu\n",
            static_cast<unsigned long long>(loop_iters - tick_loop_iters),
            static_cast<unsigned long long>(tick_channel.tx_blocked_us - tick_flush_mark_us),
            static_cast<unsigned long long>(tick_channel.rx_queue_messages),
            static_cast<unsigned long long>(pump_video_calls - tick_video_calls),
            static_cast<unsigned long long>(capture_frames - tick_capture),
            static_cast<unsigned long long>(video_submitted - tick_submit),
            static_cast<unsigned long long>(video_tx_frames - tick_tx),
            static_cast<unsigned long long>(frames_dropped_stale - tick_stale),
            static_cast<unsigned long long>(frames_skipped_budget - tick_budget),
            static_cast<unsigned long long>(video_skipped_frames - tick_skip),
            static_cast<unsigned long long>(tick_lane_bytes),
            static_cast<unsigned long long>(feedback_link_kbps),
            static_cast<unsigned long long>(VideoBacklogLimit(feedback_link_kbps)),
            static_cast<unsigned long long>(tick_channel.send_queue_bytes),
            static_cast<unsigned>(tick_p50_us),
            static_cast<unsigned>(tick_p90_us),
            static_cast<unsigned>(tick_max_us),
            static_cast<unsigned long long>(tick_channel.tx_stall_ms),
            static_cast<unsigned long long>(tick_channel.tx_write_errors),
            // 累计「没处理掉的会话消息」条数（R-06）。放在这一行而不是单独一条：
            // 现场排障时「客户端超时」与「宿主丢消息」必须落在同一条时间线上。
            // 具体是哪一类、缺了哪些键，看与此同时出现的 file_op_dropped（限速）。
            static_cast<unsigned long long>(session.dropped_messages()),
            static_cast<unsigned long long>(WallUs()));
        std::fflush(stdout);
        tick_us_window.clear();
        tick_loop_iters = loop_iters;
        tick_video_calls = pump_video_calls;
        tick_flush_mark_us = tick_channel.tx_blocked_us;
        tick_capture = capture_frames;
        tick_submit = video_submitted;
        tick_tx = video_tx_frames;
        tick_stale = frames_dropped_stale;
        tick_budget = frames_skipped_budget;
        tick_skip = video_skipped_frames;
      }
    }

    // COL-86：stuck key 看门狗。被控端把 keydown 发出来却丢了 keyup 时（socket 抖动、
    // 客户端那条发送异常被吃掉），系统会按自动重复速率一直出那个字符——用户看到的是
    // 「连续 aaaa…」。这里是最后一道防线，与客户端自己的释放互为兜底：任何一侧漏了，
    // 另一侧都能在 2 秒内把键抬起来。
    std::vector<input::StuckKeyRelease> stuck_keys;
    (void)pipeline.Tick(&stuck_keys);
    for (const input::StuckKeyRelease& key : stuck_keys) {
      std::printf("stuck_key_released scan=0x%X held_ms=%llu\n",
                  static_cast<unsigned>(key.scan_code),
                  static_cast<unsigned long long>(key.held_us / 1000));
      std::fflush(stdout);
    }

    // 锁状态变化在**每一拍**取一次：锁屏是个「按下去就生效」的动作，缓一个窗口再推
    // 就等于让客户端在那段时间里显示相反的状态。
    const int lock_state_change = pending_lock_state.exchange(-1);
    if (lock_state_change >= 0) {
      push_lock_state(lock_state_change == 1);
      if (lock_state_change == 1) {
        pending_unlock_ms = 0;  // 又锁上了：取消还没落地的解锁
        input_router.SetLocked(true, nullptr);
        // 同 `session_start` 那一支：共享先起（掀幕布），自动解锁后跑（见那里的注释）。
        start_lock_screen_share();
        auto_unlock_on_locked("lock_event");
      } else {
        // **解锁要持续 3 秒才算数**。2026-12-22 现场：`Locked` 推出去 1.7 秒后翻成
        // `Unlocked`，`share=off why=unlocked`、助手被叫停 —— 而机器根本没解锁，
        // 助手当时还在 `desktop=Winlogon` 上刚推进完凭据面。
        //
        // 假翻转的来源是助手自己：它 `SwitchDesktop` 到 Winlogon 再切回 Default，
        // 系统会发一条 `WTS_SESSION_UNLOCK`。真解锁是**持续**的，假翻转会被下一条
        // `Locked` 顶掉，所以等 3 秒既便宜又安全（真解锁只是晚 3 秒收共享）。
        if (pending_unlock_ms == 0) {
          pending_unlock_ms = clock.NowUs() / 1000;
        }
      }
    }
    // 解锁确认：连续 3 秒没有新的 Locked 才真的收共享。
    if (pending_unlock_ms != 0 && clock.NowUs() / 1000 - pending_unlock_ms >= 3000) {
      pending_unlock_ms = 0;
      auto_unlock_policy->OnUnlocked();
      stop_lock_screen_share("unlocked", true);
    }

    // 共享助手看门狗：`start_lock_screen_share` 只挂在**锁事件**上，而服务重启之后
    // 机器仍然锁着 —— 没有新的锁事件，共享就永远不重起，`.7` 冻在最后一帧
    // （2026-12-22 D5 后半：`ctl service off/on` 之后 `frame_id=199` 卡住、助手日志零行）。
    //
    // 判据：锁着 + 当前没有共享 + 到了重试时刻。退避 3s 起翻倍、30s 封顶，起成功就清零 ——
    // 服务真的没装时不该每 3 秒刷一行 `share=unavailable`。
    // 这条与 #113 的「别误判助手死了」是同一套机制的两个方向：那条防误杀，这条防真死没人管。
    // 无条件心跳：先证明看门狗在跑，再谈它做了什么。
    // 上一版这行被 `!lock_capture_active` 包住 —— 而「`share=on` 但不出帧」正是
    // `active=1` 的情形，于是它一行都不打（2026-12-22 现场）。
    const std::uint64_t watchdog_now_ms = clock.NowUs() / 1000;
    const bool watchdog_locked = lock_watch && lock_monitor.known() && lock_monitor.locked();
    if (watchdog_now_ms >= lock_share_watchdog_log_ms) {
      lock_share_watchdog_log_ms = watchdog_now_ms + 5000;
      std::printf("lock_watchdog alive locked=%d active=%d retry_at=%llu retry_ms=%llu\n",
                  watchdog_locked ? 1 : 0, lock_capture_active ? 1 : 0,
                  static_cast<unsigned long long>(lock_share_retry_at_ms),
                  static_cast<unsigned long long>(lock_share_retry_ms));
      std::fflush(stdout);
    }
    // 关键帧请求不能无限挂着：`forced_keyframe_pending` 要等下一帧提交时才被消费，
    // 而没有帧提交它就永远挂着（静止画面 + 共享刚起来时最常见）。超过 3 秒就重发一次。
    if (forced_keyframe_pending) {
      const std::uint64_t now_ms = watchdog_now_ms;
      if (forced_keyframe_since_ms == 0) {
        forced_keyframe_since_ms = now_ms;
      } else if (now_ms - forced_keyframe_since_ms >= 3000) {
        forced_keyframe_since_ms = now_ms;
        if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
          std::printf("keyframe_reask reason=pending_3s\n");
          std::fflush(stdout);
        }
      }
    } else {
      forced_keyframe_since_ms = 0;
    }
    // 共享「在」但助手已经没了：`active()` 只说明我们这边认为在共享，助手死掉之后
    // 它仍然是 true，而 `Acquire` 会一直返回 Timeout（静止画面与死通道长得一样）。
    // 收掉共享，交给下面的重试看门狗重建。
    if (lock_capture_active && active_lock_channel != nullptr &&
        !active_lock_channel->HelperAlive()) {
      std::printf("lock_screen share=stale reason=helper_heartbeat\n");
      std::fflush(stdout);
      stop_lock_screen_share("helper_stale", false);
    }
    if (watchdog_locked && !lock_capture_active) {
      const std::uint64_t now_ms = watchdog_now_ms;
      if (lock_share_retry_at_ms == 0) {
        lock_share_retry_at_ms = now_ms + lock_share_retry_ms;
      } else if (now_ms >= lock_share_retry_at_ms) {
        std::printf("lock_screen share=restart reason=helper_gone retry_ms=%llu\n",
                    static_cast<unsigned long long>(lock_share_retry_ms));
        std::fflush(stdout);
        start_lock_screen_share();
        if (lock_capture_active) {
          lock_share_retry_ms = kLockShareRetryMinMs;
          lock_share_retry_at_ms = 0;
        } else {
          lock_share_retry_ms = std::min<std::uint64_t>(lock_share_retry_ms * 2,
                                                        kLockShareRetryMaxMs);
          lock_share_retry_at_ms = now_ms + lock_share_retry_ms;
        }
      }
    } else {
      // 解锁了、或共享已经起来了：退避归零，下一次故障重新从最短窗口起。
      lock_share_retry_ms = kLockShareRetryMinMs;
      lock_share_retry_at_ms = 0;
    }

    // 单拍分布（60 秒窗口）：判据 p99 ≤ 100 ms、max ≤ 250 ms（TickSpanBudget）。
    // 为什么按窗口而不是全程：30 分钟长稳里几十万拍会把一次 2 秒的停顿稀释掉，
    // p99 再也看不见它 —— 而「偶尔卡两秒」正是用户能感觉到的那种故障。
    {
      const std::uint64_t span_now_us = clock.NowUs();
      if (span_now_us >= loop_span_window_us &&
          span_now_us - loop_span_window_us >= 60000000ull) {
        std::printf(
            "loop_span window_s=%llu samples=%llu p50_us=%u p99_us=%u max_us=%llu "
            "budget_p99_us=%u budget_max_us=%llu budget_ok=%d\n",
            static_cast<unsigned long long>((span_now_us - loop_span_window_us) / 1000000ull),
            static_cast<unsigned long long>(loop_span.count()),
            static_cast<unsigned>(loop_span.PercentileUs(50.0)),
            static_cast<unsigned>(loop_span.PercentileUs(99.0)),
            static_cast<unsigned long long>(loop_span.max_us()),
            static_cast<unsigned>(loop_span_budget.p99_us),
            static_cast<unsigned long long>(loop_span_budget.max_us),
            loop_span.WithinBudget(loop_span_budget) ? 1 : 0);
        std::fflush(stdout);
        loop_span.Reset();
        loop_span_window_us = span_now_us;
      }
    }

    if (!IsOk(echo_status)) {
      release_all("回声失败", input::ReleaseReason::ChannelLost);
      finish_input_stats();
      emit_session_done(StatusName(echo_status));
      return echo_status;
    }
    if (session.peer_bye()) {
      // 对端要求收工（Bye，或致命 session.error）：按下的键必须放掉。这是 Bye 这条出口
      // 的**唯一**一次释放——会话层的 ReleaseHandler 不再代劳，否则同一次结束会放两遍。
      release_all("收到 Bye/致命错误", input::ReleaseReason::SessionClosed);
      finish_input_stats();
      print_video_stats();
      emit_session_done(nullptr);
      return Status::Ok;
    }
    if (channel->state() == transport::ChannelState::Closed) {
      // 对端正常关闭：按"跑完"处理（不是错误 —— 联调脚本发完就退）。
      // 中继会话断了也一样：票据一次性，重连只能是"换一张票"+一条新会话，而取票与建链
      // 现在都在建造会话之前（见 AcquireSessionSocket），所以这里不需要向壳报告
      // "链路丢了"——壳只要接着跑同一个会话获取循环就行。
      release_all("通道关闭", input::ReleaseReason::ChannelLost);
      finish_input_stats();
      print_video_stats();
      emit_session_done(nullptr);
      return Status::Ok;
    }
  }

  // 会话要结束了：在途复制不能留着文件句柄与半截目标文件。已完成条目保留，收尾那条
  // done 如实带 partial；对端断开时它可能已经收不到，所以这一步只是资源与磁盘的清理。
  file_manager.CancelCopy(
      [&session](const protocol::FileCopyProgress& progress) {
        (void)session.SendFileCopyProgress(progress);
      },
      [&session](const protocol::FileCopyDone& done) {
        (void)session.SendFileCopyDone(done);
      },
      NowMs(clock));
  // 达到 max_messages 主动结束也算会话结束：先把键放掉再关通道。
  release_all("会话结束", input::ReleaseReason::SessionClosed);
  finish_input_stats();
  print_video_stats();
  // 退出前先把发送缓冲刷出去（SendMessage 只是入队，真正写 socket 在 Tick 里），
  // 再做一次限时 drain 再关：TCP 在「接收缓冲还有未读数据时 close」会发 RST，
  // 把最后一批回声连同 FIN 一起冲掉，对端记成 IoError（R12/A5）。
  // drain 时长与客户端 Bye 后的处理对称，30ms 心跳窗口内足够把在途消息读空。
  const std::uint64_t drain_start_ms = NowMs(clock);
  while (NowMs(clock) - drain_start_ms < 300) {
    (void)channel->Tick(NowMs(clock));
    std::vector<std::uint8_t> discarded;
    while (channel->PollMessage(&discarded) == Status::Ok) {
    }
    if (channel->state() == transport::ChannelState::Closed) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const transport::ChannelStats stats = channel->stats();
  std::printf("{\"host\":\"done\",\"handled\":%u,\"received\":%llu,\"sent\":%llu,\"reconnects\":%llu}\n", handled,
              static_cast<unsigned long long>(stats.messages_received),
              static_cast<unsigned long long>(stats.messages_sent),
              static_cast<unsigned long long>(stats.reconnects));
  std::fflush(stdout);
  log::Event done("session.done");
  done.Role("host")
      .Transport(session_tls ? "tls" : "tcp")
      .Text("link", LinkKindName(link))
      .Count("handled", handled)
      .Count("received", stats.messages_received)
      .Count("sent", stats.messages_sent)
      .Count("reconnects", stats.reconnects)
      .Count("receive_errors", stats.receive_errors)
      .Count("send_rejected", stats.send_rejected)
      .Count("timeouts", stats.timeouts);
  event_sink.Write(done);
  if (file_send_requested) {
    // 两个方向的数字分开打：e2e 要能一眼看出"发出去多少 / 收下来多少"。
    const FileSendStats& out = file_sender.stats();
    const FileRecvStats& in = file_receiver.stats();
    // 宿主这一路只发不收。
    LogFileTransferSummary(file_send_completion->ok.load(), true, out, in);
  }
  channel->Close();
  if (file_send_requested && !file_send_completion->ok.load()) {
    return Status::IoError;  // 文件没发成功：退出码必须与"正常收工"分开
  }
  if (config.pull_clipboard && !clipboard_pull_ok) {
    return Status::IoError;  // 剪贴板没拉成功：退出码必须与"正常收工"分开
  }
  return Status::Ok;
}

Status RunHostServe(const HostConfig& config, bool serve, std::uint32_t backoff_max_ms) {
  if (!serve) {
    // 一次性宿主：跑完就退（既有行为，退出码由调用方读）。
    return RunHost(config);
  }
  const Status start = ValidateHostStart(config);
  if (!IsOk(start)) {
    return start;
  }
  // ---- 冷启动预热：**在监听之前**把第一次 MFT 激活的驱动成本走掉 ----
  //
  // 现场（pid 10208）：14:59:58.05 打印 `port=7812`，14:59:59.58 capture ready，之后
  // 6.05 秒空白，直到 15:00:05.62 才 `encoder_pick`。这段时间端口已经在内核 backlog 里
  // 接受 TCP，但没有线程做 TLS 握手 —— 客户端 2 秒就报 "Read timed out"，
  // 那条连接直到 15:00:05.729 才被 accept，然后 `tls: 服务端握手读记录失败`。
  // 第一次 Open 的成本（DLL 加载、MFT 枚举、软件编码器初始化；异步 MFT 被拒之前还有
  // 6 秒级的 NVIDIA ActivateObject）挪到 listen 之前，端口对外可用时宿主已经能接会话了。
  // 发生在"启动完成前"的失败连接比"看起来在监听却不说话"便宜得多（前者客户端立刻知道
  // 重试，后者是 2 秒超时）。
  if (config.video) {
    media::EncoderConfig warm = MakeHostEncoderConfig(config, 1920, 1080);
    media::VideoEncoder* warm_encoder = nullptr;
    const Status warm_status = media::CreateVideoEncoder(warm, &warm_encoder);
    const bool warm_ok = warm_encoder != nullptr;
    if (warm_encoder != nullptr) {
      warm_encoder->Shutdown();
      delete warm_encoder;
    }
    std::printf("host_warmup video=1 encoder=%s status=%s\n", warm_ok ? "ok" : "none",
                StatusName(warm_status));
    std::fflush(stdout);
  }

  Listener* listener = nullptr;
  Status status = transport::OpenListener(config.bind_addr, config.port, &listener);
  if (!IsOk(status) || listener == nullptr) {
    std::fprintf(stderr, "host: 监听 %s:%u 失败（%s）\n", config.bind_addr,
                 static_cast<unsigned>(config.port), StatusName(status));
    return IsOk(status) ? Status::Internal : status;
  }
  std::unique_ptr<Listener> owned_listener(listener);
  // 会话配置是**拷贝**：listener 只在这条循环里有效，不能把它写回调用方的 config
  // （否则调用方复制一份配置就等于持有一个已经销毁的指针）。
  HostConfig session_config = config;
  session_config.listener = listener;
  PrintListenBanner(session_config, *listener);

  // 文件通道服务与会话监听同一条纪律：端口只开一次、跨会话复用（NYCD-202 的同一条教训）。
  // 每场会话重开一次会在会话之间留下一段"端口关着"的窗口，而主控端拿到令牌后是立刻拨的。
  FileChannelServer file_server;
  if (config.allow_file_transfer && config.file_channel && config.file_channel_server == nullptr) {
    FileChannelServerConfig file_config;
    file_config.bind_addr = config.bind_addr;
    file_config.port = config.file_port;
    file_config.tls_identity = config.tls_identity;
    file_config.max_bytes = config.file_max_bytes;
    file_config.journal_path = config.file_channel_journal;
    if (IsOk(file_server.Open(file_config))) {
      session_config.file_channel_server = &file_server;
      std::printf("file_port=%u\n", static_cast<unsigned>(file_server.port()));
      std::fflush(stdout);
    } else {
      // 如实降级：文件端口绑不上（被占/被策略拦）时功能退回会话内文件族，
      // 而不是让整场会话不可用。这一行是"为什么没有独立通道"的唯一证据。
      std::printf("file_port=0 reason=listen_failed\n");
      std::fflush(stdout);
    }
  }

  // 退避只限制"多快再取一条连接"，不再让端口消失 —— 端口关掉的那 200ms 正是
  // 「已信任地址再连必失败」的窗口（见 header 的 RunHostServe 注释）。
  std::uint32_t backoff_ms = 200;
  std::uint32_t session_index = 0;
  while (true) {
    status = RunHost(session_config);
    ++session_index;
    if (config.stop_requested != nullptr && config.stop_requested->load()) {
      // 外部要求停不是失败：停之前那一场会话哪怕以错误收尾，进程的退出码也该是 0。
      status = Status::Ok;
      break;
    }
    std::printf("serve_session_end index=%u status=%s\n", session_index, StatusName(status));
    std::fflush(stdout);
    if (IsOk(status)) {
      backoff_ms = 200;
      continue;
    }
    std::fprintf(stderr, "host: 会话以 %s 结束，%ums 后重新等会话（长驻模式）\n",
                 StatusName(status), backoff_ms);
    std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
    backoff_ms = backoff_ms * 2 > backoff_max_ms ? backoff_max_ms : backoff_ms * 2;
    status = Status::Ok;  // 重试本身不算失败
  }
  return status;
}

}  // namespace session
}  // namespace nycdesk
