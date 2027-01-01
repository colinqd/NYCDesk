// net.hpp 契约的**平台落点**：这张表里每一项都是一次 OS 调用，没有契约逻辑。
//
// 为什么切在这里：两个平台真正需要各自表达的东西只有五类 —— 等待就绪（poll / select）、
// 收发的系统调用、错误分类（errno / WSAGetLastError）、句柄的关闭、连接选项。
// 而 net.hpp 头部那四条契约（全量发送、空轮询超时、幂等关闭、Deadline 只管总超时）
// 不随 OS 变 —— 它们唯一的实现在 common/src/transport/net_socket.cpp，
// 平台侧只填表。改造前 socket_win.cpp 315 行、socket_linux.cpp 344 行，逐行比对后
// 相同的是发送循环/超时/错误翻译（约 400 token），不同的只有 OS 调用。
//
// 表里**没有**的两步是平台语义确实相反的：监听端口（POSIX 的 SO_REUSEADDR 只解决
// TIME_WAIT 重绑，Windows 必须用 SO_EXCLUSIVEADDRUSE 否则端口可被抢绑）与带超时建连
// （两端都常驻非阻塞 + wait 先等后调，但 Windows 的建连用非阻塞 connect + select 等
// 可写，POSIX 用 poll；且 Windows accept 出来的连接要补 FIONBIO=1）。把这两步硬合成一个
// 算法需要平台开关 —— 那是伪抽象的开始，所以它们留在各自平台文件的 listen_tcp /
// connect_tcp / prepare_accepted 里，common 只调用。

#ifndef NYCDESK_TRANSPORT_NET_PLATFORM_HPP_
#define NYCDESK_TRANSPORT_NET_PLATFORM_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 句柄：POSIX fd 与 Winsock SOCKET 都能无损放进 intptr_t（SOCKET 是 UINT_PTR，
// INVALID_SOCKET 落进来正好是 -1）。common 不解释它的内容，只负责搬运和判空。
using NetHandle = std::intptr_t;
constexpr NetHandle kInvalidNetHandle = -1;

// 平台错误的**语义分类**：common 只看这五类，永远不看 errno / WSA 码。
// 这张分类是本层最有价值的翻译 —— kWouldBlock 要等，kFailure 要断开重连。
enum class NetError {
  kNone,
  kWouldBlock,   // 现在没有，等就绪后重试
  kInterrupted,  // 被信号打断，原样重试（POSIX 语义；Winsock 不会产生）
  kTimedOut,     // 内核报告超时
  kFailure,      // 链路坏了
};

// 等待就绪的三态结果（NYCD-350 F-11）。旧实现返回 bool，把「超时」与「等待本身出错」
// （select 报错 / poll 的 POLLNVAL）都翻成 false，调用方一律当 Timeout —— 套接字错误
// 被洗成正常空轮询，Accept 循环会反复超时而不报 IoError。
enum class NetWaitResult : std::uint8_t {
  kTimeout = 0,
  kReady = 1,
  kError = 2,
};

// 把 wait 的三态翻成 Status：kError 是等待本身出错（句柄失效等），必须报 IoError；
// kReady 是 Ok；kTimeout 由调用方给（Send/Recv/Accept 是 Timeout，SendSome 是 Ok）。
// 为什么放在这里：net_socket.cpp 四处与 udp_socket.cpp 一处都是同一段判断，
// 各写一遍就是五份复制（dup 门禁实测抓到），而漏掉 kError 分支正是 F-11 的根因。
inline Status WaitToStatus(NetWaitResult result, Status timeout_status) {
  if (result == NetWaitResult::kError) {
    return Status::IoError;
  }
  if (result != NetWaitResult::kReady) {
    return timeout_status;
  }
  return Status::Ok;
}

struct NetBackend {
  // 进程级初始化：Winsock 的 WSAStartup 只能成功一次且必须配对 Cleanup，
  // 所以它在平台侧用 once 收口；POSIX 返回 Ok。
  Status (*init)();

  // 绑定并监听。port = 0 时由内核分配，真实端口写进 real_port。
  Status (*listen_tcp)(const char* bind_addr, std::uint16_t port, NetHandle* out,
                       std::uint16_t* real_port);

  // 带超时建连；成功时返回已就绪的句柄。
  Status (*connect_tcp)(const char* host, std::uint16_t port, std::uint32_t timeout_ms,
                        NetHandle* out);

  // 一次 accept，不重试：失败返回 kInvalidNetHandle，原因走 last_error。
  NetHandle (*accept)(NetHandle listener);

  // accept 出来的连接固定配置：TCP_NODELAY 必开；POSIX 还要补 O_NONBLOCK
  // （accept 返回的 fd 不继承监听 fd 的 O_NONBLOCK）。失败时 common 负责关闭句柄。
  Status (*prepare_accepted)(NetHandle client);

  // 等待就绪。timeout_ms = 0 立即返回（空轮询语义，见 net.hpp 契约 2）。
  // 超时与等待出错必须分开返回（见 NetWaitResult）。
  NetWaitResult (*wait)(NetHandle handle, bool writable, std::uint32_t timeout_ms);

  // 收发：> 0 是字节数，0 是对端关闭，< 0 是失败（分类见 last_error）。
  long (*send)(NetHandle handle, const char* data, std::size_t size);
  long (*recv)(NetHandle handle, char* out, std::size_t size);

  NetError (*last_error)();
  void (*close)(NetHandle handle);
  void (*set_nodelay)(NetHandle handle, bool enabled);
  void (*set_keepalive)(NetHandle handle, bool enabled);
};

// UDP 的五次系统调用（schema_rev 23 的 UDP 打洞，NYCD-147）。
//
// 为什么单独一张表而不是往 NetBackend 里加字段：TCP 与 UDP 的生命周期完全不同
// （监听/accept/建连 vs 绑定/收发数据报），合成一张表会让每个平台的 TCP 实现
// 都被迫写三个 UDP 空桩 —— 那正是"为了对称而对称"的伪抽象。
//
// 为什么条目切得这么细（连 "给我本端端口" 都单独一项）：契约（解析绑定、等待超时、
// 空轮询语义、来源地址回填）在 common 里只能有一份 —— 两个平台各写一遍"先 poll 再
// recvfrom"的后果，是其中一处漏掉就变成"某个平台上打洞永远收不到回包"。平台侧每一步
// 都只有一行系统调用，多出来的判断全部留在 udp_socket.cpp。
struct NetUdpBackend {
  // 建一个数据报 socket 并按平台惯例设好选项（Windows 用 SO_EXCLUSIVEADDRUSE 防抢绑，
  // POSIX 用 SO_REUSEADDR 便于重启；两端都必须是非阻塞的，超时由 wait 负责）。
  NetHandle (*open)(int family, int type, int protocol);
  // 绑定并把**本端真实端口**写回 out_port（port = 0 时由内核分配，打洞信令要用它，
  // 所以"绑完顺手取回端口"是一件事，不是两件）。
  Status (*bind_to)(NetHandle handle, const void* addr, unsigned int addr_len, std::uint16_t* out_port);
  // 发一条数据报：> 0 = 发出的字节数（UDP 上等于 size），< 0 = 失败（分类见 last_error，
  // last_error 仍取自 net 那张表 —— 两个后端在同一进程里用同一套 errno/WSA 码）。
  // 目标是**已解析**的地址字节（ResolveUdpAddress 的产物）：可靠通道每秒要发上千条分片，
  // 每条都做一次 getaddrinfo 会把链路变成解析器风暴，所以解析与缓存都在 common 侧做一次。
  long (*sendto)(NetHandle handle, const char* data, std::size_t size, const void* addr,
                 unsigned int addr_len);
  // 收一条**已就绪**的数据报（调用方先用 NetBackend::wait 等就绪）。
  // from_addr/from_len 是 16 字节的 sockaddr_in 原始字节：Windows 与 POSIX 的这个结构
  // ABI 完全一致（family 2 字节 + 端口 2 字节大端 + 地址 4 字节），所以解释它的是 common，
  // 平台侧只做一次 recvfrom。
  long (*recvfrom)(NetHandle handle, char* out, std::size_t size, unsigned char* from_addr,
                   unsigned int* from_len);
};

// 平台实现：native/win_media/socket_win.cpp、native/linux_media/socket_linux.cpp。
const NetBackend& PlatformNet();

// 平台实现（同上两个文件）。
const NetUdpBackend& PlatformUdp();

// 把一份 sockaddr_in 的原始字节转成 host/port 文本。
//
// 放在 common 的理由：两端 ABI 相同（AF_INET == 2，端口与地址都是网络序），
// 而"来源地址"是打洞判据的全部输入 —— 这段只能有一份实现在检查它。
void DescribeSockaddrIn(const unsigned char* raw, unsigned int raw_len, char* host,
                        std::size_t host_cap, std::uint16_t* port);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_NET_PLATFORM_HPP_
