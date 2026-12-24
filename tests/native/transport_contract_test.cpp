// W1.4：transport / TLS / 显示器枚举的**平台无关契约**测试。
//
// 这里只测"接口承诺"本身（Deadline 预算、Timeout 与链路错误可区分、TlsProvider 适配、
// pin 失败必须让握手失败），因为本二进制不链接任何平台实现：
//   * 真实 Schannel 握手、SPKI pin 比对 → W1.6b 的 win_media/tls_loopback_test（MSVC）；
//   * 真实 socket 的 Dial/Accept → tools/ci 与冒烟脚本（需要真网络栈）。
// 这样分层的好处是：平台代码没写坏时，契约测试在 MinGW/GCC/Clang 上都能跑；
// 平台代码写坏时，由 win_media 的 /W4 /WX 与回环测试兜住。

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/platform/display.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/net_local.hpp"
#include "nycdesk/transport/net_platform.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::Deadline;
using nycdesk::transport::Socket;
using nycdesk::transport::TlsProvider;
using nycdesk::transport::TlsSocket;

constexpr char kPin[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

// 平台 TLS 的替身：只验证"契约被正确转发/失败被正确暴露"，不模拟 Schannel。
class FakeProvider final : public TlsProvider {
 public:
  Status Handshake(Socket* tcp, const char* target_name, std::string_view pin_hex,
                   nycdesk::transport::PeerPinSubject pin_subject, std::uint32_t /*timeout_ms*/) override {
    ++handshake_calls;
    tcp_ = tcp;
    (void)target_name;
    pin_subject_ = pin_subject;
    if (fail_handshake) {
      return Status::IoError;
    }
    version_ = "1.3";
    peer_pin_ = std::string(pin_hex);
    handshaken_ = true;
    return Status::Ok;
  }

  Status Write(nycdesk::ByteSpan data) override {
    if (!handshaken_) {
      return Status::IoError;
    }
    written_.insert(written_.end(), data.data, data.data + data.size);
    return Status::Ok;
  }

  // 假流永远"一口气全收下"：这个替身只用来验握手/pin 口径，不模拟慢链路。
  Status WriteSome(nycdesk::ByteSpan data, std::size_t* written) override {
    if (written == nullptr) {
      return Status::InvalidArgument;
    }
    *written = 0;
    const Status status = Write(data);
    if (nycdesk::IsOk(status)) {
      *written = data.size;
    }
    return status;
  }

  Status Read(void* out, std::size_t cap, std::size_t* got) override {
    if (!handshaken_) {
      return Status::IoError;
    }
    if (reads_.empty()) {
      *got = 0;
      return Status::Timeout;
    }
    const Status status = reads_.front();
    reads_.pop_front();
    *got = 0;
    if (!nycdesk::IsOk(status)) {
      return status;
    }
    if (cap != 0) {
      static_cast<std::uint8_t*>(out)[0] = 'x';
      *got = 1;
    }
    return Status::Ok;
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_ms_ = recv_ms;
    send_ms_ = send_ms;
    return Status::Ok;
  }

  std::string_view NegotiatedVersion() const override { return version_; }
  std::string_view PeerPin() const override { return peer_pin_; }
  void Close() override { handshaken_ = false; }

  bool fail_handshake{false};
  nycdesk::transport::PeerPinSubject pin_subject_{nycdesk::transport::PeerPinSubject::kLeaf};
  int handshake_calls{0};
  std::uint32_t recv_ms_{0};
  std::uint32_t send_ms_{0};
  std::deque<Status> reads_;
  std::vector<std::uint8_t> written_;

 private:
  bool handshaken_{false};
  Socket* tcp_{nullptr};
  std::string version_;
  std::string peer_pin_;
};

// 编译期：显示器枚举与 MediaEngine/捕获后端解耦 —— 返回值只有纯数据。
static_assert(std::is_same<decltype(nycdesk::platform::EnumerateDisplays()),
                           std::vector<nycdesk::DisplayInfo>>::value,
              "EnumerateDisplays 必须返回 vector<DisplayInfo>，不得依赖 MediaEngine");

TEST(transport_contract_deadline_budget) {
  const Deadline expired = Deadline::AfterMillis(0);
  CHECK(expired.expired());
  CHECK_EQ(expired.RemainingMs(), static_cast<std::uint32_t>(0));

  const Deadline future = Deadline::AfterMillis(500);
  CHECK(!future.expired());
  const std::uint32_t remaining = future.RemainingMs();
  CHECK(remaining <= 500u);
  // 只容忍调度抖动；若实现改成"每轮重置超时"，慢发送下会无限续期。
  CHECK(remaining >= 450u);
}

// NYCD-350 F-09：Windows 的 GetAdaptersAddresses 在缓冲区不够时返回 ERROR_BUFFER_OVERFLOW，
// 必须按返回的新尺寸重试，而不是把「网卡多」报成 IoError。1 字节初始缓冲把这条路径逼出来；
// POSIX 忽略该参数。两条路径的结果必须一致（同一台机器的网卡表）。
TEST(transport_contract_enumerate_local_ipv4_retries_overflow) {
  using nycdesk::transport::EnumerateLocalIpv4;
  using nycdesk::transport::EnumerateLocalIpv4WithInitialBuffer;
  using nycdesk::transport::LocalIpv4;
  std::vector<LocalIpv4> baseline;
  CHECK_EQ(EnumerateLocalIpv4(&baseline), Status::Ok);
  for (const LocalIpv4& entry : baseline) {
    CHECK(entry.addr[0] != '\0');
  }
  std::vector<LocalIpv4> retried;
  CHECK_EQ(EnumerateLocalIpv4WithInitialBuffer(&retried, 1), Status::Ok);
  CHECK_EQ(retried.size(), baseline.size());
  for (std::size_t index = 0; index < baseline.size() && index < retried.size(); ++index) {
    CHECK_EQ(std::string(retried[index].addr), std::string(baseline[index].addr));
    CHECK_EQ(retried[index].prefix, baseline[index].prefix);
  }
}

// NYCD-350 F-11：等待就绪必须区分「超时」与「等待出错」。旧实现返回 bool，select 报错 /
// poll 的 POLLNVAL 都被翻成 false，调用方一律当 Timeout —— 套接字错误被洗成正常空轮询。
TEST(transport_contract_wait_error_is_distinct_from_timeout) {
  using nycdesk::transport::Listener;
  using nycdesk::transport::NetHandle;
  using nycdesk::transport::NetWaitResult;
  using nycdesk::transport::OpenListener;
  using nycdesk::transport::PlatformNet;
  using nycdesk::transport::Socket;

  // 无效句柄：select/poll 报错 → kError（不是 kTimeout）。
  const NetWaitResult bad =
      PlatformNet().wait(static_cast<NetHandle>(0x7FFFFFF0), false, 0);
  CHECK(bad == NetWaitResult::kError);

  // 正对照：真实监听 socket 上没有连接 → Accept(0) 是 Timeout，不是 IoError。
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener != nullptr) {
    Socket* accepted = nullptr;
    CHECK_EQ(listener->Accept(&accepted, 0), Status::Timeout);
    CHECK(accepted == nullptr);
    listener->Close();
    delete listener;
  }
}

TEST(transport_contract_socket_timeout_and_close_are_distinct) {
  nycdesk::test::FakeSocketPair pair;
  std::unique_ptr<Socket> a(pair.TakeA());
  std::unique_ptr<Socket> b(pair.TakeB());
  char buffer[8] = {0};
  std::size_t got = 99;
  // 对端没发数据 = 正常空轮询，必须是 Timeout，不能是 IoError。
  CHECK_EQ(a->Recv(buffer, sizeof(buffer), &got), Status::Timeout);
  CHECK_EQ(got, static_cast<std::size_t>(0));
  // 对端关闭 = 链路错误，必须能和 Timeout 区分（否则重连策略会把空轮询当断线）。
  b->Close();
  CHECK_EQ(a->Recv(buffer, sizeof(buffer), &got), Status::IoError);
}

TEST(transport_contract_socket_option_default_is_explicit) {
  nycdesk::test::FakeSocketPair pair;
  std::unique_ptr<Socket> a(pair.TakeA());
  std::unique_ptr<Socket> b(pair.TakeB());
  // 内存 FakeSocket 不实现内核选项：必须显式报 NotSupported，而不是静默返回 Ok。
  CHECK_EQ(a->SetNoDelay(true), Status::NotSupported);
  CHECK_EQ(a->SetKeepAlive(true), Status::NotSupported);
}

TEST(transport_contract_tls_socket_forwards_to_provider) {
  nycdesk::test::FakeSocketPair pair;
  std::unique_ptr<Socket> tcp(pair.TakeA());
  auto* provider = new FakeProvider();
  TlsSocket tls(std::move(tcp), std::unique_ptr<TlsProvider>(provider));

  CHECK_EQ(tls.Handshake("127.0.0.1", kPin, 100), Status::Ok);
  CHECK_EQ(provider->handshake_calls, 1);
  // 不写 pin_subject 的调用点必须默认钉叶子：会话通道靠这个默认值保持原语义，
  // 而信令那条路必须显式传 kIssuerCA（传错会变成"钉叶子"，正是本次要消灭的口径）。
  CHECK(provider->pin_subject_ == nycdesk::transport::PeerPinSubject::kLeaf);
  // 显式指定钉中间 CA 时必须原样转发（信令那条路就靠这个参数区分口径）。
  CHECK_EQ(tls.Handshake("127.0.0.1", kPin, 100, nycdesk::transport::PeerPinSubject::kIssuerCA), Status::Ok);
  CHECK(provider->pin_subject_ == nycdesk::transport::PeerPinSubject::kIssuerCA);
  CHECK_EQ(std::string(tls.negotiated_version()), std::string("1.3"));
  CHECK_EQ(std::string(tls.peer_pin()), std::string(kPin));

  CHECK_EQ(tls.SetTimeout(123, 456), Status::Ok);
  CHECK_EQ(provider->recv_ms_, static_cast<std::uint32_t>(123));
  CHECK_EQ(provider->send_ms_, static_cast<std::uint32_t>(456));

  const std::uint8_t payload[] = {1, 2, 3};
  CHECK_EQ(tls.Send(nycdesk::MakeSpan(payload, sizeof(payload))), Status::Ok);
  CHECK_EQ(provider->written_.size(), static_cast<std::size_t>(3));

  std::size_t got = 0;
  char one = 0;
  CHECK_EQ(tls.Recv(&one, 1, &got), Status::Timeout);
  CHECK_EQ(got, static_cast<std::size_t>(0));

  provider->reads_.push_back(Status::Ok);
  CHECK_EQ(tls.Recv(&one, 1, &got), Status::Ok);
  CHECK_EQ(got, static_cast<std::size_t>(1));
  tls.Close();
}

TEST(transport_contract_tls_pin_failure_fails_handshake) {
  nycdesk::test::FakeSocketPair pair;
  std::unique_ptr<Socket> tcp(pair.TakeA());
  auto* provider = new FakeProvider();
  provider->fail_handshake = true;  // 平台实现里对应 SPKI pin 不匹配
  TlsSocket tls(std::move(tcp), std::unique_ptr<TlsProvider>(provider));

  CHECK_EQ(tls.Handshake("127.0.0.1", kPin, 100), Status::IoError);
  CHECK(tls.negotiated_version().empty());
  CHECK(tls.peer_pin().empty());
  // 握手失败后不得留下可读写的流：否则调用方可能把"认证失败"当成"连接抖动"继续用。
  const std::uint8_t payload[] = {1};
  CHECK_EQ(tls.Send(nycdesk::MakeSpan(payload, sizeof(payload))), Status::IoError);
  std::size_t got = 0;
  char one = 0;
  CHECK_EQ(tls.Recv(&one, 1, &got), Status::IoError);
  tls.Close();
}

}  // namespace
