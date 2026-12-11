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

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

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

/** 只等会话用的最小宿主配置：给定配对码与停止信号，其它一律取默认。
 *
 * 为什么用配对码而不是 allow_unauthenticated：authgate 要求"不认证"的每一处都有白名单
 * 理由，而"等一会儿会话"这种用例本来就不需要它 —— 只要宿主肯起监听就够了。
 */
inline session::HostConfig WaitingHostConfig(const char* pair_code, std::atomic<bool>* stop) {
  session::HostConfig config;
  config.require_code = pair_code;
  config.echo_only = true;
  config.stop_requested = stop;
  return config;
}

/**
 * 起一个进程内宿主，把 [body] 放在"宿主正在等会话"的那段时间里跑（它拿到捕获文件路径，
 * 用 [WaitForLogLine] 等一个事实再收工）。返回宿主这段 stdout 的全文。
 *
 * 与 [RunHostForMs] 的分工：那个按**时间**收工（等会话的空转）；这个按**事实**收工
 * （"中继那条腿已经建起来了"就放手），所以它不与宿主的轮询节拍赛跑。
 * [body] 必须自己置 stop —— 否则 join 会一直等下去。
 */
template <typename Body>
inline std::string RunHostWhile(session::HostConfig config, const char* log_tag, Body body) {
  const std::string path = TempLogPath(log_tag);
  StdoutCapture capture(path);
  std::thread host([config]() { (void)session::RunHost(config); });
  body(path);
  host.join();
  return capture.Read();
}

/**
 * 起一个进程内宿主跑 [budget_ms]，到点置 [stop] 再 join，把宿主这一段 stdout 拿回来。
 *
 * 与 [RunHostSession] 的分工：那个要一个**客户端**陪跑（握手 + 推通道）；这里只关心"宿主在
 * 等会话这段时间做了什么"，没有客户端就该看到的东西（哪条腿先成、取没取到票）。
 */
inline std::string RunHostForMs(session::HostConfig config, const char* log_tag,
                                std::uint32_t budget_ms, std::atomic<bool>* stop) {
  StdoutCapture capture(TempLogPath(log_tag));
  std::thread host([config]() { (void)session::RunHost(config); });
  std::this_thread::sleep_for(std::chrono::milliseconds(budget_ms));
  if (stop != nullptr) {
    stop->store(true);
  }
  host.join();
  return capture.Read();
}

/**
 * 起一个进程内宿主，等 [done] 说"这次要看的事实都出现了"（或 [budget_ms] 用完）再收工。
 *
 * 为什么按事实收工而不是按毫秒：宿主的轮询节拍由它自己的线程决定，2 核 runner 上 800ms
 * 里可能只跑一拍 —— 于是"它确实轮询过 N 次"这条前提会以"机器慢"的方式假红（COL-257）。
 * 判据本来就该是"它确实轮询过"，而不是"它在 800ms 内轮询过"。
 * [budget_ms] 只是卡死护栏：宽到只有真挂住才会打满，[satisfied] 会把它和"看到了"分开。
 *
 * 与 [RunHostForMs] 的分工：那个还留在需要"一段固定时长的空转"的用法上；新用例一律
 * 用这个 —— 按毫秒收工等于把用例的成败绑在机器速度上。
 */
struct HostRun {
  std::string log;
  std::uint64_t elapsed_ms{0};
  bool satisfied{false};
};

template <typename Done>
inline HostRun RunHostUntil(session::HostConfig config, const char* log_tag, Done done,
                            std::uint32_t budget_ms, std::atomic<bool>* stop) {
  StdoutCapture capture(TempLogPath(log_tag));
  const auto began = std::chrono::steady_clock::now();
  std::thread host([config]() { (void)session::RunHost(config); });
  HostRun run;
  while (std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - began)
             .count() < static_cast<long long>(budget_ms)) {
    if (done()) {
      run.satisfied = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (stop != nullptr) {
    stop->store(true);
  }
  host.join();
  run.elapsed_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began)
          .count());
  run.log = capture.Read();
  return run;
}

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
