// Host 侧会话运行器（P1-3：传输骨架 + 协议编解码闭环；媒体与输入在 P1-5/P1-6 接入）。
//
// 职责：监听 → 接受一条连接 → 组 MessageChannel → 收消息（解码）/回消息（编码）。
// **不做业务判断**：不决定"这条 Input 该不该执行"、不碰画质参数 —— 那些属于会话层/媒体层。
//
// 为什么这里就有编解码：P1-3 的验收要求是"编码 → 发送 → 接收 → 解码"闭环，
// 只测 channel 的字节搬运证明不了"两个进程能用同一份协议说话"。所以回声路径刻意走
// `DecodeInput` → `EncodeInput`，而不是原样把字节倒回去：原样倒回会绕过解码器，
// 量字段写错、枚举名不认这类缺陷一个都抓不到。

#ifndef NYCDESK_SESSION_HOST_RUNNER_HPP_
#define NYCDESK_SESSION_HOST_RUNNER_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace session {

struct HostConfig {
  char bind_addr[64]{"127.0.0.1"};
  std::uint16_t port{0};  // 0 = 由内核分配，启动时打印真实端口
  transport::ChannelConfig channel;
  // 回声模式（P1-3 联调专用）：把收到的 Input 解出来再编回去发回对端。
  // P1-5 起由真实媒体/输入路径取代，届时本开关应删除而不是留着"备用"。
  bool echo{false};
  // 收到并处理这么多条之后退出（0 = 不限）。联调脚本靠它让 host 自然结束。
  std::uint32_t max_messages{0};
  bool print_port{true};
};

// 返回 Ok = 正常跑完（或对端正常关闭）；其余为致命错误。
Status RunHost(const HostConfig& config);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_RUNNER_HPP_
