// 「起一个进程内真宿主、跑一段、把它的 stdout 拿回来」这一套，收成一份（NYCD-135）。
//
// 为什么抽：host_black_frame_test.cpp 与 host_tick_span_test.cpp 各写了一份同样的搭台代码
// （StdoutCapture → InProcessHost::Start/Handshake → PumpUntil → Stop → Read），dup 门禁的
// 第二大块（110 token）就是它。两处真正不同的地方只有日志文件名和用例自己的 HostConfig。
//
// 分工：与 inproc_host_probe.hpp 一致 —— 本文件不认识任何捕获后端，也不认识断言，
// 只把「线程 + socket + 时钟 + stdout」接起来。会话本身仍是产品代码的 RunHost。
//
// 为什么握手码取自 config.require_code 而不是另收一个参数：那是宿主正在校验的那个码，
// 分成两个参数就多了一种「两处写得不一样」的失败，而那种失败看起来像 SRP 坏了。
//
// 为什么预算要自己给（video_duration_ms + grace）：宿主按 video_duration_ms 收工，这一段只
// 负责让会话活着；不推进通道，宿主会在 ~9s 后自己判死，那时用例看到的「结束」是链路超时，
// 不是它真正在等的那个事件。

#ifndef NYCDESK_TESTS_HOST_SESSION_HARNESS_HPP_
#define NYCDESK_TESTS_HOST_SESSION_HARNESS_HPP_

#include <cstdint>
#include <string>

#include "inproc_host_probe.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

namespace nycdesk {
namespace test {

/** 一段真宿主会话的结局：起没起来、握上手没有、宿主这一段 stdout 说了什么。 */
struct HostSession {
  bool started{false};
  bool handshook{false};
  std::string log;
};

/**
 * 按 config 跑一段真宿主会话（真 TCP、真 SRP、真会话循环），把 [out] 填好。
 *
 * [out] 是调用方的结构：用例常要多挂一两个自己的事实（例如后端的 acquires()），
 * 让它派生自 HostSession 再整块传进来，比结束后逐字段拷贝短，也不会漏拷一个字段。
 */
inline void RunHostSession(session::HostConfig config, const char* log_tag, HostSession* out,
                           std::uint32_t grace_ms = 600) {
  if (out == nullptr) {
    return;
  }
  StdoutCapture capture(TempLogPath(log_tag));
  if (capture.active()) {
    InProcessHost host;
    out->started = host.Start(config);
    if (out->started && host.channel() != nullptr) {
      out->handshook = host.Handshake(config.require_code);
      (void)PumpUntil(*host.channel(), host.clock(), config.video_duration_ms + grace_ms, nullptr);
    }
    host.Stop();
  }
  out->log = capture.Read();
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_HOST_SESSION_HARNESS_HPP_
