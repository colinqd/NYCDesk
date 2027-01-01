// W2.3：peer 单二进制 —— host/client 合一个可执行文件，`--both` 做同进程自连回环。
//
// 这里只做「命令行 → runner 配置」的翻译；会话/传输/协议全部复用 common 的 runner。
// `--both` 的实现方式是「宿主线程 + 本线程客户端」：先起监听，再自连；
// 端口固定时监听就绪与拨号之间的竞态由 channel 自己的退避重拨吸收（不需要猜端口、也不需要 sleep）。
//
// `--both` 的判据：两边 runner 都返回 Ok（客户端 8 条输入全部按序收回声），
// 然后打印脚本约定的 `handshake ok`。它证明的是 TCP 建链 + 协议回声闭环，
// **不证明** TLS/pin 或跨机路径 —— 那两条不在这个二进制的职责内。

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "args.hpp"
#if defined(_WIN32)
#include "precise_sleep.hpp"
#endif
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/host_runner.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::peer::PeerMode;
using nycdesk::peer::PeerOptions;

// 自连发多少条：足够覆盖「编码 → 发送 → 解码 → 回声」且不让脚本跑太久。
constexpr std::uint32_t kPeerMessageCount = 8;
constexpr std::uint32_t kPeerTimeoutMs = 15000;
// --both 的整体看门狗必须比客户端超时更晚触发：正常路径永远先被 join 结束，
// 只有「客户端失败但宿主卡在 Accept」这种错误路径才会走到这里。
constexpr int kBothWatchdogSeconds = 18;

void CopyText(char* dest, std::size_t capacity, const std::string& text) {
  if (capacity == 0) {
    return;
  }
  std::size_t length = text.size();
  if (length >= capacity) {
    length = capacity - 1;
  }
  for (std::size_t index = 0; index < length; ++index) {
    dest[index] = text[index];
  }
  dest[length] = '\0';
}

nycdesk::session::HostConfig MakeHostConfig(const PeerOptions& options, std::uint32_t max_messages) {
  nycdesk::session::HostConfig config;
  CopyText(config.bind_addr, sizeof(config.bind_addr), options.address);
  config.port = options.port;
  config.echo = true;       // 回声是闭环判据：解出 Input 再编回去
  config.echo_only = true;  // 自动化/自检路径绝不注入本机键鼠
  config.max_messages = max_messages;
  config.print_port = true;
#if defined(_WIN32)
  // 与 host/main.cpp 同一注入点（NYCD-511 L2）；当前 peer 不启用视频，空闲仍走 sleep_for。
  config.sleep_ms = &nycdesk::media::win::PreciseSleepMs;
#endif
  // 回环自测不认证，而且**必须显式说出来**（2026-12-01，NYCD-82）：空 require_code 不再
  // 自动等于"跳过认证"。这里没有码可给——它验的是编解码闭环，不是身份——所以直接置位，
  // 让 `auth mode=unauthenticated` 出现在日志里，而不是靠"没看到 srp_ok"去猜。
  config.allow_unauthenticated = true;
  return config;
}

nycdesk::session::ClientConfig MakeClientConfig(const PeerOptions& options) {
  nycdesk::session::ClientConfig config;
  CopyText(config.endpoint.host, sizeof(config.endpoint.host), options.address);
  config.endpoint.port = options.port;
  config.count = kPeerMessageCount;
  config.timeout_ms = kPeerTimeoutMs;
  // 宿主侧（MakeHostConfig）没有 tls_identity，会话通道是明文；客户端默认开 TLS，
  // 不关掉就会在拨号前被 SessionTlsConfigError 拒绝（既没 pin 也没配对码）。
  // peer 验的是编解码闭环，TLS/pin 由 smoke-* 与 session_tls 用例覆盖。
  config.tls.enabled = false;
  return config;
}

int RunBoth(const PeerOptions& options) {
  std::atomic<bool> done{false};
  Status host_status = Status::Internal;

  std::thread watchdog([&done] {
    for (int tick = 0; tick < kBothWatchdogSeconds * 10 && !done.load(); ++tick) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!done.load()) {
      std::fprintf(stderr, "peer: --both 超时（%d s），强制退出\n", kBothWatchdogSeconds);
      std::_Exit(1);
    }
  });

  nycdesk::session::HostConfig host_config = MakeHostConfig(options, kPeerMessageCount);
  std::thread host_thread([&host_status, &host_config] {
    host_status = nycdesk::session::RunHost(host_config);
  });

  const Status client_status = nycdesk::session::RunClient(MakeClientConfig(options));
  host_thread.join();
  done.store(true);
  watchdog.join();

  if (!IsOk(host_status) || !IsOk(client_status)) {
    std::fprintf(stderr, "peer: --both 失败 host=%s client=%s\n", StatusName(host_status),
                 StatusName(client_status));
    return 1;
  }
  std::printf("handshake ok transport=tcp auth=none mode=both peer=%s:%u messages=%u\n",
              options.address.c_str(), static_cast<unsigned>(options.port), kPeerMessageCount);
  std::fflush(stdout);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const nycdesk::peer::ParseResult parsed = nycdesk::peer::ParseArgs(argc, argv);
  if (parsed.status == nycdesk::peer::ParseStatus::Help) {
    std::printf("%s", nycdesk::peer::UsageText());
    return 0;
  }
  if (parsed.status != nycdesk::peer::ParseStatus::Ok) {
    std::fprintf(stderr, "peer: %s\n", parsed.error.c_str());
    return 2;
  }

  const PeerOptions& options = parsed.options;
  if (options.mode == PeerMode::Both) {
    return RunBoth(options);
  }

  const bool listening = options.mode == PeerMode::Listen;
  const Status status =
      listening ? nycdesk::session::RunHost(MakeHostConfig(options, 0))
                : nycdesk::session::RunClient(MakeClientConfig(options));
  if (!IsOk(status)) {
    std::fprintf(stderr, "peer: 退出（%s）\n", StatusName(status));
    return 1;
  }
  if (!listening) {
    std::printf("handshake ok transport=tcp auth=none mode=connect peer=%s:%u messages=%u\n",
                options.address.c_str(), static_cast<unsigned>(options.port), kPeerMessageCount);
    std::fflush(stdout);
  }
  return 0;
}
