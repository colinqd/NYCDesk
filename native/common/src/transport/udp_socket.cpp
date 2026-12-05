// udp_socket.hpp 契约的唯一实现：在平台句柄之上只做契约逻辑，OS 调用全部经 PlatformUdp()。
//
// 这里只有五条不随 OS 变的规则（每条对应一种"打洞莫名不通"的真实原因）：
//   * 发送必须是**整条**：UDP 没有部分写，一次 sendto 发出 size 字节就是一条数据报；
//   * 空轮询不阻塞：timeout_ms = 0 时立即返回 Timeout，打洞状态机靠它推进；
//   * 来源地址必须回填：对端观测地址是打洞的全部依据，回填漏一次就是"回包到了却不知道是谁"；
//   * 目标地址**解析一次、按端点缓存**：可靠通道每秒要发上千条分片，每条都 getaddrinfo
//     会把 10 Mbps 的链路变成一次 DNS 调用风暴（哪怕字面量也在走解析器）；
//   * Close 幂等：关闭之后任何调用返回 IoError 而不是崩溃（析构路径上也会调）。

#include "nycdesk/transport/udp_socket.hpp"

#include <cstdio>
#include <cstring>
#include <deque>
#include <string>

#include "nycdesk/transport/net_bsd.hpp"
#include "nycdesk/transport/net_platform.hpp"

namespace nycdesk {
namespace transport {
namespace {

// 缓存的解析结果。打洞阶段目标只有 1~3 个（对端观测地址 + 对端本机端口），
// 所以固定容量的小表就够；溢出时淘汰最旧的一条而不是无限增长。
constexpr std::size_t kResolvedCacheEntries = 8;

struct ResolvedEntry {
  std::string key;
  ResolvedTcp address;
};

class HandleUdpSocket final : public UdpSocket {
 public:
  HandleUdpSocket(const NetUdpBackend& backend, NetHandle handle, std::uint16_t port) noexcept
      : backend_(backend), handle_(handle), port_(port) {}

  HandleUdpSocket(const HandleUdpSocket&) = delete;
  HandleUdpSocket& operator=(const HandleUdpSocket&) = delete;

  ~HandleUdpSocket() override { Close(); }

  Status SendTo(const UdpAddress& to, ByteSpan payload) override {
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    if (!to.valid()) {
      return Status::InvalidArgument;
    }
    const ResolvedTcp* resolved = Resolve(to);
    if (resolved == nullptr) {
      return Status::InvalidArgument;
    }
    const char* data = payload.size == 0 ? "" : reinterpret_cast<const char*>(payload.data);
    const long sent = backend_.sendto(handle_, data, payload.size, resolved->bytes, resolved->length);
    if (sent == static_cast<long>(payload.size)) {
      return Status::Ok;
    }
    // 发送缓冲满与链路坏掉要分开：前者稍后重试能成功，后者重试一万次也一样。
    if (sent < 0 && PlatformNet().last_error() == NetError::kWouldBlock) {
      return Status::Busy;
    }
    return Status::IoError;
  }

  Status RecvFrom(void* out, std::size_t cap, std::size_t* got, UdpAddress* from,
                  std::uint32_t timeout_ms) override {
    if (got == nullptr || (out == nullptr && cap != 0)) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    char host[64] = {0};
    std::uint16_t port = 0;
    const long read = backend_.recvfrom(handle_, static_cast<char*>(out), cap, host, sizeof(host), &port,
                                       timeout_ms);
    if (read == 0) {
      return Status::Timeout;
    }
    if (read < 0) {
      const NetError error = PlatformNet().last_error();
      return (error == NetError::kTimedOut || error == NetError::kWouldBlock) ? Status::Timeout
                                                                             : Status::IoError;
    }
    // 调用方给的缓冲装不下整条数据报时，内核把多余部分丢掉了 —— *got == cap 时调用方
    // 必须把这条当作"超长（很可能是别的东西/垃圾）"处理，而不是当成一条合法报文。
    *got = static_cast<std::size_t>(read);
    if (from != nullptr) {
      std::snprintf(from->host, sizeof(from->host), "%s", host);
      from->port = port;
    }
    return Status::Ok;
  }

  std::uint16_t bound_port() const override { return port_; }

  void Close() override {
    if (handle_ != kInvalidNetHandle) {
      PlatformNet().close(handle_);
      handle_ = kInvalidNetHandle;
    }
    cache_.clear();
  }

 private:
  const ResolvedTcp* Resolve(const UdpAddress& to) {
    char key[80];
    std::snprintf(key, sizeof(key), "%s:%u", to.host, static_cast<unsigned>(to.port));
    for (const ResolvedEntry& entry : cache_) {
      if (entry.key == key) {
        return &entry.address;
      }
    }
    ResolvedTcp address;
    if (!IsOk(ResolveUdpAddress(to.host, to.port, false, &address))) {
      return nullptr;
    }
    if (cache_.size() >= kResolvedCacheEntries) {
      cache_.pop_front();
    }
    cache_.push_back(ResolvedEntry{key, address});
    return &cache_.back().address;
  }

  const NetUdpBackend& backend_;
  NetHandle handle_;
  std::uint16_t port_;
  std::deque<ResolvedEntry> cache_;
};

}  // namespace

std::string UdpAddressText(const UdpAddress& address) {
  if (!address.valid()) {
    return "none";
  }
  char buffer[80];
  std::snprintf(buffer, sizeof(buffer), "%s:%u", address.host, static_cast<unsigned>(address.port));
  return std::string(buffer);
}

Status OpenUdpSocket(const char* bind_addr, std::uint16_t port, UdpSocket** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const NetUdpBackend& backend = PlatformUdp();
  if (backend.bind_udp == nullptr) {
    // 平台上没有 UDP 实现 = 这个构建形态不支持打洞。明确报 NotSupported，而不是让
    // 调用方拿到一个"看起来建好了、发包永远失败"的 socket（那会表现成 3 秒打洞超时）。
    return Status::NotSupported;
  }
  NetHandle handle = kInvalidNetHandle;
  std::uint16_t real_port = 0;
  const char* address = (bind_addr == nullptr || bind_addr[0] == '\0') ? "0.0.0.0" : bind_addr;
  const Status bound = backend.bind_udp(address, port, &handle, &real_port);
  if (!IsOk(bound)) {
    return bound;
  }
  *out = new HandleUdpSocket(backend, handle, real_port);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
