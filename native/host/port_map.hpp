// 被控端「把自己公网上打得通的地址公布出去」（NYCD-146）。
//
// 现场：被控端只登记了一条家里局域网的 IPv4（192.168.110.228:7812）。主控端在移动网络/别的
// 局域网时，lookup 拿到的就是这一条，拨出去必然超时 —— 直连在跨网络场景下等于不可用。
//
// 这里做的事：启动时依次尝试 PCP → NAT-PMP → UPnP-IGD，为本机**监听端口**拿到
// (公网 IP, 外部端口)，交给宿主登记成第二条候选（kind="wan"）。
//   * 三家协议都用手写报文（不引第三方库），编码/解码是纯函数，可逐字节单测；
//   * 真正的 IO（UDP / HTTP / 默认网关）走 PortMapIo 接口 —— 测试里换成假服务器，
//     产品里换成平台实现（port_map_net.cpp）；
//   * 到期续租（后台线程按租期的固定比例重发），进程退出主动回收（PCP lifetime=0 /
//     NAT-PMP lifetime=0 / UPnP DeletePortMapping）——失败路径也不留僵尸映射。
//
// 安全：只映射 internal_port 这一个端口、只映射 TCP，不做"全端口映射"；
// 公网 IP 只进日志（stdout），不写任何文件。

#ifndef NYCDESK_HOST_PORT_MAP_HPP_
#define NYCDESK_HOST_PORT_MAP_HPP_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace host {

// 一次映射的参数。凡是这里能配的都必须有产品里的默认值：测试只覆盖地址/端口/时间，
// 不改协议本身。
struct PortMapConfig {
  // 只映射这一个本地监听端口（TCP）。
  std::uint16_t internal_port{0};
  // 本机在局域网里的 IPv4（PCP/NAT-PMP 请求里要带；空 = 用 IO 层自己探）。
  std::string internal_ipv4;
  // 空 = 探默认网关。
  std::string gateway_ipv4;
  std::uint16_t pcp_port{5351};
  std::uint16_t natpmp_port{5351};
  std::string ssdp_target{"239.255.255.250"};
  std::uint16_t ssdp_port{1900};
  // 租期：到期前必须续租，否则路由器会删掉映射（然后"昨天还能连"）。
  std::uint32_t lease_seconds{3600};
  // 单次请求的等待预算（每家协议各自独立）。
  std::uint32_t timeout_ms{800};
  // SSDP 搜索的整体预算（路由器回 M-SEARCH 可能很慢）。
  std::uint32_t ssdp_timeout_ms{1200};
  std::string description{"NYCDesk"};
  // 续租间隔。0 = 按租期算（租期/2 夹在 [30s, 租期]）；测试里会调小到几百毫秒。
  std::uint32_t renew_interval_ms{0};
};

enum class PortMapState : std::uint8_t {
  kFailed = 0,
  kMapped = 1,
  // 映射拿到了，但 WAN IP 属于 CGNAT（100.64.0.0/10）或 RFC1918：
  // 外部端口在公网上**打不进来**，登记出去就是谎报，所以调用方不许登记。
  kCgnat = 2,
  kPrivateWan = 3,
  kNoGateway = 4,
  kNoLocalPort = 5,
};

struct PortMapOutcome {
  PortMapState state{PortMapState::kFailed};
  std::string provider;      // "pcp" / "natpmp" / "upnp" / ""
  std::string external_ipv4; // 路由器报的 WAN IP
  std::uint16_t external_port{0};
  std::uint32_t lease_seconds{0};
  std::string reason;        // 人话（日志用）
  bool reachable() const { return state == PortMapState::kMapped; }
};

// 一块 UDP 通道（一次性：协商全程复用，结束即关）。
class Datagram {
 public:
  virtual ~Datagram() = default;
  virtual Status SendTo(const std::string& host, std::uint16_t port, const std::uint8_t* data,
                        std::size_t size) = 0;
  // 超时返回 Status::Timeout。from_* 可为空。
  virtual Status RecvFrom(std::uint32_t timeout_ms, std::uint8_t* out, std::size_t cap,
                          std::size_t* got, std::string* from_host,
                          std::uint16_t* from_port) = 0;
};

struct HttpRequest {
  std::string host;
  std::uint16_t port{80};
  std::string path{"/"};
  std::string method{"POST"};
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

struct HttpResponse {
  int status_code{0};
  std::string body;
};

// 可注入的 IO：UDP 数据报、HTTP（IGD 只走明文 80）、默认网关。
class PortMapIo {
 public:
  virtual ~PortMapIo() = default;
  virtual Status OpenDatagram(std::unique_ptr<Datagram>* out) = 0;
  virtual Status Http(const HttpRequest& request, std::uint32_t timeout_ms,
                      HttpResponse* response) = 0;
  virtual Status DefaultGateway(std::string* ipv4) = 0;
};

// 产品实现：真实 UDP（平台 socket）+ HTTP（transport::Dial + 明文 HTTP/1.1）+
// 默认网关探测（Windows 路由表 / Linux /proc/net/route）。
std::unique_ptr<PortMapIo> CreatePortMapIo();

// ---------------------------------------------------------------------------
// 报文编解码（纯函数）。三家协议各自逐字节可验：假服务器在测试里**独立**解析这些字节。
// ---------------------------------------------------------------------------

// PCP（RFC 6887）MAP 请求：24 字节公共头 + 36 字节 MAP 体。
struct PcpMapRequest {
  std::string client_ipv4;
  std::uint16_t internal_port{0};
  std::uint16_t suggested_external_port{0};
  std::uint32_t lifetime_seconds{0};
  std::vector<std::uint8_t> nonce;  // 12 字节
};
std::vector<std::uint8_t> EncodePcpMapRequest(const PcpMapRequest& request);

struct PcpMapReply {
  std::uint8_t result_code{255};
  std::uint32_t lifetime_seconds{0};
  std::uint16_t internal_port{0};
  std::uint16_t external_port{0};
  std::string external_ipv4;
};

// 只接受属于本次请求的应答：version/opcode 之外还核 12 字节 nonce 与 internal_port
// （NYCD-351 N-10：端口复用窗口内旧响应/同机 UDP 包不能被当成本次 PCP 应答）。
bool DecodePcpMapResponse(const std::uint8_t* data, std::size_t size, const PcpMapRequest& request,
                          PcpMapReply* reply);

// NAT-PMP（RFC 6886）：请求 12 字节，响应 16 字节。
std::vector<std::uint8_t> EncodeNatPmpMapRequest(std::uint16_t internal_port,
                                                 std::uint16_t suggested_external_port,
                                                 std::uint32_t lifetime_seconds);

struct NatPmpMapReply {
  std::uint16_t result_code{65535};
  std::uint16_t internal_port{0};
  std::uint16_t external_port{0};
  std::uint32_t lifetime_seconds{0};
};

bool DecodeNatPmpMapResponse(const std::uint8_t* data, std::size_t size, NatPmpMapReply* reply);

// 外部地址请求（2 字节）与响应（12 字节）。NAT-PMP 的映射响应里**没有** WAN IP，
// 要单独问一次；不实现这一跳就只能拿到端口、拿不到地址，候选登记无从下手。
std::vector<std::uint8_t> EncodeNatPmpExternalIpRequest();
bool DecodeNatPmpExternalIpResponse(const std::uint8_t* data, std::size_t size,
                                    std::string* ipv4);

// UPnP-IGD 的 SOAP 体只覆盖 AddPortMapping / DeletePortMapping / GetExternalIPAddress，
// 三条都在 port_map.cpp 内部拼（对外的只有"协商"与"续租/回收"两个动作）。

// 从 XML 里取一个元素的文本（`<NewExternalIPAddress>1.2.3.4</NewExternalIPAddress>`）。
bool ExtractXmlText(std::string_view xml, std::string_view tag, std::string* out);
// 从 IGD 设备描述里取 WANIPConnection/WANPPPConnection 服务（controlURL 可能是相对路径）。
struct WanService {
  std::string control_url;
  std::string service_type;  // urn:schemas-upnp-org:service:WANIPConnection:1 等
};
bool ExtractWanService(std::string_view xml, WanService* out);
// 从 SSDP 响应里取 LOCATION。
bool ExtractLocationFromSsdpResponse(std::string_view response, std::string* out_location);

// WAN IP 的可达性判定（CGNAT / RFC1918 一律不算公网可达）。
PortMapState ClassifyWanIp(std::string_view wan_ipv4);

// 协商一回合：PCP → NAT-PMP → UPnP，第一个成功的赢。
PortMapOutcome NegotiatePortMapping(const PortMapConfig& config, PortMapIo& io);

// 被控端的登记决定：这条映射结果要不要变成 register 里的一条候选，以及那一行日志。
//
// 为什么单独成函数：CGNAT 的判据是**不许谎报**（映射拿到了、公网却打不进来），
// 这条规则写在 main() 的 switch 里就没法用单测钉，只能靠读代码相信它。
struct WanRegistration {
  bool register_candidate{false};
  std::string log_line;  // 完整一行（不含换行），宿主原样打印
};

WanRegistration DecideWanRegistration(const PortMapConfig& config, const PortMapOutcome& outcome);

// ---------------------------------------------------------------------------
// 会话：协商 + 续租 + 回收。
// ---------------------------------------------------------------------------
class PortMapSession {
 public:
  PortMapSession(PortMapConfig config, std::unique_ptr<PortMapIo> io);
  ~PortMapSession();
  PortMapSession(const PortMapSession&) = delete;
  PortMapSession& operator=(const PortMapSession&) = delete;

  // 协商一次。无论成功与否，out 都带人话原因。
  Status Start(PortMapOutcome* out);
  // 立刻续租（同一 provider / 同一外部端口）。失败不抛：返回状态并写 out。
  Status Renew(PortMapOutcome* out);
  // 主动回收（幂等）。进程退出必须走到这里 —— 否则路由器上留一条僵尸映射。
  void Release();
  // 后台续租线程：按 renew_interval 重发；注销时停止并回收。
  void StartMaintenance(std::function<void(const PortMapOutcome&)> logger);
  void StopMaintenance();

  const PortMapOutcome& outcome() const { return outcome_; }
  bool mapped() const { return outcome_.reachable(); }

 private:
  Status ApplyLifetime(std::uint16_t external_port, std::uint32_t lifetime_seconds,
                       PortMapOutcome* out);

  PortMapConfig config_;
  std::unique_ptr<PortMapIo> io_;
  PortMapOutcome outcome_;
  bool maintenance_stop_{false};
  class Worker;
  std::unique_ptr<Worker> worker_;
};

}  // namespace host
}  // namespace nycdesk

#endif  // NYCDESK_HOST_PORT_MAP_HPP_
