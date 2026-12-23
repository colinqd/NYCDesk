// 会话存活与自家卡死的看门狗实现（从 host_runner.cpp 拆出，NYCD-372）。

#include "host_watchdog.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "host_runner_internal.hpp"
#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace session {

HostWatchdog::HostWatchdog(const HostConfig& config, Clock& clock, transport::Channel& channel)
    : config_(config),
      clock_(clock),
      channel_(channel),
      loop_ms_(NowMs(clock)),
      peer_ms_(NowMs(clock)) {}

HostWatchdog::~HostWatchdog() { Stop(); }

void HostWatchdog::Start() {
  if (thread_.joinable()) {
    return;
  }
  thread_ = std::thread([this] { Run(); });
}

void HostWatchdog::Stop() {
  stop_.store(true);
  if (thread_.joinable()) {
    thread_.join();
  }
}

void HostWatchdog::NoteLoop(std::uint64_t now_ms) { loop_ms_.store(now_ms); }

void HostWatchdog::NoteFrameId(std::uint64_t frame_id) { frame_id_.store(frame_id); }

void HostWatchdog::NoteQueues(std::uint64_t video_q, std::uint64_t tx_q) {
  video_q_.store(video_q);
  tx_q_.store(tx_q);
}

void HostWatchdog::NoteCapture(int capture_code) { capture_.store(capture_code); }

void HostWatchdog::NoteEncoder(int encoder_code) { encoder_.store(encoder_code); }

void HostWatchdog::NoteReceived(std::uint64_t bytes_received, std::uint64_t now_ms) {
  if (bytes_received != received_.load()) {
    received_.store(bytes_received);
    peer_ms_.store(now_ms);
  }
}

void HostWatchdog::Run() {
  const std::uint32_t silent_limit = config_.PeerSilentLimit();
  const std::uint32_t stall_limit = config_.host_stall_exit_ms;
  if (silent_limit == 0 && stall_limit == 0) {
    return;
  }
  // 每 5 秒一行心跳：**这条线程不参与会话循环**，所以循环卡死时它还在打 —— 这正是
  // 15:00 那次现场缺的东西（进程冻结 4 分钟，外面只看得到"端口还在 listen"）。
  // 心跳不读会话线程的容器/指针，只读上面那几格原子量；读到的 frame_id 最多比现实晚一拍。
  std::uint64_t next_heartbeat_ms = 0;
  while (!stop_.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (stop_.load()) {
      break;
    }
    const std::uint64_t now = NowMs(clock_);
    const std::uint64_t loop_ms = loop_ms_.load();
    const std::uint64_t peer_ms = peer_ms_.load();
    const std::uint64_t loop_idle = now >= loop_ms ? now - loop_ms : 0;
    const std::uint64_t peer_idle = now >= peer_ms ? now - peer_ms : 0;
    if (now >= next_heartbeat_ms) {
      next_heartbeat_ms = now + 5000ull;
      const int capture_code = capture_.load();
      const int encoder_code = encoder_.load();
      std::printf(
          "host_heartbeat state=session loop_idle_ms=%llu peer_idle_ms=%llu frame_id=%llu "
          "video_q=%llu tx_q=%llu capture=%s encoder=%s\n",
          static_cast<unsigned long long>(loop_idle),
          static_cast<unsigned long long>(peer_idle),
          static_cast<unsigned long long>(frame_id_.load()),
          static_cast<unsigned long long>(video_q_.load()),
          static_cast<unsigned long long>(tx_q_.load()),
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
    if (silent_limit != 0 && peer_idle >= silent_limit && !peer_ended_.exchange(true)) {
      std::printf("session.end reason=peer_silent silent_ms=%llu loop_idle_ms=%llu\n",
                  static_cast<unsigned long long>(peer_idle),
                  static_cast<unsigned long long>(loop_idle));
      std::fflush(stdout);
      channel_.Close();
    }
  }
}

}  // namespace session
}  // namespace nycdesk
