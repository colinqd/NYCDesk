// 回声探针发什么的回归断言（NYCD-139）：跑一次真实 count 模式（RunClient），抓**线上**
// 实际发出的每一条载荷，断言里面没有 session.input。
//
// 为什么必须有这条断言：2026-11-30「幽灵 a」的最终根因就是这条路径发的是 Key + 扫描码
// 0x001E —— 宿主带着真注入后端起来时，探针会往用户当时的焦点窗口里打一个 a。修法（探针
// 改成 UNLOCK_SERVICE_GET，不产生任何注入）在主代码里只被一行注释守着：任何人把
// `session.input` 请回来，整套 ctest 一条都不会红（NYCD-138 复查的结论）。
//
// 判据的形状（三条缺一不可）：
//   1. 这一轮**真的跑完了**：RunClient 返回 Ok —— 否则下面两条会被"什么都没跑"满足；
//   2. 探针**确实发了一条探针消息**：UNLOCK_SERVICE_GET(id=22)，seq 依次 0..count-1
//      —— CREW 硬规则：证明"坏东西不在"之前先证明"好东西在"；
//   3. 探针路径发出的**每一条**非空载荷都解码不出 session.input（任意 InputKind，含 Key
//      与它的 scan_code）。用产品自己的生成解码器判，不另写一份字段判据。
//
// 观测点在线上而不是进程内：假被控端只做 framing + 回一条 unlock_service_state，它
// **不知道**探针该发什么，所以不会和实现错在同一个假设上（NYCD-18：夹具与实现同源，
// 33 个用例全绿、真机一个点位都不落）。
//
// 为什么明文：本用例问的是"回声路径发什么"，TLS 与 pin 由 session_tls / tls_loopback /
// session_pin 各自覆盖。明文让本目标不必链平台 TLS 与解码器实现（见 tests/support 的
// 两个替身），而 DialTls / CreateVideoDecoder 一次都不会被调用。
//
// 运行：ctest -R echo_probe_guard。

#include <atomic>
#include <cstring>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/transport/framing.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::protocol::Input;
using nycdesk::protocol::UnlockServiceGet;

// 探针条数：多于 1 是为了让"只有第一条是对的"这种半吊子回归也露头，又不必为一条
// 秒级的链路仿真付出更多时间。
constexpr std::uint32_t kProbes = 3;
// 客户端的整轮预算（RunClient 的 timeout_ms）与假被控端的收工预算。后者留出余量，
// 否则客户端先超时时假被控端会先关 socket，红的原因就变成"链路断了"而不是"发了什么"。
constexpr std::uint32_t kClientTimeoutMs = 10000;
constexpr std::uint32_t kPeerDeadlineMs = 20000;

std::string DescribeInput(const Input& input) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "kind=%s seq=%u scan_code=0x%04X down=%d button=%s",
                std::string(nycdesk::protocol::InputKindName(input.kind)).c_str(),
                static_cast<unsigned>(input.seq), static_cast<unsigned>(input.scan_code),
                input.down ? 1 : 0,
                std::string(nycdesk::protocol::MouseButtonName(input.button)).c_str());
  return std::string(buffer);
}

/**
 * 假被控端：只做「收帧 → 分类 → 回 unlock_service_state」，把收到的载荷原样记下来。
 *
 * 为什么它**只**认 unlock_service_get：回包是本用例的观测前提（客户端不再发下一条），
 * 而"每条载荷是什么"的判定交给产品解码器。若把回包放宽到"任何消息都回一条 state"，
 * 一条 session.input 探针就会看起来跑通了 —— 那正是要抓的回归，不能被夹具洗掉。
 */
class ProbePeer {
 public:
  ProbePeer() = default;
  ~ProbePeer() {
    Stop();
    if (listener_ != nullptr) {
      listener_->Close();
      delete listener_;
    }
  }
  ProbePeer(const ProbePeer&) = delete;
  ProbePeer& operator=(const ProbePeer&) = delete;

  bool Start() {
    if (!IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener_)) ||
        listener_ == nullptr) {
      return false;
    }
    port_ = listener_->bound_port();
    thread_ = std::thread([this] { Serve(); });
    return port_ != 0;
  }

  std::uint16_t port() const { return port_; }

  // 等假被控端收工并取走记录。必须在 RunClient 返回之后调用。
  void Stop() {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  const std::vector<std::string>& bodies() const { return bodies_; }
  const std::vector<std::string>& inputs() const { return inputs_; }
  const std::vector<std::string>& others() const { return others_; }
  std::uint32_t probes() const { return probes_; }
  std::uint32_t heartbeats() const { return heartbeats_; }
  std::uint32_t media_injected() const { return media_injected_; }
  std::uint32_t unknown_injected() const { return unknown_injected_; }

  // NYCD-150：在**回包之前**先推一条媒体分片 + 一条不认识的 JSON 推送。
  //
  // 为什么必须在回包之前：现场那一轮就是「宿主的首个 IDR（66 个 1200 字节分片）比
  // unlock_service_state 先到」，客户端于是判整条链路失败。注入放在回包之后的话，
  // 用例永远测不到那个顺序，红不了。
  void InjectPushesBeforeReply(bool enabled) { inject_pushes_ = enabled; }

 private:
  void Serve() {
    nycdesk::transport::Socket* raw = nullptr;
    const auto accept_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kPeerDeadlineMs);
    while (!stop_.load() && std::chrono::steady_clock::now() < accept_deadline) {
      if (IsOk(listener_->Accept(&raw, 50)) && raw != nullptr) {
        break;
      }
      raw = nullptr;
    }
    if (raw == nullptr) {
      return;
    }
    std::unique_ptr<nycdesk::transport::Socket> socket(raw);
    (void)socket->SetTimeout(50, 1000);
    (void)socket->SetNoDelay(true);

    nycdesk::transport::FrameReader reader;
    std::vector<std::uint8_t> chunk(4096);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kPeerDeadlineMs);
    while (!stop_.load() && std::chrono::steady_clock::now() < deadline) {
      std::size_t got = 0;
      const Status recv = socket->Recv(chunk.data(), chunk.size(), &got);
      if (recv == Status::Timeout) {
        continue;
      }
      if (!IsOk(recv) || got == 0) {
        break;  // 客户端收工（Close）或链路断了：本轮结束，记录留着给断言用
      }
      std::vector<std::vector<std::uint8_t>> frames;
      if (!IsOk(reader.Feed(MakeSpan(chunk.data(), got), &frames))) {
        break;  // 长度前缀坏了：再解析下去只会把垃圾当消息
      }
      for (const std::vector<std::uint8_t>& frame : frames) {
        Handle(frame, *socket);
      }
    }
    socket->Close();
  }

  void Handle(const std::vector<std::uint8_t>& frame, nycdesk::transport::Socket& socket) {
    if (frame.empty()) {
      ++heartbeats_;  // 传输层心跳（空载荷帧），不是业务消息
      return;
    }
    const std::string_view body(reinterpret_cast<const char*>(frame.data()), frame.size());
    bodies_.emplace_back(body);

    Input input{};
    if (nycdesk::protocol::DecodeInput(body, &input)) {
      inputs_.push_back(DescribeInput(input));
    }
    UnlockServiceGet probe{};
    if (nycdesk::protocol::DecodeUnlockServiceGet(body, &probe)) {
      ++probes_;
      if (inject_pushes_) {
        PushMediaFragment(socket);
        PushUnknownJson(socket);
      }
      ReplyState(socket, probe.seq);
      return;
    }
    others_.emplace_back(std::string(body));
  }

  // 一条**真的**媒体分片：包头由协议生成物编码，不手写结构（CREW：协议走 schema）。
  // 1220 = 20 字节包头 + 1200 字节载荷，与现场那条一模一样。
  void PushMediaFragment(nycdesk::transport::Socket& socket) {
    nycdesk::protocol::MediaHeader header{};
    header.version = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
    header.kind = static_cast<std::uint8_t>(nycdesk::protocol::MediaKind::Video);
    header.flags = static_cast<std::uint16_t>(1u << static_cast<unsigned>(nycdesk::protocol::MediaFlags::Keyframe));
    header.frame_id = 0;
    header.frag_index = 0;
    header.frag_total = 66;
    header.timestamp_ms = 0;
    header.stream_id = 0;
    header.display_id = 0;
    std::string payload(nycdesk::protocol::kMediaHeaderSize + nycdesk::protocol::kMaxFragmentPayload, static_cast<char>(0));
    const auto packed = nycdesk::protocol::PackMediaHeader(header);
    std::memcpy(&payload[0], packed.data(), packed.size());
    // Annex-B 起始码 + 一个 SPS 形状的头，让「这是 H.264」在 hex 里也认得出。
    payload[nycdesk::protocol::kMediaHeaderSize + 0] = 0x00;
    payload[nycdesk::protocol::kMediaHeaderSize + 1] = 0x00;
    payload[nycdesk::protocol::kMediaHeaderSize + 2] = 0x00;
    payload[nycdesk::protocol::kMediaHeaderSize + 3] = 0x01;
    payload[nycdesk::protocol::kMediaHeaderSize + 4] = 0x67;
    SendBody(socket, payload);
    ++media_injected_;
  }

  // 一条**将来才会有消费者**的 JSON 推送：它不在今天任何白名单里。客户端要么跳过并
  // 计数，要么整轮红 —— 后者正是「新增一条推送就打红所有老客户端」的形状。
  void PushUnknownJson(nycdesk::transport::Socket& socket) {
    SendBody(socket, R"({"action":"future_push","seq":0,"x":[1,2,3]})");
    ++unknown_injected_;
  }

  void SendBody(nycdesk::transport::Socket& socket, const std::string& body) {
    std::vector<std::uint8_t> framed;
    if (!IsOk(nycdesk::transport::AppendFrame(
            MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()), &framed))) {
      return;
    }
    (void)socket.Send(MakeSpan(framed.data(), framed.size()));
  }

  void ReplyState(nycdesk::transport::Socket& socket, std::uint32_t seq) {
    nycdesk::protocol::UnlockServiceState state{};
    state.action = nycdesk::protocol::ControlAction::UnlockServiceState;
    state.seq = seq;
    state.running = false;
    state.available = false;
    state.reason = "echo_probe_guard fake peer";
    const std::string body = nycdesk::protocol::EncodeUnlockServiceState(state);
    std::vector<std::uint8_t> framed;
    if (!IsOk(nycdesk::transport::AppendFrame(
            MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()), &framed))) {
      return;
    }
    (void)socket.Send(MakeSpan(framed.data(), framed.size()));
  }

  nycdesk::transport::Listener* listener_{nullptr};
  std::uint16_t port_{0};
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::vector<std::string> bodies_;
  std::vector<std::string> inputs_;
  std::vector<std::string> others_;
  std::uint32_t probes_{0};
  std::uint32_t heartbeats_{0};
  std::uint32_t media_injected_{0};
  std::uint32_t unknown_injected_{0};
  bool inject_pushes_{false};
};

}  // namespace

TEST(echo_probe_guard_client_emits_no_session_input) {
  ProbePeer peer;
  CHECK(peer.Start());
  if (peer.port() == 0) {
    return;
  }

  nycdesk::session::ClientConfig config{};
  std::snprintf(config.endpoint.host, sizeof(config.endpoint.host), "%s", "127.0.0.1");
  config.endpoint.port = peer.port();
  config.tls.enabled = false;
  config.count = kProbes;
  config.timeout_ms = kClientTimeoutMs;

  const Status status = nycdesk::session::RunClient(config);
  peer.Stop();

  // (1) 真的跑完了：否则下面两条都能被"一条都没发"满足。
  CHECK_EQ(static_cast<int>(status), static_cast<int>(Status::Ok));
  // (2) 好东西存在：探针确实发了，一条不少。
  CHECK_EQ(peer.probes(), kProbes);
  // (3) 坏东西不在：探针路径发出的每一条非空载荷都解码不出 session.input。
  if (!peer.inputs().empty()) {
    for (const std::string& input : peer.inputs()) {
      std::fprintf(stderr, "echo_probe: 回声路径发出了 session.input：%s\n", input.c_str());
    }
  }
  CHECK_EQ(peer.inputs().size(), static_cast<std::size_t>(0));
  // 非空载荷只允许是探针本身：出现第三种消息说明这条路径又在"顺手发"别的东西，
  // 而那正是下一次事故的入口。逐条打出来，免得红的时候还要重跑一遍才知道是什么。
  for (const std::string& other : peer.others()) {
    std::fprintf(stderr, "echo_probe: 回声路径发出了非探针消息：%s\n", other.c_str());
  }
  CHECK_EQ(peer.others().size(), static_cast<std::size_t>(0));
  CHECK_EQ(peer.bodies().size(), static_cast<std::size_t>(kProbes));

  std::fprintf(stdout, "echo_probe: captured=%zu probes=%u inputs=%zu others=%zu heartbeats=%u\n",
               peer.bodies().size(), peer.probes(), peer.inputs().size(), peer.others().size(),
               peer.heartbeats());
}

// ---------------------------------------------------------------------------
// NYCD-150：会话通道上「不是本探针回包」的消息不许把整轮打成失败
// ---------------------------------------------------------------------------
//
// 现场（2026-12-05）：CLI/桌面壳的 count 模式连上宿主后立刻退出，报
// `client: 探针回包无法解码（1220 字节）`。取证（临时 hex，取证后已删）：
//   02 00 01 00 | frame_id=0 | frag=0/66 | ts=0 | stream=0 | display=0 | 00 00 00 01 67 ...
// 即一条 **视频关键帧的 0 号分片**（20 字节媒体包头 + 1200 字节载荷 = 1220）。宿主在会话
// 一建立就无条件发首帧（`video_tx_frames == 0`），所以它不是新推送，而是**一直在第一条路上
// 就存在的流量**：改前只是靠「回包先到」赢了竞速。
//
// 三条断言，缺一不可：
//   1. 这一轮**跑完了**并收满 count 条（不是"什么都没跑"）；
//   2. 两个推送**确实被推过去过**（好东西存在，否则第 1 条会被"没注入"满足）；
//   3. 一条媒体分片 + 一条不认识的 JSON 推送都没有让客户端退出。
TEST(echo_probe_skips_media_and_unknown_pushes) {
  ProbePeer peer;
  CHECK(peer.Start());
  if (peer.port() == 0) {
    return;
  }
  peer.InjectPushesBeforeReply(true);

  nycdesk::session::ClientConfig config{};
  std::snprintf(config.endpoint.host, sizeof(config.endpoint.host), "%s", "127.0.0.1");
  config.endpoint.port = peer.port();
  config.tls.enabled = false;
  config.count = kProbes;
  config.timeout_ms = kClientTimeoutMs;

  const Status status = nycdesk::session::RunClient(config);
  peer.Stop();

  std::fprintf(stdout, "echo_probe_push: status=%s probes=%u media=%u unknown=%u\n",
               nycdesk::StatusName(status), peer.probes(), peer.media_injected(),
               peer.unknown_injected());
  // (2) 先证明注入真的发生了：每次回包前各一条。
  CHECK_EQ(peer.media_injected(), kProbes);
  CHECK_EQ(peer.unknown_injected(), kProbes);
  CHECK_EQ(peer.probes(), kProbes);
  // (1)(3) 未知推送 = 跳过并计数，不是 Internal。
  CHECK_EQ(static_cast<int>(status), static_cast<int>(Status::Ok));
}
