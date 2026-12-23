// 会话存活与自家卡死的看门狗：判活的节拍必须在会话循环**之外**。
//
// 从 host_runner.cpp 拆出（NYCD-372）：看门狗只读原子量、不碰会话线程的容器/指针，
// 单独成 TU 之后「哪几格是跨线程事实」在头文件里一眼可见。

#ifndef NYCDESK_SESSION_HOST_WATCHDOG_HPP_
#define NYCDESK_SESSION_HOST_WATCHDOG_HPP_

#include <atomic>
#include <cstdint>
#include <thread>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace session {

class HostWatchdog {
 public:
  HostWatchdog(const HostConfig& config, Clock& clock, transport::Channel& channel);
  ~HostWatchdog();
  HostWatchdog(const HostWatchdog&) = delete;
  HostWatchdog& operator=(const HostWatchdog&) = delete;

  void Start();
  void Stop();

  void NoteLoop(std::uint64_t now_ms);
  void NoteFrameId(std::uint64_t frame_id);
  void NoteQueues(std::uint64_t video_q, std::uint64_t tx_q);
  void NoteCapture(int capture_code);
  void NoteEncoder(int encoder_code);
  void NoteReceived(std::uint64_t bytes_received, std::uint64_t now_ms);

 private:
  void Run();

  const HostConfig& config_;
  Clock& clock_;
  transport::Channel& channel_;
  std::atomic<std::uint64_t> loop_ms_;
  std::atomic<std::uint64_t> peer_ms_;
  std::atomic<std::uint64_t> received_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> peer_ended_{false};
  // 心跳要读的几格（2026-12-12）：只放原子量，看门狗绝不碰会话线程的容器/指针。
  // capture 用 +1 编码：0 = 没有后端，n = CaptureLevel(n-1)。
  std::atomic<std::uint64_t> frame_id_{0};
  std::atomic<std::uint64_t> video_q_{0};
  std::atomic<std::uint64_t> tx_q_{0};
  std::atomic<int> capture_{0};
  std::atomic<int> encoder_{0};
  std::thread thread_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_WATCHDOG_HPP_
