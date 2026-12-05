// PortMapIo 的产品实现：真实 UDP + 明文 HTTP + 默认网关探测。
//
// 为什么 HTTP 走 transport::Dial 而不是自己开 TCP：拨号/超时/关闭的语义在 common 的
// 传输契约里已经有一份（两端逐行相同），这里再写一份 socket 生命周期就是第二套。
// UDP 没有对应的公共接口（传输层只做 TCP 会话通道），所以只有这一块按平台分派。

#include "port_map.hpp"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "nycdesk/net/http_head.hpp"
#include "nycdesk/transport/net.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace nycdesk {
namespace host {
namespace {

#if defined(_WIN32)
using SocketHandle = SOCKET;
// recvfrom/accept 的长度参数在 Winsock 是 int*，在 POSIX 是 socklen_t*。
using SockLen = int;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
void CloseHandle(SocketHandle handle) { ::closesocket(handle); }
#else
using SocketHandle = int;
using SockLen = socklen_t;
constexpr SocketHandle kInvalidSocket = -1;
void CloseHandle(SocketHandle handle) { ::close(handle); }
#endif

void EnsureSockets() {
#if defined(_WIN32)
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA data{};
    (void)::WSAStartup(MAKEWORD(2, 2), &data);
  });
#endif
}

class SocketDatagram final : public Datagram {
 public:
  SocketDatagram() {
    EnsureSockets();
    handle_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  }
  ~SocketDatagram() override {
    if (handle_ != kInvalidSocket) {
      CloseHandle(handle_);
    }
  }
  SocketDatagram(const SocketDatagram&) = delete;
  SocketDatagram& operator=(const SocketDatagram&) = delete;

  bool valid() const { return handle_ != kInvalidSocket; }

  Status SendTo(const std::string& host, std::uint16_t port, const std::uint8_t* data,
                std::size_t size) override {
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &target.sin_addr) != 1) {
      return Status::InvalidArgument;
    }
    const int sent = ::sendto(handle_, reinterpret_cast<const char*>(data), static_cast<int>(size),
                              0, reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    return sent == static_cast<int>(size) ? Status::Ok : Status::IoError;
  }

  Status RecvFrom(std::uint32_t timeout_ms, std::uint8_t* out, std::size_t cap, std::size_t* got,
                  std::string* from_host, std::uint16_t* from_port) override {
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(handle_, &read_set);
    timeval timeout{};
    timeout.tv_sec = static_cast<long>(timeout_ms / 1000);
    timeout.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);
#if defined(_WIN32)
    const int ready = ::select(0, &read_set, nullptr, nullptr, &timeout);
#else
    const int ready = ::select(handle_ + 1, &read_set, nullptr, nullptr, &timeout);
#endif
    if (ready == 0) {
      return Status::Timeout;
    }
    if (ready < 0) {
      return Status::IoError;
    }
    sockaddr_in from{};
    SockLen from_length = static_cast<SockLen>(sizeof(from));
    const int received = ::recvfrom(handle_, reinterpret_cast<char*>(out), static_cast<int>(cap), 0,
                                    reinterpret_cast<sockaddr*>(&from), &from_length);
    if (received <= 0) {
      return Status::IoError;
    }
    *got = static_cast<std::size_t>(received);
    if (from_host != nullptr) {
      char text[INET_ADDRSTRLEN]{};
      ::inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
      *from_host = text;
    }
    if (from_port != nullptr) {
      *from_port = ntohs(from.sin_port);
    }
    return Status::Ok;
  }

 private:
  SocketHandle handle_{kInvalidSocket};
};

// 读一份 HTTP 响应：头/体拆分与状态码取自 common 的 http_head.hpp（与测试里的假 IGD
// 用同一份拆分，两边的 CRLF 口径不会分叉）。有 Content-Length 才截断。
int ParseHttpResponse(const std::string& raw, std::string* body) {
  nycdesk::net::HttpMessageParts parts;
  if (!nycdesk::net::SplitHttpMessage(raw, &parts)) {
    body->clear();
    return 0;
  }
  *body = parts.body;
  const std::string declared_text = nycdesk::net::HttpHeaderValue(parts.head, "content-length");
  if (!declared_text.empty()) {
    const long declared = std::atol(declared_text.c_str());
    if (declared >= 0 && static_cast<std::size_t>(declared) < body->size()) {
      body->resize(static_cast<std::size_t>(declared));
    }
  }
  return nycdesk::net::HttpStatusCode(parts.head);
}

class PlatformPortMapIo final : public PortMapIo {
 public:
  Status OpenDatagram(std::unique_ptr<Datagram>* out) override {
    auto datagram = std::make_unique<SocketDatagram>();
    if (!datagram->valid()) {
      return Status::IoError;
    }
    *out = std::move(datagram);
    return Status::Ok;
  }

  Status Http(const HttpRequest& request, std::uint32_t timeout_ms,
              HttpResponse* response) override {
    nycdesk::transport::Endpoint endpoint{};
    if (request.host.size() >= sizeof(endpoint.host)) {
      return Status::InvalidArgument;
    }
    std::memcpy(endpoint.host, request.host.c_str(), request.host.size() + 1);
    endpoint.port = request.port;
    nycdesk::transport::Socket* raw = nullptr;
    const Status dialed = nycdesk::transport::Dial(endpoint, timeout_ms, &raw);
    if (!IsOk(dialed) || raw == nullptr) {
      return IsOk(dialed) ? Status::IoError : dialed;
    }
    std::unique_ptr<nycdesk::transport::Socket> socket(raw);
    socket->SetTimeout(timeout_ms, timeout_ms);

    std::string text = request.method + " " + (request.path.empty() ? "/" : request.path) +
                       " HTTP/1.1\r\nHost: " + request.host;
    if (request.port != 80) {
      text += ":" + std::to_string(static_cast<unsigned>(request.port));
    }
    text += "\r\n";
    for (const auto& header : request.headers) {
      text += header.first + ": " + header.second + "\r\n";
    }
    text += "Content-Length: " + std::to_string(request.body.size()) + "\r\n\r\n";
    text += request.body;
    const Status sent = socket->Send(nycdesk::MakeSpan(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    if (!IsOk(sent)) {
      return sent;
    }

    std::string raw_response;
    std::uint8_t buffer[2048];
    for (;;) {
      std::size_t got = 0;
      const Status received = socket->Recv(buffer, sizeof(buffer), &got);
      if (received == Status::Timeout) {
        break;  // 对端不发更多了（Connection: close 的正常收尾）
      }
      if (!IsOk(received)) {
        break;
      }
      if (got == 0) {
        break;
      }
      raw_response.append(reinterpret_cast<const char*>(buffer), got);
      if (raw_response.size() > (1u << 20)) {
        break;
      }
    }
    socket->Close();
    if (raw_response.empty()) {
      return Status::Timeout;
    }
    response->status_code = ParseHttpResponse(raw_response, &response->body);
    return Status::Ok;
  }

  Status DefaultGateway(std::string* ipv4) override {
#if defined(_WIN32)
    EnsureSockets();
    MIB_IPFORWARDROW route{};
    // 目的地址只需要"不在本网段"，用 TEST-NET-1（192.0.2.1）保证走到默认路由。
    IN_ADDR probe{};
    if (::inet_pton(AF_INET, "192.0.2.1", &probe) != 1) {
      return Status::NotFound;
    }
    if (::GetBestRoute(probe.S_un.S_addr, 0, &route) != NO_ERROR) {
      return Status::NotFound;
    }
    IN_ADDR next{};
    next.S_un.S_addr = route.dwForwardNextHop;
    char text[INET_ADDRSTRLEN]{};
    if (::inet_ntop(AF_INET, &next, text, sizeof(text)) == nullptr) {
      return Status::NotFound;
    }
    *ipv4 = text;
    return Status::Ok;
#else
    std::FILE* route_file = std::fopen("/proc/net/route", "r");
    if (route_file == nullptr) {
      return Status::NotFound;
    }
    char line[256];
    unsigned best_metric = 0;
    bool found = false;
    unsigned long best_gateway = 0;
    while (std::fgets(line, sizeof(line), route_file) != nullptr) {
      char iface[64] = {0};
      unsigned long destination = 0;
      unsigned long gateway = 0;
      unsigned long flags = 0;
      unsigned long metric = 0;
      if (std::sscanf(line, "%63s %lx %lx %lx %*s %*s %lu", iface, &destination, &gateway, &flags,
                      &metric) != 5) {
        continue;
      }
      if (destination != 0 || (flags & 0x1u) == 0) {
        continue;
      }
      if (!found || metric < best_metric) {
        found = true;
        best_metric = metric;
        best_gateway = gateway;
      }
    }
    std::fclose(route_file);
    if (!found) {
      return Status::NotFound;
    }
    // /proc/net/route 的地址是"主机字节序的十六进制、按网络序打印"（小端机上要转回来）。
    const std::uint32_t host_order = static_cast<std::uint32_t>(best_gateway);
    const std::uint32_t network_order = htonl(host_order);
    in_addr address{};
    address.s_addr = network_order;
    char text[INET_ADDRSTRLEN]{};
    if (::inet_ntop(AF_INET, &address, text, sizeof(text)) == nullptr) {
      return Status::NotFound;
    }
    *ipv4 = text;
    return Status::Ok;
#endif
  }
};

}  // namespace

std::unique_ptr<PortMapIo> CreatePortMapIo() { return std::make_unique<PlatformPortMapIo>(); }

}  // namespace host
}  // namespace nycdesk
