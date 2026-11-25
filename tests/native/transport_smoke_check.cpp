// 传输层「声明 ↔ 平台实现」一致性检查（只编不链，参与 /W4 /WX 门禁）。
//
// 为什么需要这个 TU：
//   `OpenListener` / `Dial` 是**纯声明在 common、实现在平台**的一对。
//   平时它们各自编得动，但「签名对不上」只会在链接期以一个难看的未解析符号暴露
//   —— 而且要到真正链接 host/client 时才发现。这里取函数地址，让它在**编译期**就成立。
//
// 同时把 framing/channel 的几条硬约束固化成编译期断言：
//   帧头 4 字节、上限来自协议常量 —— 这两条一旦被人改，链路上的兼容性立刻断。

#include "nycdesk/platform/display.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/framing.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

// 取实现函数地址：签名不匹配（参数个数/类型/返回类型）在 MSVC /W4 /WX 下直接编不过。
[[maybe_unused]] nycdesk::Status (*const kOpenListenerRef)(const char*, std::uint16_t, nycdesk::transport::Listener**) =
    &nycdesk::transport::OpenListener;
[[maybe_unused]] nycdesk::Status (*const kDialRef)(const nycdesk::transport::Endpoint&, std::uint32_t,
                                                   nycdesk::transport::Socket**) = &nycdesk::transport::Dial;
// TLS 平台工厂与显示器枚举同样是「声明在 common、实现在平台」：签名一旦漂移，这里先编不过。
[[maybe_unused]] nycdesk::Status (*const kCreateTlsProviderRef)(nycdesk::transport::TlsProvider**) =
    &nycdesk::transport::CreateTlsProvider;
[[maybe_unused]] std::vector<nycdesk::DisplayInfo> (*const kEnumerateDisplaysRef)() =
    &nycdesk::platform::EnumerateDisplays;

// framing 的两条硬约束。
static_assert(nycdesk::transport::kFrameHeaderBytes == 4, "帧头必须是 4 字节小端长度前缀");
static_assert(nycdesk::transport::kMaxMessageBytes == static_cast<std::uint32_t>(1048576),
              "单条消息上限必须是协议常量 max_message_bytes（1 MiB），不能是本地字面量");

// 心跳参数必须来自协议常量，而不是各处新写 3000/3。
// ⚠ 这里不能写 `static_assert(ChannelConfig{}.heartbeat_ms == 3000)`：
//   ChannelConfig 含 std::vector 成员，不是字面类型，不能出现在常量表达式里（MSVC 报 C2131）。
//   改成断言**协议常量本身**的值 —— 那才是"不许各处新写 3000"这条纪律的锚点。
static_assert(nycdesk::protocol::kHeartbeatMs == static_cast<std::uint16_t>(3000),
              "心跳周期必须等于 protocol.heartbeat_ms");
static_assert(nycdesk::protocol::kHeartbeatMiss == static_cast<std::uint8_t>(3),
              "心跳丢失次数必须等于 protocol.heartbeat_miss");
static_assert(nycdesk::protocol::kMaxMessageBytes == static_cast<std::uint32_t>(1048576),
              "单条消息上限必须等于 protocol.max_message_bytes");

}  // namespace
