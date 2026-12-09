// 「已编码消息的发送口」这一层抽象：谁都可以把一条**已经编码好**的消息交给它，由它决定
// 什么时候真正写出去。
//
// 为什么单独成一个头文件：装配顺序是 MessageSink → Channel → SendQueue，而 Channel 本身
// 也是一个发送口（它只是没有道）。两个角色放在同一个头文件里会互相包含
// （send_queue.hpp 已经 include channel.hpp），所以最底层的这个概念必须自己独立出来。
//
// 为什么 wire 层要对这个抽象编程、而不是直接认识 Channel：这条项目里已经付过一次账 ——
// 发视频的那条路径绕过分级队列直接写 Channel，于是「发送队列压在哪儿」在日志里永远是 0，
// 拥塞证据一条都长不出来（NYCD-129 实测）。发送口是**编排**，发哪个分片是**线上事实**，
// 两者分层之后，wire 层不必知道视频排在哪条道上。

#ifndef NYCDESK_TRANSPORT_MESSAGE_SINK_HPP_
#define NYCDESK_TRANSPORT_MESSAGE_SINK_HPP_

#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 数字越小越优先。顺序是产品口径：输入可靠性 > 音频 > 文件 > 视频。
//
// 音频为什么夹在输入与文件之间（schema_rev 24）：它是**实时**的 —— 一帧 21 ms，排在
// 512 KB 的文件块后面就是几秒钟的静音。但它也不能越过输入：输入一条几十字节，
// 晚 100 ms 用户就点不准；音频晚几毫秒没人听得出来。所以 Audio 只越过 File/Video，
// 不越过 Reliable。这是**新增一类**而不是复用 BULK：复用会把音频的排队延迟算进文件
// 的账本里，而这两个数字要分开报（丢一帧音频与丢一个文件块不是同一件事）。
enum class SendClass : std::uint8_t {
  Reliable = 0,
  Audio = 1,
  File = 2,
  Video = 3,
  // 摄像头（stream_id=1）：与桌面视频是**两条流**，必须有各自的队列与配额。
  //
  // 为什么单开一档而不是复用 Video：2026-12-09 真机上「摄像头已打开但没有帧」，宿主侧
  // `video_live fps=4.1 kbps=13.4 target_kbps=8000`、`video_static` 频繁进出 —— 桌面这一路
  // 把 video lane 的队列顶满了，摄像头帧在 `pump_camera` 里按**同一个** queued_bytes 判据
  // 被当成「积压」丢掉（dropped_stale），一帧都发不出去。两条流共用一个 lane 就等于让
  // 「谁先入队谁占住队列」，而桌面帧的码率是摄像头的十倍。
  //
  // 档位顺序即优先级：Reliable > Audio > Camera > File > Video。摄像头排在文件之前，
  // 是因为它的时效性（人脸/环境）比一次文件传输强；排在音频之后，是因为音频的帧长只有
  // 21 ms，丢一帧就是一次可听见的断音。
  Camera = 4,
};

const char* SendClassName(SendClass cls) noexcept;

class MessageSink {
 public:
  virtual ~MessageSink() = default;
  virtual Status Send(SendClass cls, ByteSpan payload) = 0;
  // 链路速率的当前估计（字节/秒），0 = 还不知道。文件传输用它决定"一块切多大"，
  // 会话层用它把"还能排多久的视频"折算成字节预算：
  // 慢链路上一个 64 KB 块本身就要好几秒，输入排在一个块后面就已经不可接受了，
  // 所以块大小必须跟着带宽走，而不是写死 64 KB。
  virtual std::uint64_t link_bytes_per_second() const { return 0; }
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_MESSAGE_SINK_HPP_
