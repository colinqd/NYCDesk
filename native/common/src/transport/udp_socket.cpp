// udp_socket.hpp 契约的唯一实现：在平台句柄之上只做契约逻辑，OS 调用全部经 PlatformUdp()。
//
// 这里只有五条不随 OS 变的规则（每条对应一种"打洞莫名不通"的真实原因）：
//   * 绑定必须先解析再交给平台（两端地址族/协议由同一份 ResolveUdpAddress 决定）；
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
constexpr std::size_t kSockaddrInBytes = 16;
constexpr unsigned char kAddressFamilyInet = 2;  // Windows 与 POSIX 都是 AF_INET = 2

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
    // 等待就绪与超时语义只有这一份：平台侧只做"已就绪之后的那一次 recvfrom"。
    // 等待本身出错（句柄失效）必须报 IoError，不能洗成正常空轮询（NYCD-350 F-11）。
    const NetWaitResult ready = PlatformNet().wait(handle_, false, timeout_ms);
    const Status wait_status = WaitToStatus(ready, Status::Timeout);
    if (wait_status != Status::Ok) {
      return wait_status;
    }
    unsigned char raw[kSockaddrInBytes] = {0};
    unsigned int raw_len = 0;
    const long read = backend_.recvfrom(handle_, static_cast<char*>(out), cap, raw, &raw_len);
    if (read <= 0) {
      // 0 = 空数据报（合法，但本层不当消息用）；< 0 = 错误。
      return read == 0 ? Status::Busy : Status::IoError;
    }
    *got = static_cast<std::size_t>(read);
    if (from != nullptr) {
      DescribeSockaddrIn(raw, raw_len, from->host, sizeof(from->host), &from->port);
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

void DescribeSockaddrIn(const unsigned char* raw, unsigned int raw_len, char* host,
                        std::size_t host_cap, std::uint16_t* port) {
  if (host != nullptr && host_cap > 0) {
    host[0] = '\0';
  }
  if (port != nullptr) {
    *port = 0;
  }
  // sockaddr_in：family(2) | 端口(2, 网络序) | 地址(4, 网络序)。两端 ABI 相同，
  // 所以这一份解释同时服务 Windows 与 POSIX（写两遍的代价见 net_platform.hpp 的注释）。
  if (raw == nullptr || raw_len < 8 || raw[0] != kAddressFamilyInet) {
    return;
  }
  if (port != nullptr) {
    *port = static_cast<std::uint16_t>((static_cast<std::uint16_t>(raw[2]) << 8) | raw[3]);
  }
  if (host != nullptr && host_cap > 0) {
    std::snprintf(host, host_cap, "%u.%u.%u.%u", static_cast<unsigned>(raw[4]),
                  static_cast<unsigned>(raw[5]), static_cast<unsigned>(raw[6]),
                  static_cast<unsigned>(raw[7]));
  }
}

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
  // UDP 打洞可能是本进程的**第一条**网络调用（主控端先打洞、后拨 TCP；桌面壳的打洞
  // 回调就在 DialSession 之前）。Winsock 在 WSAStartup 之前让 getaddrinfo/socket 一律
  // 失败，映射到这里就是 InvalidArgument —— 现场表现成「本端开不出 UDP socket」，
  // 而真正的错因是网络层还没初始化（2026-12-07 在本机复现：宿主线程尚未走到
  // OpenListener 时，客户端线程第一次调本函数就拿到 InvalidArgument）。
  // 初始化是幂等的（平台侧用 once 收口），与 TCP 入口同一条纪律。
  const Status initialized = PlatformNet().init();
  if (!IsOk(initialized)) {
    return initialized;
  }
  const NetUdpBackend& backend = PlatformUdp();
  if (backend.open == nullptr) {
    // 平台上没有 UDP 实现 = 这个构建形态不支持打洞。明确报 NotSupported，而不是让
    // 调用方拿到一个"看起来建好了、发包永远失败"的 socket（那会表现成 3 秒打洞超时）。
    return Status::NotSupported;
  }
  ResolvedTcp address;
  const char* host = (bind_addr == nullptr || bind_addr[0] == '\0') ? "0.0.0.0" : bind_addr;
  const Status resolved = ResolveUdpAddress(host, port, true, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const NetHandle handle = backend.open(address.family, address.type, address.protocol);
  if (handle == kInvalidNetHandle) {
    return Status::IoError;
  }
  std::uint16_t real_port = port;
  if (!IsOk(backend.bind_to(handle, address.bytes, address.length, &real_port))) {
    PlatformNet().close(handle);
    return Status::IoError;
  }
  *out = new HandleUdpSocket(backend, handle, real_port);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
