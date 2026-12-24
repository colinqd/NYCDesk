// 端口映射（NYCD-146）单测：三家协议的报文 + 真 loopback 上的假服务器 + 续租/回收。
//
// 红在哪（"我怎么让它红的"，逐条对应下面的用例）：
//   * 报文布局：把 PCP 的 internal_port 写到 42（而不是 40）、或 NAT-PMP 把外部端口写到
//     偏移 12，下面的 *_layout 用例逐字节断言立刻红；
//   * 对接：把 PcpMap 的 opcode 从 1 改成 0（不实现 MAP），假服务器只认 opcode 1 → 不回复 →
//     Negotiate 超时 → pcp 用例红；
//   * 续租/回收：删掉 Renew() 里的重发，renew 用例的请求计数不变 → 红；
//     把 Release() 里的 lifetime 从 0 改成租期值 → 假服务器看不到删除 → 红；
//   * CGNAT：把 ClassifyWanIp 的 100.64/10 分支删掉 → cgnat 用例红（会被当公网可达登记）。
//
// 假服务器在**同一进程的真实 loopback 端口**上跑（UDP + HTTP），所以它同时验证了
// port_map_net.cpp 里的真 IO（UDP socket / 明文 HTTP / SSDP 搜索），而不是只验一份替身。

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/net/http_head.hpp"
#include "port_map.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using nycdesk::host::ClassifyWanIp;
using nycdesk::host::DecodeNatPmpExternalIpResponse;
using nycdesk::host::DecodeNatPmpMapResponse;
using nycdesk::host::DecodePcpMapResponse;
using nycdesk::host::EncodeNatPmpExternalIpRequest;
using nycdesk::host::EncodeNatPmpMapRequest;
using nycdesk::host::EncodePcpMapRequest;
using nycdesk::host::ExtractLocationFromSsdpResponse;
using nycdesk::host::ExtractWanService;
using nycdesk::host::ExtractXmlText;
using nycdesk::host::NegotiatePortMapping;
using nycdesk::host::PcpMapReply;
using nycdesk::host::PcpMapRequest;
using nycdesk::host::PortMapConfig;
using nycdesk::host::PortMapOutcome;
using nycdesk::host::PortMapSession;
using nycdesk::host::PortMapState;
using nycdesk::host::WanRegistration;

#if defined(_WIN32)
using TestSocket = SOCKET;
using SockLen = int;
constexpr TestSocket kInvalidSocket = INVALID_SOCKET;
void TestClose(TestSocket handle) { ::closesocket(handle); }
void EnsureWinsock() {
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA data{};
    (void)::WSAStartup(MAKEWORD(2, 2), &data);
  });
}
#else
using TestSocket = int;
using SockLen = socklen_t;
constexpr TestSocket kInvalidSocket = -1;
void TestClose(TestSocket handle) { ::close(handle); }
void EnsureWinsock() {}
#endif

bool WaitReadable(TestSocket handle, int timeout_ms) {
  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(handle, &read_set);
  timeval timeout{};
  timeout.tv_sec = timeout_ms / 1000;
  timeout.tv_usec = (timeout_ms % 1000) * 1000;
#if defined(_WIN32)
  return ::select(0, &read_set, nullptr, nullptr, &timeout) > 0;
#else
  return ::select(handle + 1, &read_set, nullptr, nullptr, &timeout) > 0;
#endif
}

TestSocket BindLoopback(int type, std::uint16_t* bound_port) {
  EnsureWinsock();
  const TestSocket handle = ::socket(AF_INET, type, 0);
  if (handle == kInvalidSocket) {
    return kInvalidSocket;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = 0;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    TestClose(handle);
    return kInvalidSocket;
  }
  SockLen length = static_cast<SockLen>(sizeof(address));
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    TestClose(handle);
    return kInvalidSocket;
  }
  *bound_port = ntohs(address.sin_port);
  return handle;
}

// ---------------------------------------------------------------------------
// 假 UDP 服务器（PCP / NAT-PMP / SSDP 共用）
// ---------------------------------------------------------------------------
class FakeUdpServer {
 public:
  using Handler =
      std::function<std::vector<std::uint8_t>(const std::vector<std::uint8_t>& request)>;

  bool Start(Handler handler) {
    handler_ = std::move(handler);
    fd_ = BindLoopback(SOCK_DGRAM, &port_);
    if (fd_ == kInvalidSocket) {
      return false;
    }
    thread_ = std::thread([this] {
      while (!stop_.load()) {
        if (!WaitReadable(fd_, 20)) {
          continue;
        }
        std::uint8_t buffer[2048];
        sockaddr_in from{};
        SockLen from_length = static_cast<SockLen>(sizeof(from));
        const int got = ::recvfrom(fd_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                   reinterpret_cast<sockaddr*>(&from), &from_length);
        if (got <= 0) {
          continue;
        }
        {
          std::lock_guard<std::mutex> lock(last_from_mutex_);
          last_from_ = from;
        }
        const std::vector<std::uint8_t> request(buffer, buffer + got);
        const std::vector<std::uint8_t> reply = handler_(request);
        if (reply.empty()) {
          continue;  // 不认识的报文：不回答（客户端按超时处理）
        }
        (void)::sendto(fd_, reinterpret_cast<const char*>(reply.data()),
                       static_cast<int>(reply.size()), 0,
                       reinterpret_cast<const sockaddr*>(&from), from_length);
      }
    });
    return true;
  }

  // 从**另一个源端口**给最近一次请求的客户端发一个包（伪造来源测试用）。
  bool SendFromOtherPort(const std::vector<std::uint8_t>& bytes) {
    sockaddr_in target{};
    {
      std::lock_guard<std::mutex> lock(last_from_mutex_);
      target = last_from_;
    }
    if (target.sin_family != AF_INET) {
      return false;
    }
    std::uint16_t port = 0;
    const TestSocket sock = BindLoopback(SOCK_DGRAM, &port);
    if (sock == kInvalidSocket) {
      return false;
    }
    const int sent = ::sendto(sock, reinterpret_cast<const char*>(bytes.data()),
                              static_cast<int>(bytes.size()), 0,
                              reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    TestClose(sock);
    return sent == static_cast<int>(bytes.size());
  }

  void Stop() {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
    if (fd_ != kInvalidSocket) {
      TestClose(fd_);
      fd_ = kInvalidSocket;
    }
  }

  std::uint16_t port() const { return port_; }

 private:
  TestSocket fd_{kInvalidSocket};
  std::uint16_t port_{0};
  std::atomic<bool> stop_{false};
  std::thread thread_;
  Handler handler_;
  sockaddr_in last_from_{};
  std::mutex last_from_mutex_;
};

// ---------------------------------------------------------------------------
// 假 HTTP 服务器（IGD 设备描述 + SOAP）
// ---------------------------------------------------------------------------
struct HttpSeen {
  std::string method;
  std::string path;
  std::string soap_action;
  std::string body;
};

class FakeHttpServer {
 public:
  using Handler = std::function<std::pair<int, std::string>(const HttpSeen& request)>;

  bool Start(Handler handler) {
    handler_ = std::move(handler);
    fd_ = BindLoopback(SOCK_STREAM, &port_);
    if (fd_ == kInvalidSocket) {
      return false;
    }
    if (::listen(fd_, 4) != 0) {
      TestClose(fd_);
      fd_ = kInvalidSocket;
      return false;
    }
    thread_ = std::thread([this] {
      while (!stop_.load()) {
        if (!WaitReadable(fd_, 20)) {
          continue;
        }
        sockaddr_in from{};
        SockLen from_length = static_cast<SockLen>(sizeof(from));
        const TestSocket client =
            ::accept(fd_, reinterpret_cast<sockaddr*>(&from), &from_length);
        if (client == kInvalidSocket) {
          continue;
        }
        Serve(client);
        TestClose(client);
      }
    });
    return true;
  }

  void Stop() {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
    if (fd_ != kInvalidSocket) {
      TestClose(fd_);
      fd_ = kInvalidSocket;
    }
  }

  std::uint16_t port() const { return port_; }

 private:
  void Serve(TestSocket client) {
    std::string raw;
    std::uint8_t buffer[1024];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < deadline) {
      if (!WaitReadable(client, 50)) {
        continue;
      }
      const int got = ::recv(client, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
      if (got <= 0) {
        break;
      }
      raw.append(reinterpret_cast<const char*>(buffer), static_cast<std::size_t>(got));
      nycdesk::net::HttpMessageParts partial;
      if (!nycdesk::net::SplitHttpMessage(raw, &partial)) {
        continue;
      }
      const std::string declared_text =
          nycdesk::net::HttpHeaderValue(partial.head, "content-length");
      const std::size_t declared =
          declared_text.empty() ? 0 : static_cast<std::size_t>(std::atol(declared_text.c_str()));
      if (partial.body.size() >= declared) {
        break;
      }
    }
    HttpSeen seen;
    // 拆分与字段取值走 common 的 http_head.hpp：假服务器与被验的客户端同一份口径，
    // 否则「客户端发 CRLF、假服务器只认 LF」这类分叉要到联调才炸。
    nycdesk::net::HttpMessageParts parts;
    (void)nycdesk::net::SplitHttpMessage(raw, &parts);
    seen.body = parts.body;
    const std::size_t space = parts.head.find(' ');
    seen.method = parts.head.substr(0, space);
    seen.path = nycdesk::net::HttpStartLineTarget(parts.head);
    std::string action = nycdesk::net::HttpHeaderValue(parts.head, "SOAPAction");
    const std::size_t hash = action.find('#');
    if (hash != std::string::npos) {
      action = action.substr(hash + 1);
    }
    while (!action.empty() && action.back() == '"') {
      action.pop_back();
    }
    seen.soap_action = action;
    const std::pair<int, std::string> response = handler_(seen);
    const std::string text = "HTTP/1.1 " + std::to_string(response.first) + " OK\r\n" +
                             "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                             "Content-Length: " +
                             std::to_string(response.second.size()) +
                             "\r\nConnection: close\r\n\r\n" + response.second;
    (void)::send(client, text.data(), static_cast<int>(text.size()), 0);
  }

  TestSocket fd_{kInvalidSocket};
  std::uint16_t port_{0};
  std::atomic<bool> stop_{false};
  std::thread thread_;
  Handler handler_;
};

// ---------------------------------------------------------------------------
// 报文构造（**独立于产品代码**，只按 RFC 的字段位置写）
// ---------------------------------------------------------------------------

struct PcpSeen {
  std::uint8_t version{0};
  std::uint8_t opcode{0};
  std::uint32_t lifetime{0};
  std::uint16_t internal_port{0};
  std::uint16_t suggested_port{0};
  std::array<std::uint8_t, 12> nonce{};
  std::string client_ip;
  bool valid{false};
};

PcpSeen ParsePcpRequest(const std::vector<std::uint8_t>& data) {
  PcpSeen seen;
  if (data.size() < 60) {
    return seen;
  }
  seen.version = data[0];
  seen.opcode = data[1];
  seen.lifetime = (static_cast<std::uint32_t>(data[4]) << 24) |
                  (static_cast<std::uint32_t>(data[5]) << 16) |
                  (static_cast<std::uint32_t>(data[6]) << 8) | data[7];
  seen.client_ip = std::to_string(data[20]) + "." + std::to_string(data[21]) + "." +
                   std::to_string(data[22]) + "." + std::to_string(data[23]);
  for (std::size_t index = 0; index < seen.nonce.size(); ++index) {
    seen.nonce[index] = data[24 + index];
  }
  seen.internal_port = static_cast<std::uint16_t>((data[40] << 8) | data[41]);
  seen.suggested_port = static_cast<std::uint16_t>((data[42] << 8) | data[43]);
  seen.valid = seen.version == 2 && seen.opcode == 1 && data[36] == 6;
  return seen;
}

std::vector<std::uint8_t> MakePcpMapResponse(std::uint16_t internal_port,
                                             std::uint16_t external_port,
                                             const std::string& external_ip, std::uint32_t lifetime,
                                             const std::array<std::uint8_t, 12>& nonce) {
  std::vector<std::uint8_t> out(60, 0);
  out[0] = 2;
  out[1] = 0x81;  // R=1, opcode=MAP
  out[3] = 0;     // SUCCESS
  out[4] = static_cast<std::uint8_t>(lifetime >> 24);
  out[5] = static_cast<std::uint8_t>(lifetime >> 16);
  out[6] = static_cast<std::uint8_t>(lifetime >> 8);
  out[7] = static_cast<std::uint8_t>(lifetime);
  for (std::size_t index = 0; index < nonce.size(); ++index) {
    out[24 + index] = nonce[index];
  }
  out[40] = static_cast<std::uint8_t>(internal_port >> 8);
  out[41] = static_cast<std::uint8_t>(internal_port);
  out[42] = static_cast<std::uint8_t>(external_port >> 8);
  out[43] = static_cast<std::uint8_t>(external_port);
  out[54] = 0xFF;
  out[55] = 0xFF;
  unsigned a = 0;
  unsigned b = 0;
  unsigned c = 0;
  unsigned d = 0;
  std::sscanf(external_ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);
  out[56] = static_cast<std::uint8_t>(a);
  out[57] = static_cast<std::uint8_t>(b);
  out[58] = static_cast<std::uint8_t>(c);
  out[59] = static_cast<std::uint8_t>(d);
  return out;
}

struct NatPmpSeen {
  std::uint8_t version{0};
  std::uint8_t opcode{0};
  std::uint16_t internal_port{0};
  std::uint16_t suggested_port{0};
  std::uint32_t lifetime{0};
};

NatPmpSeen ParseNatPmpRequest(const std::vector<std::uint8_t>& data) {
  NatPmpSeen seen;
  if (data.size() < 12) {
    return seen;
  }
  seen.version = data[0];
  seen.opcode = data[1];
  seen.internal_port = static_cast<std::uint16_t>((data[4] << 8) | data[5]);
  seen.suggested_port = static_cast<std::uint16_t>((data[6] << 8) | data[7]);
  seen.lifetime = (static_cast<std::uint32_t>(data[8]) << 24) |
                  (static_cast<std::uint32_t>(data[9]) << 16) |
                  (static_cast<std::uint32_t>(data[10]) << 8) | data[11];
  return seen;
}

std::vector<std::uint8_t> MakeNatPmpMapResponse(std::uint16_t internal_port,
                                                std::uint16_t external_port,
                                                std::uint32_t lifetime) {
  std::vector<std::uint8_t> out(16, 0);
  out[0] = 0;
  out[1] = 130;  // 128 + opcode 2
  out[8] = static_cast<std::uint8_t>(internal_port >> 8);
  out[9] = static_cast<std::uint8_t>(internal_port);
  out[10] = static_cast<std::uint8_t>(external_port >> 8);
  out[11] = static_cast<std::uint8_t>(external_port);
  out[12] = static_cast<std::uint8_t>(lifetime >> 24);
  out[13] = static_cast<std::uint8_t>(lifetime >> 16);
  out[14] = static_cast<std::uint8_t>(lifetime >> 8);
  out[15] = static_cast<std::uint8_t>(lifetime);
  return out;
}

std::vector<std::uint8_t> MakeNatPmpExternalIpResponse(const std::string& ip) {
  std::vector<std::uint8_t> out(12, 0);
  out[0] = 0;
  out[1] = 128;  // 128 + opcode 0
  unsigned a = 0;
  unsigned b = 0;
  unsigned c = 0;
  unsigned d = 0;
  std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);
  out[8] = static_cast<std::uint8_t>(a);
  out[9] = static_cast<std::uint8_t>(b);
  out[10] = static_cast<std::uint8_t>(c);
  out[11] = static_cast<std::uint8_t>(d);
  return out;
}

std::string SoapResponse(const std::string& action, const std::string& inner) {
  return "<?xml version=\"1.0\"?><s:Envelope "
         "xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" +
         action +
         "Response xmlns:u=\"urn:schemas-upnp-org:service:WANIPConnection:1\">" + inner +
         "</u:" + action + "Response></s:Body></s:Envelope>";
}


// 一个"会报映射成功"的假 PCP 路由器：三个用例都要它，参数只有 WAN IP 一处不同。
// 抽出来不是为了好看 —— 每条用例各贴一遍这段的就是 dup 门禁量到的那类复制。
struct FakePcpRouter {
  FakeUdpServer server;
  std::mutex mu;
  std::vector<PcpSeen> seen;
  std::string external_ip{"203.0.113.7"};
  std::atomic<bool> fail_release{false};

  bool Start() {
    return server.Start([this](const std::vector<std::uint8_t>& request) {
      const PcpSeen parsed = ParsePcpRequest(request);
      if (!parsed.valid) {
        return std::vector<std::uint8_t>();
      }
      {
        std::lock_guard<std::mutex> lock(mu);
        seen.push_back(parsed);
      }
      std::vector<std::uint8_t> reply =
          MakePcpMapResponse(parsed.internal_port, 7812, external_ip,
                             parsed.lifetime == 0 ? 0 : 3600, parsed.nonce);
      if (parsed.lifetime == 0 && fail_release.load()) {
        reply[3] = 1;  // 非 0 结果码：回收失败
      }
      return reply;
    });
  }

  std::size_t count() {
    std::lock_guard<std::mutex> lock(mu);
    return seen.size();
  }

  PcpSeen at(std::size_t index) {
    std::lock_guard<std::mutex> lock(mu);
    return index < seen.size() ? seen[index] : PcpSeen{};
  }
};

PortMapConfig MakeConfig(std::uint16_t pcp_port, std::uint16_t natpmp_port) {
  PortMapConfig config;
  config.internal_port = 7812;
  config.internal_ipv4 = "192.168.110.228";
  config.gateway_ipv4 = "127.0.0.1";
  config.pcp_port = pcp_port;
  config.natpmp_port = natpmp_port;
  config.timeout_ms = 300;
  config.ssdp_timeout_ms = 800;
  config.lease_seconds = 3600;
  return config;
}

// 只等超时的用例：SSDP 指向回环的关闭端口，避免往真实网络发组播。
PortMapConfig MakeTimeoutConfig(std::uint16_t pcp_port, std::uint16_t natpmp_port) {
  PortMapConfig config = MakeConfig(pcp_port, natpmp_port);
  config.timeout_ms = 120;
  config.ssdp_target = "127.0.0.1";
  config.ssdp_port = 1;
  config.ssdp_timeout_ms = 20;
  return config;
}

}  // namespace

// ---------------------------------------------------------------------------
// 报文布局（逐字节）
// ---------------------------------------------------------------------------

TEST(port_map_pcp_request_layout) {
  PcpMapRequest request;
  request.client_ipv4 = "192.168.110.228";
  request.internal_port = 7812;
  request.suggested_external_port = 7812;
  request.lifetime_seconds = 3600;
  request.nonce.assign(12, 0xAB);
  const std::vector<std::uint8_t> bytes = EncodePcpMapRequest(request);
  CHECK_EQ(bytes.size(), 60u);
  CHECK_EQ(bytes[0], 2);   // version
  CHECK_EQ(bytes[1], 1);   // opcode MAP
  CHECK_EQ(bytes[3], 0);   // reserved
  CHECK_EQ(bytes[4], 0);   // lifetime 3600 = 0x00000E10
  CHECK_EQ(bytes[6], 0x0E);
  CHECK_EQ(bytes[7], 0x10);
  // Client IP 是 IPv4-mapped（offset 8..23，末 4 字节是地址）。
  CHECK_EQ(bytes[18], 0xFF);
  CHECK_EQ(bytes[19], 0xFF);
  CHECK_EQ(bytes[20], 192);
  CHECK_EQ(bytes[21], 168);
  CHECK_EQ(bytes[22], 110);
  CHECK_EQ(bytes[23], 228);
  CHECK_EQ(bytes[24], 0xAB);  // nonce 原样
  CHECK_EQ(bytes[36], 6);     // protocol TCP
  CHECK_EQ(bytes[40], 0x1E);  // internal port 7812 = 0x1E84
  CHECK_EQ(bytes[41], 0x84);
  CHECK_EQ(bytes[42], 0x1E);  // suggested external port
  CHECK_EQ(bytes[43], 0x84);
  // Suggested external IP 必须留给路由器决定（全零），否则会要求"映射到某个地址"。
  for (std::size_t index = 44; index < 60; ++index) {
    CHECK_EQ(bytes[index], 0);
  }
}

TEST(port_map_pcp_response_decode) {
  PcpMapRequest request;
  request.internal_port = 7812;
  request.nonce.assign(12, 0xAB);
  std::array<std::uint8_t, 12> nonce{};
  nonce.fill(0xAB);
  const std::vector<std::uint8_t> response =
      MakePcpMapResponse(7812, 7812, "203.0.113.7", 3600, nonce);
  PcpMapReply reply;
  CHECK(DecodePcpMapResponse(response.data(), response.size(), request, &reply));
  CHECK_EQ(reply.result_code, 0);
  CHECK_EQ(reply.external_port, 7812);
  CHECK(reply.external_ipv4 == "203.0.113.7");
  CHECK_EQ(reply.lifetime_seconds, 3600u);
  // 版本/opcode 不对必须拒绝（否则会把别家的包当成自己的应答）。
  std::vector<std::uint8_t> wrong = response;
  wrong[1] = 0x01;
  PcpMapReply ignored;
  CHECK(!DecodePcpMapResponse(wrong.data(), wrong.size(), request, &ignored));
  // nonce 或 internal_port 对不上必须拒绝（NYCD-351 N-10）。
  std::vector<std::uint8_t> wrong_nonce = response;
  wrong_nonce[24] ^= 0xFF;
  CHECK(!DecodePcpMapResponse(wrong_nonce.data(), wrong_nonce.size(), request, &ignored));
  std::vector<std::uint8_t> wrong_port = response;
  wrong_port[41] ^= 0x01;
  CHECK(!DecodePcpMapResponse(wrong_port.data(), wrong_port.size(), request, &ignored));
}

TEST(port_map_natpmp_layout_and_decode) {
  const std::vector<std::uint8_t> request = EncodeNatPmpMapRequest(7812, 7812, 3600);
  CHECK_EQ(request.size(), 12u);
  CHECK_EQ(request[0], 0);  // version 0
  CHECK_EQ(request[1], 2);  // opcode: TCP map
  CHECK_EQ(request[4], 0x1E);
  CHECK_EQ(request[5], 0x84);
  CHECK_EQ(request[11], 0x10);  // lifetime 3600 低位

  const std::vector<std::uint8_t> response = MakeNatPmpMapResponse(7812, 7812, 3600);
  nycdesk::host::NatPmpMapReply reply;
  CHECK(DecodeNatPmpMapResponse(response.data(), response.size(), &reply));
  CHECK_EQ(reply.result_code, 0);
  CHECK_EQ(reply.external_port, 7812);
  CHECK_EQ(reply.internal_port, 7812);

  const std::vector<std::uint8_t> query = EncodeNatPmpExternalIpRequest();
  CHECK_EQ(query.size(), 2u);
  const std::vector<std::uint8_t> ip = MakeNatPmpExternalIpResponse("198.51.100.4");
  std::string text;
  CHECK(DecodeNatPmpExternalIpResponse(ip.data(), ip.size(), &text));
  CHECK(text == "198.51.100.4");
}

TEST(port_map_ssdp_and_xml_extract) {
  const std::string ssdp =
      "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nlocation: "
      "http://127.0.0.1:1234/desc.xml\r\nST: urn:schemas-upnp-org:device:"
      "InternetGatewayDevice:1\r\n\r\n";
  std::string location;
  CHECK(ExtractLocationFromSsdpResponse(ssdp, &location));
  CHECK(location == "http://127.0.0.1:1234/desc.xml");

  const std::string description =
      "<root><device><serviceList><service><serviceType>urn:schemas-upnp-org:service:"
      "WANIPConnection:1</serviceType><controlURL>/ctl/IPConn</controlURL></service>"
      "</serviceList></device></root>";
  nycdesk::host::WanService service;
  CHECK(ExtractWanService(description, &service));
  CHECK(service.control_url == "/ctl/IPConn");
  CHECK(service.service_type == "urn:schemas-upnp-org:service:WANIPConnection:1");

  std::string text;
  CHECK(ExtractXmlText("<a><NewExternalIPAddress>203.0.113.9</NewExternalIPAddress></a>",
                       "NewExternalIPAddress", &text));
  CHECK(text == "203.0.113.9");
}

TEST(port_map_wan_ip_classification) {
  CHECK(ClassifyWanIp("100.64.3.9") == PortMapState::kCgnat);
  CHECK(ClassifyWanIp("100.127.255.1") == PortMapState::kCgnat);
  CHECK(ClassifyWanIp("192.168.1.1") == PortMapState::kPrivateWan);
  CHECK(ClassifyWanIp("10.0.0.1") == PortMapState::kPrivateWan);
  CHECK(ClassifyWanIp("203.0.113.7") == PortMapState::kMapped);
  CHECK(ClassifyWanIp("0.0.0.0") == PortMapState::kFailed);
  CHECK(ClassifyWanIp("not-an-ip") == PortMapState::kFailed);
}

TEST(port_map_cgnat_is_not_registered) {
  PortMapConfig config = MakeConfig(0, 0);
  PortMapOutcome outcome;
  outcome.state = PortMapState::kCgnat;
  outcome.provider = "upnp";
  outcome.external_ipv4 = "100.64.3.9";
  outcome.external_port = 7812;
  const WanRegistration registration = nycdesk::host::DecideWanRegistration(config, outcome);
  // 不登记（登记出去就是谎报公网可达），日志里必须出现 cgnat 与 WAN IP。
  CHECK(!registration.register_candidate);
  CHECK(registration.log_line.find("wan_map=cgnat") != std::string::npos);
  CHECK(registration.log_line.find("100.64.3.9") != std::string::npos);

  outcome.state = PortMapState::kMapped;
  outcome.external_ipv4 = "203.0.113.7";
  const WanRegistration mapped = nycdesk::host::DecideWanRegistration(config, outcome);
  CHECK(mapped.register_candidate);
  CHECK(mapped.log_line.find("wan_map=ok") != std::string::npos);
  CHECK(mapped.log_line.find("ext_port=7812") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 真 loopback：PCP
// ---------------------------------------------------------------------------

TEST(port_map_pcp_maps_renews_and_releases) {
  FakePcpRouter pcp;
  CHECK(pcp.Start());

  const PortMapConfig config = MakeConfig(pcp.server.port(), 0);
  PortMapSession session(config, nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  const nycdesk::Status started = session.Start(&outcome);
  CHECK(nycdesk::IsOk(started));
  CHECK(outcome.state == PortMapState::kMapped);
  CHECK(outcome.provider == "pcp");
  CHECK(outcome.external_ipv4 == "203.0.113.7");
  CHECK_EQ(outcome.external_port, 7812);
  CHECK(session.mapped());
  {
    CHECK_EQ(pcp.count(), 1u);
    const PcpSeen first = pcp.at(0);
    CHECK_EQ(first.client_ip, std::string("192.168.110.228"));
    CHECK_EQ(first.internal_port, 7812);
    CHECK_EQ(first.lifetime, 3600u);
  }

  // 续租：同一外部端口、lifetime 仍是租期。
  PortMapOutcome renewed;
  CHECK(nycdesk::IsOk(session.Renew(&renewed)));
  {
    CHECK_EQ(pcp.count(), 2u);
    const PcpSeen second = pcp.at(1);
    CHECK_EQ(second.suggested_port, 7812);
    CHECK_EQ(second.lifetime, 3600u);
  }

  // 回收：lifetime = 0（PCP 的删除语义）。
  session.Release();
  {
    CHECK_EQ(pcp.count(), 3u);
    const PcpSeen third = pcp.at(2);
    CHECK_EQ(third.lifetime, 0u);
    CHECK_EQ(third.suggested_port, 7812);
  }
  CHECK(!session.mapped());
  pcp.server.Stop();
}

TEST(port_map_pcp_cgnat_wan_ip_is_reported_and_released) {
  FakePcpRouter pcp;
  // 路由器自己也在运营商 NAT 后面：WAN IP 是 100.64/10。
  pcp.external_ip = "100.64.3.9";
  CHECK(pcp.Start());

  PortMapSession session(MakeConfig(pcp.server.port(), 0), nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.state == PortMapState::kCgnat);
  // 关键：不可达的映射不算"映射成功"，宿主据此不登记候选。
  CHECK(!session.mapped());
  CHECK(outcome.reason.find("NAT") != std::string::npos);
  const WanRegistration registration =
      nycdesk::host::DecideWanRegistration(MakeConfig(pcp.server.port(), 0), outcome);
  CHECK(!registration.register_candidate);
  CHECK(registration.log_line.find("cgnat") != std::string::npos);

  session.Release();
  CHECK_EQ(pcp.count(), 2u);
  CHECK_EQ(pcp.at(1).lifetime, 0u);
  pcp.server.Stop();
}

// N-10：来源端口不对的 PCP 应答必须忽略（旧实现只看 version/opcode，会登记伪造的端口）。
TEST(port_map_pcp_ignores_spoofed_source_port) {
  FakeUdpServer server;
  CHECK(server.Start([&](const std::vector<std::uint8_t>& request) {
    const PcpSeen parsed = ParsePcpRequest(request);
    if (!parsed.valid) {
      return std::vector<std::uint8_t>();
    }
    const std::vector<std::uint8_t> spoof =
        MakePcpMapResponse(parsed.internal_port, 9999, "203.0.113.9", 3600, parsed.nonce);
    (void)server.SendFromOtherPort(spoof);
    return std::vector<std::uint8_t>();  // 真网关不回答：只有伪造包
  }));
  PortMapSession session(MakeTimeoutConfig(server.port(), 0),
                         nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.provider != "pcp");
  CHECK(outcome.external_port != 9999);
  server.Stop();
}

// N-15：回收失败不能谎报 released，且要保留 outcome 让析构/StopMaintenance 再试一次。
TEST(port_map_pcp_release_failure_is_reported_and_retried) {
  FakePcpRouter pcp;
  CHECK(pcp.Start());
  PortMapSession session(MakeConfig(pcp.server.port(), 0), nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  CHECK(nycdesk::IsOk(session.Start(&outcome)));
  CHECK(outcome.provider == "pcp");
  pcp.fail_release.store(true);
  session.Release();
  CHECK(session.outcome().provider == "pcp");
  CHECK_EQ(session.outcome().external_port, 7812);
  pcp.fail_release.store(false);
  session.StopMaintenance();
  CHECK(session.outcome().provider.empty());
  CHECK_EQ(session.outcome().external_port, 0);
  CHECK_EQ(pcp.count(), 3u);
  pcp.server.Stop();
}

// ---------------------------------------------------------------------------
// 真 loopback：NAT-PMP（PCP 先超时，链路自动落到第二家）
// ---------------------------------------------------------------------------

TEST(port_map_natpmp_maps_and_releases) {
  FakeUdpServer natpmp;
  std::mutex mu;
  std::vector<NatPmpSeen> seen;
  CHECK(natpmp.Start([&](const std::vector<std::uint8_t>& request) {
    if (request.size() < 2) {
      return std::vector<std::uint8_t>();
    }
    if (request[0] == 2) {
      return std::vector<std::uint8_t>();  // PCP 请求：不回答 → 客户端落到下一家
    }
    if (request[1] == 2) {
      const NatPmpSeen parsed = ParseNatPmpRequest(request);
      {
        std::lock_guard<std::mutex> lock(mu);
        seen.push_back(parsed);
      }
      return MakeNatPmpMapResponse(7812, 7812, parsed.lifetime);
    }
    if (request[1] == 0) {
      return MakeNatPmpExternalIpResponse("198.51.100.4");
    }
    return std::vector<std::uint8_t>();
  }));

  // pcp_port 指向同一个服务器（它不回 PCP）：验证"PCP 失败 → 自动落到 NAT-PMP"。
  PortMapSession session(MakeConfig(natpmp.port(), natpmp.port()),
                         nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.state == PortMapState::kMapped);
  CHECK(outcome.provider == "natpmp");
  CHECK(outcome.external_ipv4 == "198.51.100.4");
  CHECK_EQ(outcome.external_port, 7812);
  {
    std::lock_guard<std::mutex> lock(mu);
    CHECK_EQ(seen.size(), 1u);
    if (!seen.empty()) {
      CHECK_EQ(seen[0].internal_port, 7812);
      CHECK_EQ(seen[0].lifetime, 3600u);
    }
  }
  session.Release();
  {
    std::lock_guard<std::mutex> lock(mu);
    CHECK_EQ(seen.size(), 2u);
    if (seen.size() >= 2) {
      CHECK_EQ(seen[1].lifetime, 0u);
    }
  }
  natpmp.Stop();
}

// N-10：NAT-PMP 的 internal_port 对不上必须忽略（旧实现直接采信）。
TEST(port_map_natpmp_ignores_wrong_internal_port) {
  FakeUdpServer server;
  CHECK(server.Start([&](const std::vector<std::uint8_t>& request) {
    if (request.size() < 2 || request[0] == 2) {
      return std::vector<std::uint8_t>();
    }
    if (request[1] == 2) {
      return MakeNatPmpMapResponse(9999, 7812, 3600);
    }
    return std::vector<std::uint8_t>();
  }));
  PortMapSession session(MakeTimeoutConfig(server.port(), server.port()),
                         nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.provider != "natpmp");
  server.Stop();
}

// N-10：来源端口不对的 NAT-PMP 应答必须忽略。
TEST(port_map_natpmp_ignores_spoofed_source_port) {
  FakeUdpServer server;
  CHECK(server.Start([&](const std::vector<std::uint8_t>& request) {
    if (request.size() < 2 || request[0] == 2) {
      return std::vector<std::uint8_t>();
    }
    if (request[1] == 2) {
      const NatPmpSeen parsed = ParseNatPmpRequest(request);
      const std::vector<std::uint8_t> spoof =
          MakeNatPmpMapResponse(parsed.internal_port, 9999, 3600);
      (void)server.SendFromOtherPort(spoof);
    }
    return std::vector<std::uint8_t>();
  }));
  PortMapSession session(MakeTimeoutConfig(server.port(), server.port()),
                         nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.provider != "natpmp");
  CHECK(outcome.external_port != 9999);
  server.Stop();
}

// ---------------------------------------------------------------------------
// 真 loopback：UPnP（SSDP + 设备描述 + 三次 SOAP）
// ---------------------------------------------------------------------------

TEST(port_map_upnp_maps_renews_and_deletes) {
  FakeHttpServer http;
  std::mutex mu;
  std::vector<HttpSeen> seen;
  CHECK(http.Start([&](const HttpSeen& request) {
    if (request.method == "GET" && request.path == "/desc.xml") {
      return std::make_pair(
          200, std::string("<root><device><serviceList><service><serviceType>urn:schemas-upnp-org:"
                           "service:WANIPConnection:1</serviceType><controlURL>/ctl/IPConn"
                           "</controlURL></service></serviceList></device></root>"));
    }
    {
      std::lock_guard<std::mutex> lock(mu);
      seen.push_back(request);
    }
    if (request.soap_action == "GetExternalIPAddress") {
      return std::make_pair(
          200, SoapResponse("GetExternalIPAddress",
                            "<NewExternalIPAddress>203.0.113.9</NewExternalIPAddress>"));
    }
    if (request.soap_action == "AddPortMapping" ||
        request.soap_action == "DeletePortMapping") {
      return std::make_pair(200, SoapResponse(request.soap_action, ""));
    }
    return std::make_pair(500, std::string("unknown action"));
  }));

  const std::string location = "http://127.0.0.1:" + std::to_string(http.port()) + "/desc.xml";
  FakeUdpServer ssdp;
  CHECK(ssdp.Start([&](const std::vector<std::uint8_t>& request) {
    const std::string text(reinterpret_cast<const char*>(request.data()), request.size());
    if (text.rfind("M-SEARCH", 0) != 0) {
      return std::vector<std::uint8_t>();
    }
    const std::string response = "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nLOCATION: " +
                                 location +
                                 "\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1"
                                 "\r\n\r\n";
    return std::vector<std::uint8_t>(response.begin(), response.end());
  }));

  PortMapConfig config = MakeConfig(ssdp.port(), ssdp.port());
  config.ssdp_target = "127.0.0.1";
  config.ssdp_port = ssdp.port();
  PortMapSession session(config, nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(outcome.state == PortMapState::kMapped);
  CHECK(outcome.provider == "upnp");
  CHECK(outcome.external_ipv4 == "203.0.113.9");
  CHECK_EQ(outcome.external_port, 7812);
  {
    std::lock_guard<std::mutex> lock(mu);
    // GetExternalIPAddress + AddPortMapping
    CHECK_EQ(seen.size(), 2u);
    for (const HttpSeen& request : seen) {
      if (request.soap_action != "AddPortMapping") {
        continue;
      }
      CHECK(request.body.find("<NewInternalPort>7812</NewInternalPort>") != std::string::npos);
      CHECK(request.body.find("<NewExternalPort>7812</NewExternalPort>") != std::string::npos);
      CHECK(request.body.find("<NewProtocol>TCP</NewProtocol>") != std::string::npos);
      CHECK(request.body.find("192.168.110.228") != std::string::npos);
      CHECK(request.body.find("<NewLeaseDuration>3600</NewLeaseDuration>") != std::string::npos);
    }
  }

  PortMapOutcome renewed;
  CHECK(nycdesk::IsOk(session.Renew(&renewed)));
  {
    std::lock_guard<std::mutex> lock(mu);
    CHECK_EQ(seen.size(), 3u);
    CHECK(seen.back().soap_action == "AddPortMapping");
  }

  session.Release();
  {
    std::lock_guard<std::mutex> lock(mu);
    CHECK_EQ(seen.size(), 4u);
    CHECK(seen.back().soap_action == "DeletePortMapping");
    CHECK(seen.back().body.find("<NewExternalPort>7812</NewExternalPort>") !=
          std::string::npos);
  }
  ssdp.Stop();
  http.Stop();
}

// ---------------------------------------------------------------------------
// 续租线程：按间隔重发，停掉时回收
// ---------------------------------------------------------------------------

TEST(port_map_maintenance_renews_and_releases_on_stop) {
  FakePcpRouter pcp;
  CHECK(pcp.Start());

  PortMapConfig config = MakeConfig(pcp.server.port(), 0);
  config.renew_interval_ms = 120;  // 测试里把租期缩到毫秒级
  PortMapSession session(config, nycdesk::host::CreatePortMapIo());
  PortMapOutcome outcome;
  (void)session.Start(&outcome);
  CHECK(session.mapped());
  std::atomic<int> renewals{0};
  session.StartMaintenance([&](const PortMapOutcome& renewed) {
    if (renewed.reachable()) {
      ++renewals;
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(renewals.load() >= 1);
  session.StopMaintenance();
  // 至少一次协商 + 一次续租 + 一次回收，且最后一条必须是删除（lifetime 0）。
  CHECK(pcp.count() >= 3u);
  CHECK_EQ(pcp.at(pcp.count() - 1).lifetime, 0u);
  pcp.server.Stop();
}

TEST(port_map_no_gateway_is_reported) {
  // 网关既不在配置里、IO 也探不到：状态必须是 kNoGateway（人话里说明"不在局域网"），
  // 而不是静默当成"映射成功"。
  PortMapConfig config = MakeConfig(0, 0);
  config.gateway_ipv4.clear();
  class NoGatewayIo final : public nycdesk::host::PortMapIo {
   public:
    nycdesk::Status OpenDatagram(std::unique_ptr<nycdesk::host::Datagram>*) override {
      return nycdesk::Status::NotSupported;
    }
    nycdesk::Status Http(const nycdesk::host::HttpRequest&, std::uint32_t,
                         nycdesk::host::HttpResponse*) override {
      return nycdesk::Status::NotSupported;
    }
    nycdesk::Status DefaultGateway(std::string*) override { return nycdesk::Status::NotFound; }
  } io;
  const PortMapOutcome outcome = NegotiatePortMapping(config, io);
  CHECK(outcome.state == PortMapState::kNoGateway);
  CHECK(outcome.reason.find("网关") != std::string::npos);
}
