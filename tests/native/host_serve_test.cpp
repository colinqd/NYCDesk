// 长驻宿主的**服务属性**：监听在会话之间不关闭（NYCD-202）。
//
// 事故事实：直连的第一次连接与第二次连接之间只隔「有没有确认框」——
// 已信任地址不再弹窗，探测（只看证书的 TLS 握手）一结束就立刻拨会话，于是那第二条 TCP
// 落在上一场会话的收尾窗口里。旧实现每条会话结束都会 closesocket(listener)，并在失败后
// 先睡 200ms 起翻倍的退避再重开，排队中的第二条连接直接被 RST，客户端看到
// `SSLHandshakeException: connection closed` / `Connection refused`。
//
// 这条用例只钉一个**结构事实**：第一场会话（这里用一条连上就关的探测连接代表）结束后
// 30ms，同一个端口仍然能把第二条连接接进 backlog。旧实现里那 30ms 落在关端口+退避的窗口里。

#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <thread>

#include "mini_test.hpp"
#include "stdout_capture.hpp"
#include "encoder_stub.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::HostConfig;
using nycdesk::session::RunHostServe;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::Socket;

std::uint16_t ReserveFreePort() {
  Listener* probe = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &probe)) || probe == nullptr) {
    return 0;
  }
  const std::uint16_t port = probe->bound_port();
  probe->Close();
  delete probe;
  return port;
}

Endpoint Loopback(std::uint16_t port) {
  Endpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  return endpoint;
}

Socket* DialOnce(const Endpoint& endpoint, std::uint32_t timeout_ms) {
  Socket* socket = nullptr;
  const Status dialed = nycdesk::transport::Dial(endpoint, timeout_ms, &socket);
  if (!nycdesk::IsOk(dialed)) {
    if (socket != nullptr) {
      socket->Close();
      delete socket;
    }
    return nullptr;
  }
  return socket;
}

}  // namespace

// COL-242（第三轮）：兜底窗口必须由心跳窗口推出，不是一个与心跳无关的魔法数。
//
// 判据：同一组心跳常量推导出的窗口必须跟着心跳走。下面第二、三条就是坏输入对照——
// 把实现改回写死的 12000，它们会红。
TEST(host_peer_silent_window_follows_heartbeat) {
  using nycdesk::session::HostConfig;
  using nycdesk::session::PeerSilentWindowMs;
  // 协议默认 3000ms × 3 次 + 一个心跳周期 = 12000ms（现场切网后 12 秒收敛）。
  CHECK_EQ(PeerSilentWindowMs(3000, 3), 12000u);
  // 心跳窗口变了，兜底窗口必须跟着变。
  CHECK_EQ(PeerSilentWindowMs(200, 3), 800u);
  CHECK_EQ(PeerSilentWindowMs(500, 5), 3000u);
  // 0 次容错与传输层同一口径：按 1 次算，不是"永不超时"。
  CHECK_EQ(PeerSilentWindowMs(1000, 0), 2000u);
  // 默认不再单独存一个数：没设置时由 channel 心跳推出，改心跳就改窗口。
  HostConfig config;
  CHECK(!config.peer_silent_ms.has_value());
  CHECK_EQ(config.PeerSilentLimit(), 12000u);
  config.channel.heartbeat_ms = 250;
  config.channel.heartbeat_miss = 4;
  CHECK_EQ(config.PeerSilentLimit(), 1250u);
}

TEST(host_serve_listener_survives_between_sessions) {
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    return;
  }
  HostConfig config;
  std::strncpy(config.bind_addr, "127.0.0.1", sizeof(config.bind_addr) - 1);
  config.port = port;
  config.print_port = false;
  config.echo_only = true;
  config.require_code = "310002";
  config.allow_unauthenticated = false;
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> result{Status::Internal};
  std::thread host([&config, &result]() { result.store(RunHostServe(config, true, 2000)); });

  const Endpoint endpoint = Loopback(port);
  Socket* probe = nullptr;
  for (int attempt = 0; attempt < 60 && probe == nullptr; ++attempt) {
    probe = DialOnce(endpoint, 100);
    if (probe == nullptr) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(probe != nullptr);
  if (probe == nullptr) {
    stop.store(true);
    host.join();
    return;
  }
  // 探测连接：宿主把它记成一次「认证前离开」（session.cancelled），不是失败。旧实现
  // 从这里开始关监听、睡 200ms 退避；新实现只是回到同一个 listener 继续 Accept。
  probe->Close();
  delete probe;

  // 第二条连接 = App 的「已信任地址再连」：探测一关就立刻拨，不带任何人为延迟。
  // 两个失败形态都要抓：端口已经关 → Dial 不 Ok；连接排进了旧 listener 的 backlog 但
  // 监听随后被 closesocket → 内核回 RST，读第一拍拿到 IoError。所以除了 Dial，还要读一次。
  Socket* session = DialOnce(endpoint, 2000);
  CHECK(session != nullptr);
  if (session != nullptr) {
    (void)session->SetTimeout(1500, 1500);
    std::uint8_t byte = 0;
    std::size_t got = 0;
    const Status read = session->Recv(&byte, sizeof(byte), &got);
    // 宿主已接受这条连接、正在等 SRP hello：Recv 只能是 Timeout（安静地等）。
    // IoError / NotFound = 连接已经被对面关掉（旧实现的会话语义）。
    CHECK_EQ(read, Status::Timeout);
    session->Close();
    delete session;
  }
  // 先置停止位再收尾：宿主在会话循环的每一拍检查它，最后一场会话以 Ok 收工
  // （「外部要求停」本来就不是失败），于是 final status 也能钉住。
  stop.store(true);
  host.join();
  CHECK_EQ(result.load(), Status::Ok);
}

// COL-242：会话里对端彻底静默（切网络之后最常见的样子 —— socket 还在，一个字节都不来）。
//
// 钉的是**宿主自己那条判据**，所以传输层的心跳窗口在本用例里被挪到 30 分钟之外：
// 传输层的 9 秒静默判死一旦参与，用例就测不到宿主这一层了。
//
// 现场为什么必须有这一条（2026-12-10，pid=14956）：会话循环卡在 GDI 回退后的重配里，
// 对端的 FIN 早到了、socket 一直停在 CLOSE_WAIT，而唯一的判活（Pump 里的心跳超时）
// 跟采集/编码在同一条线程上 —— 循环不动，判死也就不动，界面全程写着「被控制中」。
TEST(host_serve_reclaims_session_when_peer_goes_silent) {
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    return;
  }
  HostConfig config;
  std::strncpy(config.bind_addr, "127.0.0.1", sizeof(config.bind_addr) - 1);
  config.port = port;
  config.print_port = false;
  config.echo_only = true;
  config.allow_unauthenticated = true;
  config.channel.heartbeat_ms = 600000;  // 传输层判死挪开：见本用例开头的说明
  config.channel.heartbeat_miss = 3;
  // 兜底窗口取公式的输出，不另写一个数：N = 200×4+200 = 1000ms。
  config.peer_silent_ms = nycdesk::session::PeerSilentWindowMs(200, 4);
  config.host_stall_exit_ms = 0;         // 卡死退出由壳负责，单测里关掉
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> result{Status::Internal};
  std::atomic<bool> finished{false};
  const Endpoint endpoint = Loopback(port);
  // serve=false：一场会话收工就返回，于是"宿主收工了没有"就变成一个可以直接读的事实。
  std::thread host([&config, &result, &finished]() {
    result.store(RunHostServe(config, false, 2000));
    finished.store(true);
  });

  Socket* peer = nullptr;
  for (int attempt = 0; attempt < 60 && peer == nullptr; ++attempt) {
    peer = DialOnce(endpoint, 100);
    if (peer == nullptr) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(peer != nullptr);
  if (peer == nullptr) {
    stop.store(true);
    host.join();
    return;
  }
  // 连上之后**不读不写、也不关**：这就是半开/对端已经消失的形状。
  // 预算 = N + 余量（2 秒）。写完这条预算再改实现：写死 12000 的看门狗在这里会红。
  const std::uint32_t budget_ms = *config.peer_silent_ms + 2000;
  const auto began = std::chrono::steady_clock::now();
  while (!finished.load() &&
         std::chrono::steady_clock::now() - began < std::chrono::milliseconds(budget_ms)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - began)
                              .count();
  // 先红后绿：没有宿主侧判据时这条会是 false（传输层那一侧被挪开了）。
  CHECK(finished.load());
  CHECK(elapsed_ms < static_cast<long long>(budget_ms));
  peer->Close();
  delete peer;
  stop.store(true);
  host.join();
}

// COL-242（2026-12-10）：对端静默只许**关掉那一场会话**，不许结束进程。
//
// 现场二次归因时最要紧的一条：壳记下的 `meta host exited code=-1` 有两种来源——
// 进程被外面杀掉（TerminateProcess 读作 -1），或者进程内 `std::_Exit(70)` 的看门狗。
// 两者在日志里长得一样，所以必须有一条用例把后半句钉死：长驻宿主里挂着一个静默对端，
// 判活到点之后宿主仍然是**活的、仍在 Accept、仍在等 SRP hello**。
//
// 现有 `host_serve_reclaims_session_when_peer_goes_silent` 钉的是 serve=false 那一场会收工；
// 这条钉的是长驻形态：收工之后还得继续服务，而且进程不许退出。
TEST(host_serve_reclaims_silent_peer_without_exiting) {
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    return;
  }
  HostConfig config;
  std::strncpy(config.bind_addr, "127.0.0.1", sizeof(config.bind_addr) - 1);
  config.port = port;
  config.print_port = false;
  config.echo_only = true;
  // 免认证：要走到**会话循环**里去（看门狗建在那里），而 SRP 之前的等待不属于会话。
  config.allow_unauthenticated = true;
  config.channel.heartbeat_ms = 600000;  // 传输层判死挪开：这里量的是宿主侧判据
  config.peer_silent_ms = 150;
  config.host_stall_exit_ms = 0;         // 卡死退出由壳负责，本用例只钉"静默不结束进程"
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> result{Status::Internal};
  std::atomic<bool> finished{false};
  std::thread host([&config, &result, &finished]() {
    result.store(RunHostServe(config, true, 100));
    finished.store(true);
  });
  const Endpoint endpoint = Loopback(port);
  Socket* silent = nullptr;
  for (int attempt = 0; attempt < 60 && silent == nullptr; ++attempt) {
    silent = DialOnce(endpoint, 100);
    if (silent == nullptr) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(silent != nullptr);
  if (silent == nullptr) {
    stop.store(true);
    host.join();
    return;
  }
  // 连上之后不读不写也不关：判活到点后宿主应当关掉这一场，然后回来继续 Accept。
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  CHECK(!finished.load());
  silent->Close();
  delete silent;

  Socket* next = nullptr;
  for (int attempt = 0; attempt < 40 && next == nullptr; ++attempt) {
    next = DialOnce(endpoint, 200);
    if (next == nullptr) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(next != nullptr);
  if (next != nullptr) {
    (void)next->SetTimeout(1500, 1500);
    std::uint8_t byte = 0;
    std::size_t got = 0;
    // 读得到东西（免认证下宿主直接开讲）或安静地等着，都是"这条连接被**宿主**接住了"；
    // IoError / NotFound 才是"对面已经关了"——那种时候端口多半只是内核 backlog 里的残影。
    const Status read = next->Recv(&byte, sizeof(byte), &got);
    CHECK(read == Status::Ok || read == Status::Timeout);
    next->Close();
    delete next;
  }
  stop.store(true);
  host.join();
  CHECK_EQ(result.load(), Status::Ok);
}

// 启动顺序（2026-12-12 现场 pid 10208）：`port=7812` 先于第一次编码器激活 4 秒打印，
// 端口已经在内核 backlog 里接受 TCP 却没有线程做握手，客户端只能撞 2 秒读超时。
// 这条用例钉的是**结构事实**：预热的结论行必须先于监听横幅出现 —— 端口对外可用时，
// 那条最贵的初始化（DLL 加载 / MFT 枚举 / 软件编码器初始化）已经付完了。
//
// 两条分支都要验（Captain 2026-12-12 点出的 low）：只验"编码器建不起来"时，把预热改成
// 异步、或让它永远走失败分支，用例照样绿。所以下面用测试替身开关把"建得起来"那条也跑一遍。
namespace {

std::string RunWarmupCase(bool encoder_available, const char* log_tag) {
  const std::uint16_t port = ReserveFreePort();
  if (port == 0) {
    return std::string();
  }
  nycdesk::test::SetStubEncoderAvailable(encoder_available);
  HostConfig config;
  std::strncpy(config.bind_addr, "127.0.0.1", sizeof(config.bind_addr) - 1);
  config.port = port;
  config.print_port = true;
  config.echo_only = true;
  config.require_code = "310002";
  config.video = true;
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> result{Status::Internal};
  const std::string log_path = nycdesk::test::TempLogPath(log_tag);
  nycdesk::test::StdoutCapture capture(log_path);
  std::thread host([&config, &result]() { result.store(RunHostServe(config, true, 2000)); });

  // 不靠 sleep 猜时序：轮询宿主自己的输出。看到 `port=` 就说明预热那段已经跑完。
  for (int attempt = 0; attempt < 300; ++attempt) {
    std::ifstream peek(log_path, std::ios::binary);
    const std::string sofar((std::istreambuf_iterator<char>(peek)),
                            std::istreambuf_iterator<char>());
    if (sofar.find("port=") != std::string::npos) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  // 监听已 arm：拨一次让 Accept 返回，否则停不下来。
  Socket* probe = DialOnce(Loopback(port), 500);
  if (probe != nullptr) {
    probe->Close();
    delete probe;
  }
  stop.store(true);
  host.join();
  nycdesk::test::SetStubEncoderAvailable(false);
  return capture.Read();
}

}  // namespace

TEST(host_serve_warmup_completes_before_listener_arms) {
  for (const bool available : {false, true}) {
    const std::string full = RunWarmupCase(available, available ? "serve_warmup_ok" : "serve_warmup_fail");
    const std::size_t warm = full.find("host_warmup ");
    const std::size_t banner = full.find("port=");
    CHECK(warm != std::string::npos);
    CHECK(banner != std::string::npos);
    CHECK(warm < banner);
    CHECK(full.find(available ? "host_warmup video=1 encoder=ok"
                              : "host_warmup video=1 encoder=none") != std::string::npos);
  }
}
