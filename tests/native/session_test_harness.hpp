// 会话级集成测试的公共夹具（MSVC 工程专用）。
//
// 为什么要有这份头文件：两个用例（session_tls 的握手矩阵、session_recovery 的故障恢复）
// 都要「起一个真 RunHost → 用真 socket 连进去 → 断言」，各自抄一份启动/收尾代码就是
// 同一段逻辑的第二份实现 —— dup 门禁（token 级复制检测）盯的正是这种。抽到一处之后，
// 「怎么起宿主」只有一份，两边的差异（TLS 身份、视频、采集后端）用 HostOptions 表达。
//
// 纪律：本文件只做夹具，不含任何产品逻辑；断言失败统一计数到 Failures()，由各用例的
// main 决定退出码。

#ifndef NYCDESK_WIN_MEDIA_TESTS_SESSION_TEST_HARNESS_HPP_
#define NYCDESK_WIN_MEDIA_TESTS_SESSION_TEST_HARNESS_HPP_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "check.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/media/interfaces.hpp"   // CaptureLevel 也从这里来（平台层不许直接 include capture_ladder.hpp，边界规则②）
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace session_test {

// 断言宏与失败计数统一来自 tests/support/check.hpp（dup 门禁量到的就是每家一份的 CHECK）。
// 这里只把名字带进本命名空间，既有的 session_test::Failures() 调用点不用改。
using test_support::Check;
using test_support::Failures;

inline std::uint64_t NowMs() { return SteadyNowMs(); }

// 端口 0 由内核分配，但 RunHost 不把端口回传（CLI 靠打印读日志）。借一次 OpenListener
// 探端口后立刻释放：同进程紧接着 bind，冲突概率极低，换来的是"测试不解析任何文本输出"。
inline std::uint16_t ReserveFreePort() {
  transport::Listener* probe = nullptr;
  if (!IsOk(transport::OpenListener("127.0.0.1", 0, &probe)) || probe == nullptr) {
    return 0;
  }
  const std::uint16_t port = probe->bound_port();
  probe->Close();
  delete probe;
  return port;
}

struct RunningHost {
  std::thread thread;
  std::atomic<bool> stop{false};
  transport::SessionTlsInfo info;
  Status status{Status::Internal};
  std::uint16_t port{0};
};

struct HostOptions {
  bool echo{false};
  bool echo_only{true};   // 自动化绝不注入本机键鼠
  bool video{false};
  std::uint16_t fps{30};
  std::uint32_t bitrate_kbps{4000};
  media::CaptureBackend* capture{nullptr};
  CaptureLevel preferred{CaptureLevel::GdiDesktop};
  std::vector<CaptureLevel> ladder;
  transport::TlsServerIdentity* tls_identity{nullptr};
  std::uint32_t tls_handshake_timeout_ms{5000};
  std::uint32_t punched_first_byte_ms{session::PunchedFirstByteWindowMs(3000)};
  // 打洞回调原样交给 RunHost：需要真 UDP 的用例（p2p_tls）在这里注入，
  // 其余用例留空就走默认的直连腿。
  session::HostConfig::UdpPunchSource udp_punch;
  // 非空 = 强制 SRP-6a 配对（空 require_code 不再等于"跳过认证"，见 HostConfig 的注释）。
  // 会话 pin 可选之后，它就是"另一头"：没有它，空 pin 的会话就没有任何身份判据。
  std::string require_code;
};

inline std::unique_ptr<RunningHost> StartHost(const HostOptions& options, std::uint16_t port) {
  auto host = std::make_unique<RunningHost>();
  host->port = port;
  session::HostConfig config;
  std::snprintf(config.bind_addr, sizeof(config.bind_addr), "127.0.0.1");
  config.port = port;
  config.echo = options.echo;
  config.echo_only = options.echo_only;
  config.video = options.video;
  config.video_fps = options.fps;
  config.video_bitrate_kbps = options.bitrate_kbps;
  config.capture = options.capture;
  config.capture_preferred = options.preferred;
  config.capture_ladder = options.ladder;
  config.print_port = false;
  config.tls_identity = options.tls_identity;
  config.tls_handshake_timeout_ms = options.tls_handshake_timeout_ms;
  config.punched_first_byte_ms = options.punched_first_byte_ms;
  config.udp_punch = options.udp_punch;
  config.tls_info = &host->info;
  config.stop_requested = &host->stop;
  // 夹具**必须显式表态**认证方式（2026-12-01，NYCD-82）：空 require_code 不再自动等于
  // "跳过认证"。默认（没给码）直说"我知道我在做什么"；给了码就按 SRP 走。
  config.require_code = options.require_code;
  config.allow_unauthenticated = true;
  if (!config.require_code.empty()) {
    // 给了码就按 SRP 走：夹具的默认口径（不认证）只对没给码的用例成立。
    config.allow_unauthenticated = false;
  }
  RunningHost* raw = host.get();
  raw->thread = std::thread([raw, config]() { raw->status = session::RunHost(config); });
  return host;
}

inline void StopHost(std::unique_ptr<RunningHost>& host) {
  if (!host) {
    return;
  }
  host->stop.store(true);
  if (host->thread.joinable()) {
    host->thread.join();
  }
}

}  // namespace session_test
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TESTS_SESSION_TEST_HARNESS_HPP_
