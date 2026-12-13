// P2P 打洞腿的会话 TLS 验收（MSVC 专用）。
//
// 为什么单独一个文件、且仍由 win_media 的 CMake 编译：MinGW 工程只有
// `tests/support/tls_stub.cpp`（CreateTlsProvider 返回 NotSupported），没有 Schannel
// 服务端；在那里"打开 TLS"只会得到 NotSupported，测不到真握手。文件放在 tests/native
// 只是为了让平台层 LOC 预算只量产品平台目录；编译目标仍是 win_media 的 p2p_tls_test。
//
// 每一条用例都让**真 RunHost + 真 RunClient** 走真回环 UDP 打洞（LoopbackPunch），
// 然后在打洞交出的同一条流上跑会话 TLS。坏输入直接包在流上：
//   * 错 pin：客户端拿到 PinMismatch，不许变成超时，更不许退回明文；
//   * 篡改：翻掉 TLS 记录里的一个字节，握手/读必须失败，不能"继续读"；
//   * 重放：把宿主读到的一段字节再喂一次，TLS 记录序号必须拒绝它。
// 这三条先红后绿的做法与证据在 reports/NYCD-246.md。
//
// 用法：默认跑四条；`--control` 去掉篡改/重放这两种坏输入（用来证明那两条断言真的会红，
// 而不是"永远绿"的摆设）；`--ok` 只跑正向（调台架时用）。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// stdout_capture.hpp 的 _open 在 /W4 /WX 下是 C4996；这是测试夹具，不是产品代码。
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "check.hpp"
#include "forwarding_socket.hpp"
#include "loopback_punch.hpp"
#include "punch_rendezvous.hpp"
#include "session_test_harness.hpp"
#include "stdout_capture.hpp"
#include "wsa_guard.hpp"

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

namespace session = nycdesk::session;
namespace transport = nycdesk::transport;

using nycdesk::ByteSpan;
using nycdesk::Status;

constexpr const char* kCode = "16416416";
// 用例只声明**一个数**：会话建立总预算。四个窗口（打洞 / SRP / 会话 TLS / 对端首字节）
// 全部由 session_budget.hpp 从它派生，本文件里不再出现任何一个窗口的绝对值 ——
// 断言也只跟着"路径与结局"走，不跟着毫秒数走（NYCD-250）。
// 预算给到 30s 的理由：CI 的 2 核 runner 上打洞实测跑过 9.2s，窗口必须能容纳这个量级；
// 它是**卡死护栏**，不是成功判据（成功判据见 p2p_host_link 的"两端都到齐"事件）。
constexpr std::uint32_t kSessionBudgetMs = 30000;
const session::SessionBudget kBudget = session::SessionBudget::FromMs(kSessionBudgetMs);

// 一对**已经打通**的回环 UDP 可靠流（不跑探测）：用来人为拖慢某一段。
// ticket 两端必须相同，否则每一片都被当外来包丢掉。
constexpr std::uint64_t kPairTicket = 0x25025025ULL;

struct PairedUdpStreams {
  std::unique_ptr<transport::Socket> host_side;
  std::unique_ptr<transport::Socket> client_side;
  transport::UdpAddress host_addr{};
  transport::UdpAddress client_addr{};
};

PairedUdpStreams MakePairedUdpStreams(nycdesk::Clock& clock) {
  PairedUdpStreams pair;
  transport::UdpSocket* host_raw = nullptr;
  transport::UdpSocket* client_raw = nullptr;
  if (!nycdesk::IsOk(transport::OpenUdpSocket("127.0.0.1", 0, &host_raw)) || host_raw == nullptr) {
    return pair;
  }
  std::unique_ptr<transport::UdpSocket> host_socket(host_raw);
  if (!nycdesk::IsOk(transport::OpenUdpSocket("127.0.0.1", 0, &client_raw)) ||
      client_raw == nullptr) {
    return pair;
  }
  std::unique_ptr<transport::UdpSocket> client_socket(client_raw);
  std::snprintf(pair.host_addr.host, sizeof(pair.host_addr.host), "%s", "127.0.0.1");
  pair.host_addr.port = host_socket->bound_port();
  std::snprintf(pair.client_addr.host, sizeof(pair.client_addr.host), "%s", "127.0.0.1");
  pair.client_addr.port = client_socket->bound_port();
  transport::UdpStreamConfig stream_config;
  pair.host_side = transport::MakeUdpStreamSocket(std::move(host_socket), pair.client_addr,
                                                  kPairTicket, stream_config, clock);
  pair.client_side = transport::MakeUdpStreamSocket(std::move(client_socket), pair.host_addr,
                                                    kPairTicket, stream_config, clock);
  return pair;
}

// 把一个已打通的流原样转发，但在"写出去的第 N 个字节之后"翻一位。
//
// 为什么翻在字节阈值而不是第几次调用：TLS 的 ClientHello / Finished / 应用数据由
// 上层决定怎么切分，按调用次数翻是靠不住的；按"已经交出去的字节数"翻，才稳定落在
// 握手后半段或第一条应用记录上 —— 两种情况都必须被 AEAD 拒绝。
class TamperSocket final : public nycdesk::test::ForwardingSocket {
 public:
  TamperSocket(std::unique_ptr<transport::Socket> inner, std::uint64_t flip_after)
      : ForwardingSocket(std::move(inner)), flip_after_(flip_after) {}

  Status Send(ByteSpan data) override {
    std::vector<std::uint8_t> copy;
    bool flipped_now = false;
    const ByteSpan out = MaybeFlip(data, &copy, &flipped_now);
    const Status status = inner_->Send(out);
    if (nycdesk::IsOk(status)) {
      sent_ += data.size;
      if (flipped_now) {
        flipped_ = true;
      }
    }
    return status;
  }

  Status SendSome(ByteSpan data, std::size_t* sent) override {
    std::vector<std::uint8_t> copy;
    bool flipped_now = false;
    const ByteSpan out = MaybeFlip(data, &copy, &flipped_now);
    const Status status = inner_->SendSome(out, sent);
    if (nycdesk::IsOk(status) && sent != nullptr) {
      sent_ += *sent;
      // 只有翻过的那一段真的写出去才算数；写 0 字节时调用方会拿原数据重试。
      if (flipped_now && *sent > 0) {
        flipped_ = true;
      }
    }
    return status;
  }

 private:
  ByteSpan MaybeFlip(ByteSpan data, std::vector<std::uint8_t>* copy, bool* flipped_now) {
    *flipped_now = false;
    if (flipped_ || copy == nullptr || data.size == 0 || sent_ + data.size <= flip_after_) {
      return data;
    }
    copy->assign(data.data, data.data + data.size);
    // 翻这一块的第 0 字节：只要 SendSome 写出去 1 个字节，被翻的那一位就已经上线。
    (*copy)[0] ^= 0xFF;
    *flipped_now = true;
    return nycdesk::MakeSpan(copy->data(), copy->size());
  }

  std::uint64_t flip_after_{0};
  std::uint64_t sent_{0};
  bool flipped_{false};
};

// 把宿主读到的一段字节再喂一次：TLS 记录序号/密钥流必须拒绝重复记录。
class ReplaySocket final : public nycdesk::test::ForwardingSocket {
 public:
  ReplaySocket(std::unique_ptr<transport::Socket> inner, int replay_at)
      : ForwardingSocket(std::move(inner)), replay_at_(replay_at) {}

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (replay_pending_) {
      replay_pending_ = false;
      const std::size_t count = std::min(cap, last_.size());
      if (count > 0) {
        std::memcpy(out, last_.data(), count);
      }
      if (got != nullptr) {
        *got = count;
      }
      return count == 0 ? Status::IoError : Status::Ok;
    }
    const Status status = inner_->Recv(out, cap, got);
    if (nycdesk::IsOk(status) && got != nullptr && *got > 0) {
      last_.assign(static_cast<const std::uint8_t*>(out),
                   static_cast<const std::uint8_t*>(out) + *got);
      ++reads_;
      if (replay_at_ >= 0 && reads_ == replay_at_) {
        replay_pending_ = true;
      }
    }
    return status;
  }
 private:
  int replay_at_{-1};
  int reads_{0};
  bool replay_pending_{false};
  std::vector<std::uint8_t> last_;
};

struct CaseResult {
  Status client{Status::Internal};
  Status host{Status::Internal};
  std::string log;
  std::uint64_t elapsed_ms{0};
};

const char* Name(Status status) { return nycdesk::StatusName(status); }

// 一条用例的输入。窗口一律从 budget 取，这里没有"某个阶段的毫秒数"。
struct CaseOptions {
  const char* tag{"case"};
  bool wrong_pin{false};
  std::int64_t tamper_after{-1};  // < 0 = 不篡改
  int replay_at{-1};              // <= 0 = 不重放
  // > 0 = 用"对端打洞腿慢"的替身，不跑真探测：两端是一条真回环 UDP 可靠流，宿主当场交出
  // 它那一头、主控端拖这么久才交出另一头。CI 上「客户端打洞 9.2s、宿主早已交出流在等首字节」
  // 就是这个形状 —— 本端的窗口必须能覆盖对端的打洞，否则它把"对端还在打"读成"流不通"。
  std::uint32_t peer_punch_delay_ms{0};
  session::SessionBudget budget{kBudget};
};

// 一条完整用例：真宿主 + 真主控端 + 真回环 UDP + 真会话 TLS。
CaseResult RunCase(const CaseOptions& options) {
  const char* tag = options.tag;
  const bool wrong_pin = options.wrong_pin;
  const std::int64_t tamper_after = options.tamper_after;
  const int replay_at = options.replay_at;
  const std::uint32_t peer_delay_ms = options.peer_punch_delay_ms;
  auto rendezvous = std::make_shared<nycdesk::test::Rendezvous>();
  auto barrier = std::make_shared<nycdesk::test::PunchBarrier>();
  nycdesk::test::RendezvousExchange host_exchange(rendezvous, 0, "sess-164");
  nycdesk::test::RendezvousExchange client_exchange(rendezvous, 1, "sess-164");
  nycdesk::SteadyClock clock;

  nycdesk::transport::TlsServerIdentityOptions identity_options;
  nycdesk::transport::TlsServerIdentity* raw_identity = nullptr;
  const Status identity_status =
      nycdesk::transport::CreateTlsServerIdentity(identity_options, &raw_identity);
  CHECK(nycdesk::IsOk(identity_status) && raw_identity != nullptr);
  if (!nycdesk::IsOk(identity_status) || raw_identity == nullptr) {
    CaseResult failed;
    return failed;
  }
  std::unique_ptr<nycdesk::transport::TlsServerIdentity> identity(raw_identity);
  const std::string good_pin(identity->SpkiPin());
  CHECK(good_pin.size() == 64);
  const std::string client_pin = wrong_pin ? std::string(64, '0') : good_pin;

  // 拖慢替身的那两条流。std::unique_ptr 装进 shared_ptr 只是为了能被可拷贝的
  // std::function 捕获（打洞回调的契约就是可拷贝）。
  auto slow_host_side = std::make_shared<std::unique_ptr<transport::Socket>>();
  auto slow_client_side = std::make_shared<std::unique_ptr<transport::Socket>>();
  transport::UdpAddress slow_host_addr{};
  transport::UdpAddress slow_client_addr{};
  if (peer_delay_ms > 0) {
    PairedUdpStreams pair = MakePairedUdpStreams(clock);
    CHECK(pair.host_side != nullptr && pair.client_side != nullptr);
    if (pair.host_side == nullptr || pair.client_side == nullptr) {
      CaseResult unresolvable;
      return unresolvable;
    }
    *slow_host_side = std::move(pair.host_side);
    *slow_client_side = std::move(pair.client_side);
    slow_host_addr = pair.host_addr;
    slow_client_addr = pair.client_addr;
  }
  // 两端的 local/remote 是**反的**：这一行进的是会话级 `session_link=` 日志，写反了
  // 会让人以为"打洞打通的是反方向那条路"（NYCD-166 起这条日志就是复核的唯一依据）。
  const auto link_facts = [&](bool host_side, session::LinkFacts* facts) {
    if (facts == nullptr) {
      return;
    }
    facts->local = transport::UdpAddressText(host_side ? slow_host_addr : slow_client_addr);
    facts->remote = transport::UdpAddressText(host_side ? slow_client_addr : slow_host_addr);
    facts->rtt_ms = 1;
  };

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath(tag));
  nycdesk::session_test::HostOptions host_options;
  host_options.echo = true;
  host_options.tls_identity = identity.get();
  host_options.budget = options.budget;
  host_options.require_code = kCode;
  host_options.udp_punch = [&](const std::atomic<bool>* /*cancel*/,
                               std::unique_ptr<transport::Socket>* out, std::string* reason,
                               session::LinkFacts* facts) -> Status {
    if (peer_delay_ms > 0) {
      // 宿主这一头**当场**交：它已经打通了，正在等对端开口。
      if (*slow_host_side == nullptr) {
        return Status::NotFound;  // 之后没有对端再提交 punch_offer（正常的空轮询）
      }
      *out = std::move(*slow_host_side);
      link_facts(true, facts);
      return Status::Ok;
    }
    session::PunchWiringConfig punch =
        nycdesk::test::LoopbackPunch(barrier, options.budget.punch_ms);
    const Status status = session::RunPunchSource(session::PunchRole::kHost, host_exchange, punch,
                                                  clock, out, reason, facts);
    if (nycdesk::IsOk(status) && replay_at > 0 && out != nullptr && *out != nullptr) {
      *out = std::make_unique<ReplaySocket>(std::move(*out), replay_at);
    }
    return status;
  };
  auto host = nycdesk::session_test::StartHost(
      host_options, nycdesk::session_test::ReserveFreePort());

  nycdesk::session::ClientConfig client;
  std::snprintf(client.endpoint.host, sizeof(client.endpoint.host), "%s", "127.0.0.1");
  // 直连腿指向一个死端口：本用例只验打洞腿。给真端口时回环 TCP 会先赢，
  // 打洞线程在打洞窗口里被放弃，用例就变成了「直连也走 TLS」——那不是这里要证的。
  client.endpoint.port = 1;
  client.count = 4;
  client.budget = options.budget;
  client.timeout_ms = options.budget.total_ms;
  client.tls.enabled = true;
  client.tls.peer_spki_pin_sha256_hex = client_pin;
  client.srp_code = kCode;
  client.udp_punch = [&](const std::atomic<bool>* /*cancel*/,
                         std::unique_ptr<transport::Socket>* out, std::string* reason,
                         session::LinkFacts* facts) -> Status {
    if (peer_delay_ms > 0) {
      // 本端这一头**慢**：打洞腿把这一整段时间吃掉了（CI 上 9 秒的那个形状）。
      if (*slow_client_side == nullptr) {
        return Status::NotFound;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(peer_delay_ms));
      *out = std::move(*slow_client_side);
      link_facts(false, facts);
      return Status::Ok;
    }
    session::PunchWiringConfig punch =
        nycdesk::test::LoopbackPunch(barrier, options.budget.punch_ms);
    session::PunchAttempt attempt = session::RunPunchExchange(
        session::PunchRole::kClient, client_exchange, punch, clock,
        [](std::string_view line) {
          std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
        });
    if (attempt.outcome != session::PunchOutcome::kPunched || attempt.stream == nullptr) {
      if (reason != nullptr) {
        *reason = attempt.reason;
      }
      return Status::IoError;
    }
    std::unique_ptr<transport::Socket> stream = std::move(attempt.stream);
    if (tamper_after >= 0) {
      stream = std::make_unique<TamperSocket>(std::move(stream),
                                              static_cast<std::uint64_t>(tamper_after));
    }
    *out = std::move(stream);
    if (facts != nullptr) {
      *facts = session::PunchLinkFacts(attempt);
    }
    return Status::Ok;
  };

  CaseResult result;
  const auto began = std::chrono::steady_clock::now();
  result.client = nycdesk::session::RunClient(client);
  result.elapsed_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            began)
          .count());
  nycdesk::session_test::StopHost(host);
  result.host = host->status;
  result.log = capture.Read();
  return result;
}

void PrintCase(const char* name, const CaseResult& result) {
  std::printf("  case %s: client=%s host=%s elapsed_ms=%llu\n", name, Name(result.client),
              Name(result.host), static_cast<unsigned long long>(result.elapsed_ms));
  if (result.client != Status::Ok) {
    const std::string& log = result.log;
    const std::size_t limit = log.size() < 4000 ? log.size() : 4000;
    std::printf("  --- log (%zu bytes, first %zu) ---\n%.*s\n", log.size(), limit,
                static_cast<int>(limit), log.data());
  }
}

}  // namespace

int main(int argc, char** argv) {
  const bool only_ok = argc > 1 && std::strcmp(argv[1], "--ok") == 0;
  const bool control = argc > 1 && std::strcmp(argv[1], "--control") == 0;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  nycdesk::test::WsaGuard wsa;
  if (!wsa.ok()) {
    std::fprintf(stderr, "p2p_tls: WSAStartup 失败\n");
    return 2;
  }

  // 1) 正向：打洞腿上的会话 TLS 必须真的握手成功，并且链路判据落在 UDP 上。
  {
    const CaseResult result = RunCase({"p2p-tls-ok"});
    PrintCase("ok", result);
    CHECK(result.client == Status::Ok);
    CHECK(result.log.find("p2p_path=udp_punched") != std::string::npos);
    CHECK(result.log.find("path=udp_punched") != std::string::npos);
    CHECK(result.log.find("session_tls=1.3") != std::string::npos);
    CHECK(result.log.find("\"event\":\"session.tls\"") != std::string::npos);
    CHECK(result.log.find("\"transport\":\"tls\"") != std::string::npos);
    CHECK(result.log.find("session_link=udp ") != std::string::npos);
    CHECK(result.log.find("session_tls=off") == std::string::npos);
    if (only_ok) {
      return nycdesk::test_support::Finish("p2p_tls");
    }
  }

  // 2) 错 pin：客户端必须立刻拿到 PinMismatch，不是超时，也不许退回明文。
  {
    CaseOptions options;
    options.tag = "p2p-tls-wrong-pin";
    options.wrong_pin = true;
    const CaseResult result = RunCase(options);
    PrintCase("wrong-pin", result);
    CHECK(result.client == Status::PinMismatch);
    CHECK(result.client != Status::Timeout);
    CHECK(result.log.find("session_tls=off") == std::string::npos);
    // 安全错误不许被重试：错 pin 应在一次打洞尝试内收尾，不能被直连/中继再洗一遍。
    CHECK(result.log.find("p2p_path=udp_failed") == std::string::npos);
    // 判据是"身份先于超时"这件事本身，不是它花了多少毫秒：上一版这里断的是
    // `elapsed_ms < 护栏 + 会话超时`，那是把两个写死窗口的和当基准（NYCD-250 删掉）。
    // 取而代之的是"失败发生在哪条腿上"：打洞腿的握手失败必须自报 transport=udp，
    // 以前这里写死 transport=relay，CI 的日志因此把打洞腿读成了中继腿。
    CHECK(result.log.find("session_tls=failed role=client transport=udp") != std::string::npos);
  }

  // 2b) 对端打洞腿慢：本端必须等,不许把"对端还在打洞"读成"这条流不通"。
  //
  // 预算 9s → 打洞 3s / 握手 3s / 首字节 6s；对端拖 4.5s（比本端整份打洞预算还长）。
  // 旧口径下"等对端首字节"= 打洞预算 + 1000 = 4s，这条用例必红（宿主打出 udp_skipped
  // 退回直连，而直连那条端口是死的）。红绿两份原文见 reports/NYCD-250.md。
  {
    CaseOptions options;
    options.tag = "p2p-tls-slow-peer-punch";
    options.peer_punch_delay_ms = 4500;
    options.budget = session::SessionBudget::FromMs(9000);
    const CaseResult result = RunCase(options);
    PrintCase("slow-peer-punch", result);
    CHECK(result.client == Status::Ok);
    // 前提：拖慢真的发生了。没有这条，"窗口够宽"会被"根本没慢"满足。
    CHECK(result.elapsed_ms >= 4500);
    // 好东西存在：会话确实建在那条打洞流上，且是一次 1.3 握手。
    CHECK(result.log.find("path=udp_punched") != std::string::npos);
    CHECK(result.log.find("session_tls=1.3") != std::string::npos);
    CHECK(result.log.find("session_link=udp ") != std::string::npos);
    // 坏的没有：对端慢不等于这条流不通。
    CHECK(result.log.find("udp_skipped") == std::string::npos);
  }

  // 3) 篡改：翻掉握手后半段/第一条应用记录里的一个字节，会话必须失败。
  {
    CaseOptions options;
    options.tag = "p2p-tls-tamper";
    options.tamper_after = control ? -1 : 512;
    const CaseResult result = RunCase(options);
    PrintCase("tamper", result);
    CHECK(result.client != Status::Ok);
    // 不许把坏记录当成业务消息处理：宿主一条 input 都不该收到。
    CHECK(result.log.find("input_rx ") == std::string::npos);
  }

  // 4) 重放：把宿主读到的一段字节再喂一次，TLS 必须拒绝重复记录。
  {
    CaseOptions options;
    options.tag = "p2p-tls-replay";
    options.replay_at = control ? 0 : 2;
    const CaseResult result = RunCase(options);
    PrintCase("replay", result);
    CHECK(result.client != Status::Ok);
    CHECK(result.log.find("input_rx ") == std::string::npos);
  }

  return nycdesk::test_support::Finish("p2p_tls");
}
