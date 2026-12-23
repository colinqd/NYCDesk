// 进程内宿主：在测试进程里跑**真的** RunHost（独立线程）+ 一条已握手的主控端连接。
//
// 为什么抽出来：只要用例要观测"宿主这一侧的一个事实"（编码器收到多大、ack 报了什么、
// 会话怎么收尾），就必须真跑 RunHost —— 但"起线程 / 拿空闲端口 / 拨号 / 握手 / 收工"
// 这套脚手架与用例本身无关。各写一份的代价是双份（改语义时另一份不知道），而且 dup 门禁
// 会把第二份算成新增重复。
//
// 分工：**会话层的产品代码**（RunHost / PeerSession / SRP）在这里一行都不重写，本文件只
// 负责把"线程 + socket + 时钟"接起来。要不要插桩（记录型编码器、记录型缩放器）由调用方
// 通过 HostConfig 决定，本文件不认识任何 fixture。

#ifndef NYCDESK_TESTS_INPROC_HOST_PROBE_HPP_
#define NYCDESK_TESTS_INPROC_HOST_PROBE_HPP_

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"
#include "session_probe.hpp"

namespace nycdesk {
namespace test {

class InProcessHost {
 public:
  InProcessHost() = default;
  ~InProcessHost() { Stop(); }
  InProcessHost(const InProcessHost&) = delete;
  InProcessHost& operator=(const InProcessHost&) = delete;

  /**
   * 起宿主。config.port 会被覆盖成内核刚腾出来的端口（RunHost 只在 stdout 报真实端口，
   * 进程内读自己的 stdout 会把用例输出一起吞掉）。
   */
  bool Start(session::HostConfig config) {
    const std::uint16_t port = ReserveFreePort();
    if (port == 0) {
      std::fprintf(stderr, "inproc_host: 无法从内核要到空闲端口\n");
      return false;
    }
    config.port = port;
    config.stop_requested = stop_requested_.get();
    host_ = std::thread([this, config]() {
      const Status ran = session::RunHost(config);
      host_status_.store(static_cast<int>(ran));
      host_finished_.store(true);
      if (!IsOk(ran)) {
        std::fprintf(stderr, "inproc_host: RunHost 返回 %s\n", StatusName(ran));
      }
    });

    transport::Endpoint endpoint{};
    std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
    endpoint.port = port;
    transport::Socket* raw = nullptr;
    if (!IsOk(DialWithRetry(endpoint, 10000, &raw))) {
      std::fprintf(stderr, "inproc_host: 连不上宿主 127.0.0.1:%u\n", port);
      return false;
    }
    channel_ = MakeOpenChannel(std::unique_ptr<transport::Socket>(raw), clock_);
    if (channel_ == nullptr) {
      std::fprintf(stderr, "inproc_host: 通道没有进入 Open\n");
      return false;
    }
    return true;
  }

  /** 跑一次真 SRP（不是"声明不认证"那条捷径）。 */
  bool Handshake(std::string_view pair_code, std::uint32_t timeout_ms = 5000) {
    if (channel_ == nullptr) {
      return false;
    }
    const session::SrpOutcome outcome =
        session::RunClientHandshake(*channel_, clock_, pair_code, timeout_ms);
    if (outcome != session::SrpOutcome::Ok) {
      std::fprintf(stderr, "inproc_host: SRP 握手失败（%d）\n", static_cast<int>(outcome));
      return false;
    }
    return true;
  }

  transport::Channel* channel() { return channel_.get(); }
  Clock& clock() { return clock_; }
  // 宿主线程是否已经返回，以及 RunHost 的最终状态（用于断言 --send-file 等 CLI 口径）。
  bool host_finished() const { return host_finished_.load(); }
  Status host_status() const { return static_cast<Status>(host_status_.load()); }

  void Stop() {
    if (stop_requested_ != nullptr) {
      stop_requested_->store(true);
    }
    // 让通道也关掉：宿主主循环的下一拍就会看到 stop_requested 并走正常收工路径。
    if (channel_ != nullptr) {
      channel_->Close();
      channel_.reset();
    }
    if (host_.joinable()) {
      host_.join();
    }
  }

 private:
  SteadyClock clock_;
  std::unique_ptr<transport::Channel> channel_;
  std::thread host_;
  std::atomic<bool> host_finished_{false};
  std::atomic<int> host_status_{static_cast<int>(Status::Internal)};
  std::shared_ptr<std::atomic<bool>> stop_requested_ = std::make_shared<std::atomic<bool>>(false);
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_INPROC_HOST_PROBE_HPP_
