// Client 侧会话运行器（P1-3）：拨号 → 发 N 条 Input → 收回声 → 校验顺序与不丢。
//
// 为什么"发完就走"不算验收：那只能证明写进内核成功。P1-3 要证的是**对端真的解出来了**，
// 所以每条都要等回声、比对 seq，并按 seq 记 RTT —— 丢一条、乱一条，统计里立刻露出来。

#ifndef NYCDESK_SESSION_CLIENT_RUNNER_HPP_
#define NYCDESK_SESSION_CLIENT_RUNNER_HPP_

#include <cstdint>
#include <functional>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace media {
struct DecodedFrame;  // 只在此处作为回调参数的前向声明，避免引入解码器实现头。
}
namespace session {

struct ClientConfig {
  transport::Endpoint endpoint{};
  transport::ChannelConfig channel;
  std::uint32_t count{1};        // 发多少条并等回声
  std::uint32_t timeout_ms{15000};  // 整轮超时（不是单条）
  bool print_state{false};
  // 反证模式：发一条 **max_message_bytes + 1** 的消息，断言被本地拒收（InvalidArgument）。
  // 用来证明"上限真的生效"，而不是"上限写在头文件里没人用"。
  bool oversize_probe{false};
  // E2：非空时在业务消息前与宿主做 SRP-6a 配对（直连场景；走信令时由 --via-signaling 单独处理）。
  std::string srp_code;

  // ---- P1-5 会话端到端：视频接收 ----
  // >0 时走收帧模式：收满 N 帧后打印 video_rx 并发 Bye 退出（不再跑 Input 回声逻辑）。
  std::uint32_t frames{0};
  // >0 时改按时长收（E6 长稳）：与 frames 同时给时以「先到者」为准。
  // 长稳期间客户端不进注入路径，只收帧、只打进度行。
  std::uint32_t receive_sec{0};
  // 长稳进度行 `video_progress ...` 的间隔（秒）。0 = 不打进度行（普通冒烟保持安静）。
  std::uint32_t stats_interval_sec{0};
  // 非空时把第一帧（save_frame_last 时最后一帧）写成 BMP。
  std::string save_frame;
  bool save_frame_last{false};
  // 非空时与解码帧逐帧比较，打印 video_quality。
  std::string reference_bmp;

  // 日志关联标识（如信令分配/客户端生成的会话号）。运行器只把它的 SHA-256 摘要
  // 写进结构化日志，原文既不落盘也不进摘要行（P2-B2）。
  std::string session_id;

  // 可选帧落地回调：解码帧有效后立即调用（在落盘/质量比较之前）。
  // 运行在会话线程，回调内不得阻塞；默认空，CLI 调用方行为完全不变。
  // 用途：Flutter 桌面壳把 NV12 帧 Present 到 FFI 持有的共享纹理。
  std::function<void(const media::DecodedFrame&)> on_decoded_frame;
};

// 返回 Ok = N 条全部按序收回；Timeout = 整轮超时；其余为致命错误。
Status RunClient(const ClientConfig& config);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIENT_RUNNER_HPP_
