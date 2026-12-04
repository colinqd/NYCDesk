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
      ReplyState(socket, probe.seq);
      return;
    }
    others_.emplace_back(std::string(body));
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
