// 端口映射的实现（PCP / NAT-PMP / UPnP-IGD 的报文与协商，见头文件说明）。
//
// 三家协议都是手写报文：PCP 是固定 60 字节头 + MAP 体，NAT-PMP 是 12/16 字节的定长包，
// UPnP 是 SSDP + 明文 HTTP/SOAP。引第三方库会把"离线的 Windows 构建"这条既有约束打破，
// 而这三家真正要实现的只有一个动作：把 (内网端口) 换成 (公网 IP, 外部端口)。

#include "port_map.hpp"

#include "nycdesk/common/endian.hpp"
#include "nycdesk/net/ipv4.hpp"
#include "nycdesk/transport/net.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace host {
namespace {

std::string FormatV4(const std::uint8_t octets[4]) {
  char text[16];
  std::snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(octets[0]),
                static_cast<unsigned>(octets[1]), static_cast<unsigned>(octets[2]),
                static_cast<unsigned>(octets[3]));
  return text;
}

void PutU16(std::vector<std::uint8_t>* out, std::size_t offset, std::uint16_t value) {
  (*out)[offset] = static_cast<std::uint8_t>(value >> 8);
  (*out)[offset + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

void PutU32(std::vector<std::uint8_t>* out, std::size_t offset, std::uint32_t value) {
  (*out)[offset] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  (*out)[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  (*out)[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  (*out)[offset + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

std::uint16_t GetU16(const std::uint8_t* data, std::size_t offset) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[offset]) << 8) |
                                    static_cast<std::uint16_t>(data[offset + 1]));
}

std::uint32_t GetU32(const std::uint8_t* data, std::size_t offset) {
  return ReadBe32(data + offset);
}

// IPv4 在 PCP 里用 IPv4-mapped IPv6 表示（:::ffff:a.b.c.d）。
void PutV4Mapped(std::vector<std::uint8_t>* out, std::size_t offset, const unsigned char octets[4]) {
  (*out)[offset + 10] = 0xFF;
  (*out)[offset + 11] = 0xFF;
  for (std::size_t index = 0; index < 4; ++index) {
    (*out)[offset + 12 + index] = octets[index];
  }
}

std::vector<std::uint8_t> MakeNonce() {
  std::vector<std::uint8_t> nonce(12, 0);
  std::random_device device;
  for (std::size_t index = 0; index < nonce.size(); index += 4) {
    const std::uint32_t value = device();
    nonce[index] = static_cast<std::uint8_t>(value & 0xFF);
    nonce[index + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    nonce[index + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    nonce[index + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  }
  return nonce;
}

std::uint32_t RenewIntervalMs(const PortMapConfig& config) {
  if (config.renew_interval_ms != 0) {
    return config.renew_interval_ms;
  }
  std::uint32_t half = config.lease_seconds / 2;
  if (half < 30) {
    half = 30;
  }
  if (half > config.lease_seconds) {
    half = config.lease_seconds;
  }
  return half * 1000u;
}

std::string XmlEscape(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        out += c;
        break;
    }
  }
  return out;
}

std::string SoapEnvelope(const std::string& service_type, const std::string& action,
                         const std::string& arguments) {
  std::string body;
  body += "<?xml version=\"1.0\"?>\r\n";
  body += "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
          "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">\r\n";
  body += "<s:Body>\r\n";
  body += "<u:" + action + " xmlns:u=\"" + service_type + "\">";
  body += arguments;
  body += "</u:" + action + ">\r\n";
  body += "</s:Body>\r\n</s:Envelope>\r\n";
  return body;
}

std::string Argument(const char* name, const std::string& value) {
  return std::string("<") + name + ">" + XmlEscape(value) + "</" + name + ">";
}

// 把 LOCATION 拆成 (host, port, path)。只认 http://（IGD 的明文端口）。
bool ParseHttpUrl(std::string_view url, std::string* host, std::uint16_t* port, std::string* path) {
  const std::string_view prefix = "http://";
  if (url.rfind(prefix, 0) != 0) {
    return false;
  }
  std::string_view rest = url.substr(prefix.size());
  const std::size_t slash = rest.find('/');
  std::string_view authority = rest.substr(0, slash);
  *path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
  const std::size_t colon = authority.rfind(':');
  std::string_view host_part = authority;
  unsigned port_value = 80;
  if (colon != std::string_view::npos) {
    host_part = authority.substr(0, colon);
    const std::string_view port_text = authority.substr(colon + 1);
    if (port_text.empty() || port_text.size() > 5) {
      return false;
    }
    port_value = 0;
    for (const char c : port_text) {
      if (c < '0' || c > '9') {
        return false;
      }
      port_value = port_value * 10 + static_cast<unsigned>(c - '0');
    }
    if (port_value == 0 || port_value > 65535) {
      return false;
    }
  }
  if (host_part.empty()) {
    return false;
  }
  *host = std::string(host_part);
  *port = static_cast<std::uint16_t>(port_value);
  return true;
}

std::string JoinUrl(std::string_view location, const std::string& control_path) {
  std::string host;
  std::uint16_t port = 80;
  std::string path;
  if (!ParseHttpUrl(location, &host, &port, &path)) {
    return control_path;
  }
  if (control_path.rfind("http://", 0) == 0) {
    return control_path;
  }
  std::string url = "http://" + host;
  if (port != 80) {
    url += ":" + std::to_string(static_cast<unsigned>(port));
  }
  if (control_path.empty() || control_path[0] != '/') {
    url += "/";
  }
  url += control_path;
  return url;
}

bool SoapFailed(std::string_view body, std::string* detail) {
  std::string code;
  if (ExtractXmlText(body, "errorCode", &code)) {
    if (detail != nullptr) {
      *detail = "SOAP errorCode=" + code;
    }
    return true;
  }
  return false;
}

struct PcpAttemptResult {
  std::uint16_t external_port{0};
  std::string external_ipv4;
  std::uint32_t lease_seconds{0};
  std::string detail;
};

// 一次 PCP MAP 往返。suggested_port = 0 表示"随便给一个"。
Status PcpMap(const PortMapConfig& config, PortMapIo& io, const std::string& gateway,
              std::uint16_t suggested_port, std::uint32_t lifetime_seconds,
              PcpAttemptResult* result) {
  std::unique_ptr<Datagram> datagram;
  const Status opened = io.OpenDatagram(&datagram);
  if (!IsOk(opened) || datagram == nullptr) {
    result->detail = "打不开 UDP 套接字";
    return Status::IoError;
  }
  std::string client_ip = config.internal_ipv4;
  if (client_ip.empty()) {
    result->detail = "不知道本机 LAN IPv4，无法填写 PCP 请求";
    return Status::InvalidArgument;
  }
  PcpMapRequest request;
  request.client_ipv4 = client_ip;
  request.internal_port = config.internal_port;
  request.suggested_external_port = suggested_port;
  request.lifetime_seconds = lifetime_seconds;
  request.nonce = MakeNonce();
  const std::vector<std::uint8_t> bytes = EncodePcpMapRequest(request);
  const Status sent = datagram->SendTo(gateway, config.pcp_port, bytes.data(), bytes.size());
  if (!IsOk(sent)) {
    result->detail = "发送 PCP 请求失败";
    return sent;
  }
  // 等一个**属于本例**的响应：路由器可能同时回多个（重传），按来源端口 + nonce +
  // internal_port 过滤（NYCD-351 N-10）。
  nycdesk::transport::Deadline deadline =
      nycdesk::transport::Deadline::AfterMillis(config.timeout_ms);
  for (;;) {
    if (deadline.expired()) {
      result->detail = "PCP 请求无响应（路由器未启用 PCP）";
      return Status::Timeout;
    }
    std::uint8_t buffer[256]{};
    std::size_t got = 0;
    std::string from_host;
    std::uint16_t from_port = 0;
    const Status received = datagram->RecvFrom(deadline.RemainingMs(), buffer, sizeof(buffer), &got,
                                               &from_host, &from_port);
    if (received == Status::Timeout) {
      result->detail = "PCP 请求无响应（路由器未启用 PCP）";
      return Status::Timeout;
    }
    if (!IsOk(received)) {
      result->detail = "PCP 接收失败";
      return received;
    }
    if (from_host != gateway || from_port != config.pcp_port) {
      continue;
    }
    PcpMapReply reply;
    if (!DecodePcpMapResponse(buffer, got, request, &reply)) {
      continue;
    }
    if (reply.result_code != 0) {
      char text[64];
      std::snprintf(text, sizeof(text), "PCP 结果码 %u", static_cast<unsigned>(reply.result_code));
      result->detail = text;
      return Status::IoError;
    }
    result->external_port = reply.external_port;
    result->external_ipv4 = reply.external_ipv4;
    result->lease_seconds = reply.lifetime_seconds;
    return Status::Ok;
  }
}

struct NatPmpAttemptResult {
  std::uint16_t external_port{0};
  std::string external_ipv4;
  std::uint32_t lease_seconds{0};
  std::string detail;
};

Status NatPmpMap(const PortMapConfig& config, PortMapIo& io, const std::string& gateway,
                 std::uint16_t suggested_port, std::uint32_t lifetime_seconds,
                 NatPmpAttemptResult* result) {
  std::unique_ptr<Datagram> datagram;
  const Status opened = io.OpenDatagram(&datagram);
  if (!IsOk(opened) || datagram == nullptr) {
    result->detail = "打不开 UDP 套接字";
    return Status::IoError;
  }
  const std::vector<std::uint8_t> bytes =
      EncodeNatPmpMapRequest(config.internal_port, suggested_port, lifetime_seconds);
  const Status sent = datagram->SendTo(gateway, config.natpmp_port, bytes.data(), bytes.size());
  if (!IsOk(sent)) {
    result->detail = "发送 NAT-PMP 请求失败";
    return sent;
  }
  // 与 PCP 同一条纪律：只认网关端口回来的、internal_port 对得上的映射应答（N-10）。
  nycdesk::transport::Deadline deadline =
      nycdesk::transport::Deadline::AfterMillis(config.timeout_ms);
  for (;;) {
    if (deadline.expired()) {
      result->detail = "NAT-PMP 请求无响应（路由器未启用 NAT-PMP）";
      return Status::Timeout;
    }
    std::uint8_t buffer[256]{};
    std::size_t got = 0;
    std::string from_host;
    std::uint16_t from_port = 0;
    const Status received = datagram->RecvFrom(deadline.RemainingMs(), buffer, sizeof(buffer), &got,
                                               &from_host, &from_port);
    if (received == Status::Timeout) {
      result->detail = "NAT-PMP 请求无响应（路由器未启用 NAT-PMP）";
      return Status::Timeout;
    }
    if (!IsOk(received)) {
      result->detail = "NAT-PMP 接收失败";
      return received;
    }
    if (from_host != gateway || from_port != config.natpmp_port) {
      continue;
    }
    NatPmpMapReply reply;
    if (!DecodeNatPmpMapResponse(buffer, got, &reply) ||
        reply.internal_port != config.internal_port) {
      continue;
    }
    if (reply.result_code != 0) {
      char text[64];
      std::snprintf(text, sizeof(text), "NAT-PMP 结果码 %u",
                    static_cast<unsigned>(reply.result_code));
      result->detail = text;
      return Status::IoError;
    }
    result->external_port = reply.external_port;
    result->lease_seconds = reply.lifetime_seconds;
    break;
  }
  if (lifetime_seconds == 0) {
    return Status::Ok;  // 删除请求不需要外部地址
  }

  // 映射响应里没有 WAN IP，单独问一次。
  const std::vector<std::uint8_t> query = EncodeNatPmpExternalIpRequest();
  const Status asked = datagram->SendTo(gateway, config.natpmp_port, query.data(), query.size());
  if (!IsOk(asked)) {
    result->detail = "NAT-PMP 外部地址请求发送失败";
    return asked;
  }
  deadline = nycdesk::transport::Deadline::AfterMillis(config.timeout_ms);
  for (;;) {
    if (deadline.expired()) {
      result->detail = "NAT-PMP 没回答外部地址（拿不到 WAN IP，候选无从登记）";
      return Status::Timeout;
    }
    std::uint8_t buffer[256]{};
    std::size_t got = 0;
    std::string from_host;
    std::uint16_t from_port = 0;
    const Status answered = datagram->RecvFrom(deadline.RemainingMs(), buffer, sizeof(buffer), &got,
                                               &from_host, &from_port);
    if (!IsOk(answered)) {
      result->detail = "NAT-PMP 没回答外部地址（拿不到 WAN IP，候选无从登记）";
      return Status::Timeout;
    }
    if (from_host != gateway || from_port != config.natpmp_port) {
      continue;
    }
    if (!DecodeNatPmpExternalIpResponse(buffer, got, &result->external_ipv4)) {
      continue;
    }
    return Status::Ok;
  }
}

std::string AddMappingArgs(const PortMapConfig& config, std::uint16_t external_port,
                          std::uint32_t lease_seconds) {
  return Argument("NewRemoteHost", "") + Argument("NewExternalPort", std::to_string(external_port)) +
         Argument("NewProtocol", "TCP") +
         Argument("NewInternalPort", std::to_string(config.internal_port)) +
         Argument("NewInternalClient", config.internal_ipv4) + Argument("NewEnabled", "1") +
         Argument("NewPortMappingDescription", config.description) +
         Argument("NewLeaseDuration", std::to_string(lease_seconds));
}

std::string DeleteMappingArgs(std::uint16_t external_port) {
  return Argument("NewRemoteHost", "") + Argument("NewExternalPort", std::to_string(external_port)) +
         Argument("NewProtocol", "TCP");
}

struct UpnpAttemptResult {
  std::uint16_t external_port{0};
  std::string external_ipv4;
  std::uint32_t lease_seconds{0};
  std::string detail;
};

constexpr char kSsdpSearch[] =
    "M-SEARCH * HTTP/1.1\r\n"
    "HOST: 239.255.255.250:1900\r\n"
    "MAN: \"ssdp:discover\"\r\n"
    "MX: 1\r\n"
    "ST: %s\r\n"
    "\r\n";

// SSDP 搜索 → IGD 描述 → WAN 服务（controlURL + serviceType）。
bool FindWanService(const PortMapConfig& config, PortMapIo& io, std::string* location,
                    WanService* service, std::string* detail) {
  std::unique_ptr<Datagram> datagram;
  const Status opened = io.OpenDatagram(&datagram);
  if (!IsOk(opened) || datagram == nullptr) {
    *detail = "打不开 UDP 套接字（SSDP 无法发出）";
    return false;
  }
  const char* targets[] = {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "ssdp:all"};
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(config.ssdp_timeout_ms);
  for (std::size_t attempt = 0; attempt < 2 && location->empty(); ++attempt) {
    char search[320];
    std::snprintf(search, sizeof(search), kSsdpSearch, targets[attempt]);
    const std::string payload(search);
    (void)datagram->SendTo(config.ssdp_target, config.ssdp_port,
                           reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    // 第一轮只用一半预算，留另一半给 ssdp:all 兜底。
    const auto attempt_deadline =
        attempt == 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(
                                                        config.ssdp_timeout_ms / 2)
                     : deadline;
    while (std::chrono::steady_clock::now() < attempt_deadline && location->empty()) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            attempt_deadline - std::chrono::steady_clock::now())
                            .count();
      if (left <= 0) {
        break;
      }
      std::uint8_t buffer[2048]{};
      std::size_t got = 0;
      const Status received = datagram->RecvFrom(
          static_cast<std::uint32_t>(left), buffer, sizeof(buffer), &got, nullptr, nullptr);
      if (received == Status::Timeout) {
        break;
      }
      if (!IsOk(received)) {
        // **不能 `continue`**：`select` 报可读但 `recvfrom` 失败（ICMP 端口不可达会让
        // Winsock 把 UDP 套接字置成 WSAECONNRESET）时，下一轮 `select` 立刻又返回可读，
        // 于是这里变成 100% CPU 的空转 —— 直到 deadline 才退出。socket 已经坏了，
        // 重试不会好，直接放弃这一轮。
        break;
      }
      const std::string response(reinterpret_cast<const char*>(buffer), got);
      std::string candidate;
      if (ExtractLocationFromSsdpResponse(response, &candidate) && !candidate.empty()) {
        *location = candidate;
      }
    }
  }
  if (location->empty()) {
    *detail = "SSDP 没发现 IGD（路由器关闭了 UPnP）";
    return false;
  }
  std::string host;
  std::uint16_t port = 80;
  std::string path;
  if (!ParseHttpUrl(*location, &host, &port, &path)) {
    *detail = "IGD 的 LOCATION 不是 http:// 地址：" + *location;
    return false;
  }
  HttpRequest request;
  request.host = host;
  request.port = port;
  request.path = path;
  request.method = "GET";
  request.headers.emplace_back("Connection", "close");
  HttpResponse response;
  const Status fetched = io.Http(request, config.timeout_ms, &response);
  if (!IsOk(fetched) || response.status_code != 200) {
    *detail = "取 IGD 设备描述失败（HTTP " + std::to_string(response.status_code) + "）";
    return false;
  }
  if (!ExtractWanService(response.body, service) || service->control_url.empty()) {
    *detail = "IGD 描述里没有 WANIPConnection/WANPPPConnection 服务";
    return false;
  }
  service->control_url = JoinUrl(*location, service->control_url);
  return true;
}

bool SoapCall(const PortMapConfig& config, PortMapIo& io, const std::string& control_url,
              const std::string& service_type, const std::string& action, const std::string& args,
              std::string* body, std::string* detail) {
  std::string host;
  std::uint16_t port = 80;
  std::string path;
  if (!ParseHttpUrl(control_url, &host, &port, &path)) {
    *detail = "controlURL 不是 http:// 地址：" + control_url;
    return false;
  }
  HttpRequest request;
  request.host = host;
  request.port = port;
  request.path = path;
  request.method = "POST";
  request.headers.emplace_back("Content-Type", "text/xml; charset=\"utf-8\"");
  request.headers.emplace_back("SOAPAction", "\"" + service_type + "#" + action + "\"");
  request.headers.emplace_back("Connection", "close");
  request.body = SoapEnvelope(service_type, action, args);
  HttpResponse response;
  const Status posted = io.Http(request, config.timeout_ms, &response);
  if (!IsOk(posted)) {
    *detail = "SOAP " + action + " 请求失败";
    return false;
  }
  if (response.status_code != 200) {
    *detail = "SOAP " + action + " 返回 HTTP " + std::to_string(response.status_code);
    return false;
  }
  if (SoapFailed(response.body, detail)) {
    return false;
  }
  *body = response.body;
  return true;
}

Status UpnpMap(const PortMapConfig& config, PortMapIo& io, std::uint16_t suggested_port,
               std::uint32_t lifetime_seconds, UpnpAttemptResult* result) {
  std::string location;
  WanService service;
  if (!FindWanService(config, io, &location, &service, &result->detail)) {
    return Status::NotFound;
  }
  std::string body;
  if (!SoapCall(config, io, service.control_url, service.service_type, "GetExternalIPAddress",
                "", &body, &result->detail)) {
    return Status::IoError;
  }
  if (!ExtractXmlText(body, "NewExternalIPAddress", &result->external_ipv4) ||
      result->external_ipv4.empty()) {
    result->detail = "IGD 没给 NewExternalIPAddress";
    return Status::IoError;
  }
  const std::string args = AddMappingArgs(config, suggested_port, lifetime_seconds);
  if (!SoapCall(config, io, service.control_url, service.service_type, "AddPortMapping", args,
                &body, &result->detail)) {
    return Status::IoError;
  }
  result->external_port = suggested_port;
  result->lease_seconds = lifetime_seconds;
  return Status::Ok;
}

PortMapOutcome OutcomeFromWanIp(const std::string& provider, const std::string& wan_ip,
                                std::uint16_t external_port, std::uint32_t lease_seconds) {
  PortMapOutcome outcome;
  outcome.provider = provider;
  outcome.external_ipv4 = wan_ip;
  outcome.external_port = external_port;
  outcome.lease_seconds = lease_seconds;
  outcome.state = ClassifyWanIp(wan_ip);
  switch (outcome.state) {
    case PortMapState::kMapped:
      outcome.reason = provider + " 映射成功";
      break;
    case PortMapState::kCgnat:
      outcome.reason = "WAN IP " + wan_ip +
                       " 属于运营商级 NAT（100.64.0.0/10）：外部端口在公网上打不进来";
      break;
    case PortMapState::kPrivateWan:
      outcome.reason = "WAN IP " + wan_ip + " 是私有地址：路由器上一级没有公网地址";
      break;
    case PortMapState::kFailed:
      outcome.reason = "WAN IP " + wan_ip + " 不是合法 IPv4";
      break;
    case PortMapState::kNoGateway:
    case PortMapState::kNoLocalPort:
      outcome.reason = "WAN IP " + wan_ip + " 不可用";
      break;
  }
  return outcome;
}

}  // namespace

// ---------------------------------------------------------------------------
// 报文编解码
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> EncodePcpMapRequest(const PcpMapRequest& request) {
  std::vector<std::uint8_t> out(60, 0);
  out[0] = 2;  // version
  out[1] = 1;  // opcode MAP（R=0）
  PutU32(&out, 4, request.lifetime_seconds);
  unsigned char octets[4]{};
  if (!nycdesk::net::ParseIpv4Dotted(request.client_ipv4, octets)) {
    // 地址非法时仍给出一个可解析的报文（全零），调用方本来也不会拿它去发。
    octets[0] = octets[1] = octets[2] = octets[3] = 0;
  }
  PutV4Mapped(&out, 8, octets);
  for (std::size_t index = 0; index < 12; ++index) {
    out[24 + index] = index < request.nonce.size() ? request.nonce[index] : 0;
  }
  out[36] = 6;  // protocol: TCP
  PutU16(&out, 40, request.internal_port);
  PutU16(&out, 42, request.suggested_external_port);
  // 44..59 保持全零 = suggested external IP 未指定，由路由器决定。
  return out;
}

bool DecodePcpMapResponse(const std::uint8_t* data, std::size_t size, const PcpMapRequest& request,
                          PcpMapReply* reply) {
  if (data == nullptr || reply == nullptr || size < 60) {
    return false;
  }
  if (data[0] != 2 || data[1] != 0x81) {  // version 2 + R=1 + opcode MAP
    return false;
  }
  for (std::size_t index = 0; index < 12; ++index) {
    const std::uint8_t expected = index < request.nonce.size() ? request.nonce[index] : 0;
    if (data[24 + index] != expected) {
      return false;
    }
  }
  if (GetU16(data, 40) != request.internal_port) {
    return false;
  }
  reply->result_code = data[3];
  reply->lifetime_seconds = GetU32(data, 4);
  reply->internal_port = GetU16(data, 40);
  reply->external_port = GetU16(data, 42);
  reply->external_ipv4 = FormatV4(data + 56);  // 44..59 是 IPv4-mapped，末 4 字节是地址
  return true;
}

std::vector<std::uint8_t> EncodeNatPmpMapRequest(std::uint16_t internal_port,
                                                 std::uint16_t suggested_external_port,
                                                 std::uint32_t lifetime_seconds) {
  std::vector<std::uint8_t> out(12, 0);
  out[0] = 0;  // version
  out[1] = 2;  // opcode: TCP 端口映射
  PutU16(&out, 4, internal_port);
  PutU16(&out, 6, suggested_external_port);
  PutU32(&out, 8, lifetime_seconds);
  return out;
}

bool DecodeNatPmpMapResponse(const std::uint8_t* data, std::size_t size, NatPmpMapReply* reply) {
  if (data == nullptr || reply == nullptr || size < 16) {
    return false;
  }
  if (data[0] != 0 || data[1] != 130) {  // version 0 + (128 + opcode 2)
    return false;
  }
  reply->result_code = GetU16(data, 2);
  reply->internal_port = GetU16(data, 8);
  reply->external_port = GetU16(data, 10);
  reply->lifetime_seconds = GetU32(data, 12);
  return true;
}

std::vector<std::uint8_t> EncodeNatPmpExternalIpRequest() { return std::vector<std::uint8_t>{0, 0}; }

bool DecodeNatPmpExternalIpResponse(const std::uint8_t* data, std::size_t size,
                                    std::string* ipv4) {
  if (data == nullptr || ipv4 == nullptr || size < 12) {
    return false;
  }
  if (data[0] != 0 || data[1] != 128) {  // version 0 + (128 + opcode 0)
    return false;
  }
  if (GetU16(data, 2) != 0) {
    return false;
  }
  *ipv4 = FormatV4(data + 8);
  return true;
}

bool ExtractXmlText(std::string_view xml, std::string_view tag, std::string* out) {
  if (out == nullptr) {
    return false;
  }
  const std::string open = "<" + std::string(tag) + ">";
  const std::string close = "</" + std::string(tag) + ">";
  const std::size_t begin = xml.find(open);
  if (begin == std::string_view::npos) {
    return false;
  }
  const std::size_t value_begin = begin + open.size();
  const std::size_t end = xml.find(close, value_begin);
  if (end == std::string_view::npos) {
    return false;
  }
  *out = std::string(xml.substr(value_begin, end - value_begin));
  return true;
}

bool ExtractWanService(std::string_view xml, WanService* out) {
  if (out == nullptr) {
    return false;
  }
  const char* types[] = {"urn:schemas-upnp-org:service:WANIPConnection:1",
                         "urn:schemas-upnp-org:service:WANIPConnection:2",
                         "urn:schemas-upnp-org:service:WANPPPConnection:1"};
  for (const char* type : types) {
    const std::size_t type_at = xml.find(type);
    if (type_at == std::string_view::npos) {
      continue;
    }
    // controlURL 在同一个 <service> 块里、serviceType 之后（SOAP 描述的标准顺序）。
    const std::size_t block_end = xml.find("</service>", type_at);
    const std::string_view block =
        block_end == std::string_view::npos ? xml.substr(type_at) : xml.substr(type_at, block_end - type_at);
    std::string url;
    if (!ExtractXmlText(block, "controlURL", &url) || url.empty()) {
      continue;
    }
    out->service_type = type;
    out->control_url = url;
    return true;
  }
  return false;
}

bool ExtractLocationFromSsdpResponse(std::string_view response, std::string* out_location) {
  if (out_location == nullptr) {
    return false;
  }
  const std::string_view key = "location:";
  std::string_view text = response;
  std::size_t at = 0;
  // 头名大小写不敏感（不同 IGD 的写法不一致）。
  std::string lowered(text);
  for (char& c : lowered) {
    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  }
  at = lowered.find(key);
  if (at == std::string::npos) {
    return false;
  }
  at += key.size();
  while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) {
    ++at;
  }
  std::size_t end = at;
  while (end < text.size() && text[end] != '\r' && text[end] != '\n') {
    ++end;
  }
  std::string_view value = text.substr(at, end - at);
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
    value.remove_suffix(1);
  }
  if (value.empty()) {
    return false;
  }
  *out_location = std::string(value);
  return true;
}

PortMapState ClassifyWanIp(std::string_view wan_ipv4) {
  unsigned char octets[4]{};
  if (!nycdesk::net::ParseIpv4Dotted(wan_ipv4, octets)) {
    return PortMapState::kFailed;
  }
  if (octets[0] == 0 || octets[0] >= 224) {
    return PortMapState::kFailed;
  }
  if (octets[0] == 100 && octets[1] >= 64 && octets[1] <= 127) {
    return PortMapState::kCgnat;
  }
  const bool private_v4 = octets[0] == 10 || (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) ||
                          (octets[0] == 192 && octets[1] == 168) ||
                          (octets[0] == 169 && octets[1] == 254) || octets[0] == 127;
  return private_v4 ? PortMapState::kPrivateWan : PortMapState::kMapped;
}

PortMapOutcome NegotiatePortMapping(const PortMapConfig& config, PortMapIo& io) {
  PortMapOutcome outcome;
  if (config.internal_port == 0) {
    outcome.state = PortMapState::kNoLocalPort;
    outcome.reason = "没有本地监听端口，无从映射";
    return outcome;
  }
  std::string gateway = config.gateway_ipv4;
  if (gateway.empty()) {
    const Status probed = io.DefaultGateway(&gateway);
    if (!IsOk(probed) || gateway.empty()) {
      outcome.state = PortMapState::kNoGateway;
      outcome.reason = "找不到默认网关（本机不在局域网，或没有默认路由）";
      return outcome;
    }
  }

  // 1) PCP（RFC 6887）：最新、能给出完整 (WAN IP, 外部端口)。
  {
    PcpAttemptResult result;
    const Status status = PcpMap(config, io, gateway, config.internal_port, config.lease_seconds,
                                 &result);
    if (IsOk(status) && result.external_port != 0) {
      return OutcomeFromWanIp("pcp", result.external_ipv4, result.external_port,
                              result.lease_seconds);
    }
    std::fprintf(stderr, "host: PCP 映射未成功（%s：%s）\n", StatusName(status),
                 result.detail.c_str());
  }
  // 2) NAT-PMP（RFC 6886）：PCP 的上一代，家用路由器上更常见。
  {
    NatPmpAttemptResult result;
    const Status status = NatPmpMap(config, io, gateway, config.internal_port,
                                    config.lease_seconds, &result);
    if (IsOk(status) && result.external_port != 0) {
      return OutcomeFromWanIp("natpmp", result.external_ipv4, result.external_port,
                              result.lease_seconds);
    }
    std::fprintf(stderr, "host: NAT-PMP 映射未成功（%s：%s）\n", StatusName(status),
                 result.detail.c_str());
  }
  // 3) UPnP-IGD：兼容面最广，但要走 SSDP + 两次 SOAP。
  {
    UpnpAttemptResult result;
    const Status status = UpnpMap(config, io, config.internal_port, config.lease_seconds, &result);
    if (IsOk(status) && result.external_port != 0) {
      return OutcomeFromWanIp("upnp", result.external_ipv4, result.external_port,
                              result.lease_seconds);
    }
    std::fprintf(stderr, "host: UPnP 映射未成功（%s：%s）\n", StatusName(status),
                 result.detail.c_str());
  }
  outcome.state = PortMapState::kFailed;
  outcome.reason = "PCP / NAT-PMP / UPnP 都没能建立映射（路由器可能关闭了自动端口映射）";
  return outcome;
}

WanRegistration DecideWanRegistration(const PortMapConfig& config, const PortMapOutcome& outcome) {
  WanRegistration registration;
  char line[600];
  switch (outcome.state) {
    case PortMapState::kMapped:
      registration.register_candidate = true;
      std::snprintf(line, sizeof(line),
                    "wan_map=ok provider=%s wan_ip=%s ext_port=%u int_port=%u lease_s=%u",
                    outcome.provider.c_str(), outcome.external_ipv4.c_str(),
                    static_cast<unsigned>(outcome.external_port),
                    static_cast<unsigned>(config.internal_port),
                    static_cast<unsigned>(outcome.lease_seconds));
      break;
    case PortMapState::kCgnat:
      std::snprintf(line, sizeof(line),
                    "wan_map=cgnat wan_ip=%s ext_port=%u int_port=%u reason=%s",
                    outcome.external_ipv4.c_str(),
                    static_cast<unsigned>(outcome.external_port),
                    static_cast<unsigned>(config.internal_port), outcome.reason.c_str());
      break;
    case PortMapState::kPrivateWan:
      std::snprintf(line, sizeof(line),
                    "wan_map=private wan_ip=%s ext_port=%u int_port=%u reason=%s",
                    outcome.external_ipv4.c_str(),
                    static_cast<unsigned>(outcome.external_port),
                    static_cast<unsigned>(config.internal_port), outcome.reason.c_str());
      break;
    case PortMapState::kFailed:
    case PortMapState::kNoGateway:
    case PortMapState::kNoLocalPort:
      std::snprintf(line, sizeof(line), "wan_map=unavailable reason=%s", outcome.reason.c_str());
      break;
  }
  registration.log_line = line;
  return registration;
}

// ---------------------------------------------------------------------------
// 会话
// ---------------------------------------------------------------------------

class PortMapSession::Worker {
 public:
  std::thread thread;
  std::mutex mu;
  std::condition_variable cv;
  bool stop{false};
};

PortMapSession::PortMapSession(PortMapConfig config, std::unique_ptr<PortMapIo> io)
    : config_(std::move(config)), io_(std::move(io)) {}

PortMapSession::~PortMapSession() { StopMaintenance(); }

Status PortMapSession::Start(PortMapOutcome* out) {
  if (io_ == nullptr) {
    outcome_.state = PortMapState::kFailed;
    outcome_.reason = "内部错误：没有 IO 实现";
    if (out != nullptr) {
      *out = outcome_;
    }
    return Status::Internal;
  }
  outcome_ = NegotiatePortMapping(config_, *io_);
  if (out != nullptr) {
    *out = outcome_;
  }
  return outcome_.reachable() ? Status::Ok : Status::IoError;
}

// 续租 / 回收走同一个请求族：PCP 与 NAT-PMP 用 lifetime 区分"续租"和"删除"，
// UPnP 则必须显式 DeletePortMapping。所以三种 provider 各一段，不复用"协商整条链"
// —— 续租时换一家协议会把映射挪到另一个端口上，已登记的候选当场失效。
Status PortMapSession::ApplyLifetime(std::uint16_t external_port, std::uint32_t lifetime_seconds,
                                     PortMapOutcome* out) {
  if (io_ == nullptr) {
    return Status::Internal;
  }
  std::string gateway = config_.gateway_ipv4;
  if (outcome_.provider != "upnp" && gateway.empty()) {
    const Status probed = io_->DefaultGateway(&gateway);
    if (!IsOk(probed) || gateway.empty()) {
      if (out != nullptr) {
        out->reason = "续租/回收失败：找不到默认网关";
      }
      return Status::NotFound;
    }
  }
  if (outcome_.provider == "pcp") {
    PcpAttemptResult result;
    const Status status =
        PcpMap(config_, *io_, gateway, external_port, lifetime_seconds, &result);
    if (IsOk(status) && lifetime_seconds != 0 && result.external_port != external_port) {
      if (out != nullptr) {
        out->reason = "续租拿到的外部端口变了（" + std::to_string(result.external_port) +
                      "），已登记的候选作废，保持旧映射";
      }
      return Status::IoError;
    }
    if (out != nullptr && IsOk(status)) {
      *out = OutcomeFromWanIp("pcp", result.external_ipv4, result.external_port,
                              result.lease_seconds);
    }
    return status;
  }
  if (outcome_.provider == "natpmp") {
    NatPmpAttemptResult result;
    const Status status =
        NatPmpMap(config_, *io_, gateway, external_port, lifetime_seconds, &result);
    if (IsOk(status) && lifetime_seconds != 0 && result.external_port != external_port) {
      if (out != nullptr) {
        out->reason = "续租拿到的外部端口变了（" + std::to_string(result.external_port) + "）";
      }
      return Status::IoError;
    }
    if (out != nullptr && IsOk(status)) {
      *out = OutcomeFromWanIp("natpmp", result.external_ipv4, result.external_port,
                              result.lease_seconds);
    }
    return status;
  }
  if (outcome_.provider == "upnp") {
    std::string location;
    WanService service;
    std::string detail;
    if (!FindWanService(config_, *io_, &location, &service, &detail)) {
      if (out != nullptr) {
        out->reason = "续租失败：" + detail;
      }
      return Status::NotFound;
    }
    std::string body;
    if (lifetime_seconds == 0) {
      if (!SoapCall(config_, *io_, service.control_url, service.service_type, "DeletePortMapping",
                    DeleteMappingArgs(external_port), &body, &detail)) {
        if (out != nullptr) {
          out->reason = "回收失败：" + detail;
        }
        return Status::IoError;
      }
      return Status::Ok;
    }
    const std::string args = AddMappingArgs(config_, external_port, lifetime_seconds);
    if (!SoapCall(config_, *io_, service.control_url, service.service_type, "AddPortMapping", args,
                  &body, &detail)) {
      if (out != nullptr) {
        out->reason = "续租失败：" + detail;
      }
      return Status::IoError;
    }
    if (out != nullptr) {
      *out = outcome_;
      out->lease_seconds = lifetime_seconds;
      out->reason = "upnp 续租成功";
    }
    return Status::Ok;
  }
  return Status::NotSupported;
}

Status PortMapSession::Renew(PortMapOutcome* out) {
  PortMapOutcome renewed;
  if (!outcome_.reachable()) {
    if (out != nullptr) {
      *out = outcome_;
    }
    return Status::NotFound;
  }
  const Status status =
      ApplyLifetime(outcome_.external_port, config_.lease_seconds, &renewed);
  if (IsOk(status)) {
    // 续租不该改变 WAN IP/外部端口；真变了也如实记下来，但候选不会跟着改
    // （改登记要重连信令，属于另一件事）。
    if (!renewed.external_ipv4.empty()) {
      outcome_.external_ipv4 = renewed.external_ipv4;
    }
    outcome_.lease_seconds = renewed.lease_seconds != 0 ? renewed.lease_seconds
                                                        : config_.lease_seconds;
    outcome_.reason = renewed.reason;
    if (out != nullptr) {
      *out = outcome_;
    }
    return Status::Ok;
  }
  renewed.provider = outcome_.provider;
  renewed.external_ipv4 = outcome_.external_ipv4;
  renewed.external_port = outcome_.external_port;
  renewed.state = PortMapState::kFailed;
  if (out != nullptr) {
    *out = renewed;
  }
  return status;
}

void PortMapSession::Release() {
  // 判据是"曾经建出过映射"，不是"映射可达"：CGNAT 那种**建出来了却打不进来**的映射
  // 同样回收，否则路由器上会留一条没人用的僵尸映射。
  if (outcome_.provider.empty() || outcome_.external_port == 0) {
    return;
  }
  PortMapOutcome ignored;
  const Status status = ApplyLifetime(outcome_.external_port, 0, &ignored);
  if (!IsOk(status)) {
    // 失败时保留 outcome：析构/下一次 StopMaintenance 还能再试一次，日志也不谎报已回收
    // （NYCD-351 N-15）。
    std::fprintf(stdout, "wan_map=release_failed provider=%s ext_port=%u reason=%s\n",
                 outcome_.provider.c_str(), static_cast<unsigned>(outcome_.external_port),
                 ignored.reason.empty() ? StatusName(status) : ignored.reason.c_str());
    std::fflush(stdout);
    return;
  }
  std::fprintf(stdout, "wan_map=released provider=%s ext_port=%u\n",
               outcome_.provider.c_str(), static_cast<unsigned>(outcome_.external_port));
  std::fflush(stdout);
  outcome_.provider.clear();
  outcome_.external_port = 0;
  outcome_.state = PortMapState::kFailed;
  outcome_.reason = "已回收映射";
}

void PortMapSession::StartMaintenance(std::function<void(const PortMapOutcome&)> logger) {
  if (!outcome_.reachable() || worker_.get() != nullptr) {
    return;
  }
  worker_ = std::make_unique<Worker>();
  Worker* worker = worker_.get();
  const std::uint32_t interval_ms = RenewIntervalMs(config_);
  PortMapSession* self = this;
  worker->thread = std::thread([self, worker, interval_ms, logger] {
    for (;;) {
      std::unique_lock<std::mutex> lock(worker->mu);
      worker->cv.wait_for(lock, std::chrono::milliseconds(interval_ms),
                          [worker] { return worker->stop; });
      if (worker->stop) {
        return;
      }
      lock.unlock();
      PortMapOutcome renewed;
      if (IsOk(self->Renew(&renewed))) {
        if (logger) {
          logger(renewed);
        }
      } else {
        PortMapOutcome failed;
        failed.state = PortMapState::kFailed;
        failed.provider = self->outcome_.provider;
        failed.reason = "续租失败：" + renewed.reason;
        if (logger) {
          logger(failed);
        }
      }
    }
  });
}

void PortMapSession::StopMaintenance() {
  if (worker_.get() == nullptr) {
    Release();
    return;
  }
  {
    std::lock_guard<std::mutex> lock(worker_->mu);
    worker_->stop = true;
  }
  worker_->cv.notify_all();
  if (worker_->thread.joinable()) {
    worker_->thread.join();
  }
  worker_.reset();
  Release();
}

}  // namespace host
}  // namespace nycdesk
