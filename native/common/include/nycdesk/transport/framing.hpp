// TCP 消息 framing（长度前缀）：`[u32 LE 载荷长度][载荷]`。
//
// 为什么是「长度前缀」而不是分隔符：载荷是 JSON / 二进制媒体头，可能包含任意字节（包括 \n），
// 用分隔符就得转义，转义就有「转义写一半断链」的经典缺陷。长度前缀只需一个上限。
//
// 为什么不直接用「一次 recv 一个消息」：TCP 是**字节流**，不保留消息边界。
// `recv()` 可能一次给半个帧（半包），也可能一次给三个帧（粘包）。所以解析必须是**增量**的：
// `FrameReader` 收任意切分的字节，吐出完整帧。这不是"防御性编程"，而是 TCP 的语义本身。
//
// 上限：载荷长度 > `max_message_bytes` 立即 `InvalidArgument` 并**永久 broken**。
// 为什么是永久：一旦长度字段是垃圾，后面的字节流已经无法再对齐（我们不知道真正的边界在哪），
// 继续解析只会把垃圾当消息下交 —— 那是「静默错」里最难查的一种。broken 之后调用方必须断开重连。
//
// 空载荷帧（长度 0）是**合法**的，用作传输层心跳（见 channel.hpp）：
// 任何真实消息的 JSON 至少是 `{}` 两个字节，所以 0 长度不会与消息混淆。

#ifndef NYCDESK_TRANSPORT_FRAMING_HPP_
#define NYCDESK_TRANSPORT_FRAMING_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace transport {

// 4 字节小端长度前缀。
inline constexpr std::size_t kFrameHeaderBytes = 4;
// 上限来自**协议常量**（Go/C++/Dart 同一个数字），本层绝不另写一个字面量：
// 两处硬编码不同值时，超长消息会「一端拒收、一端接受」，表现为只在大消息上偶发的断链。
inline constexpr std::uint32_t kMaxMessageBytes = protocol::kMaxMessageBytes;

// 把一条载荷包成完整帧，**追加**到 out 末尾（不清理已有内容 —— 调用方常常要连续写多帧）。
// 载荷超限返回 InvalidArgument 且**不写入任何字节**（不截断、不半写）。
Status AppendFrame(ByteSpan payload, std::vector<std::uint8_t>* out);

// 增量解析器：喂任意切分的字节流，吐出完整帧。
//
// 线程模型：**非线程安全**，由调用方（MessageChannel）串行使用。
class FrameReader {
 public:
  explicit FrameReader(std::uint32_t max_message_bytes = kMaxMessageBytes) noexcept;

  // 追加 chunk 并抽出**所有**已完整的帧（0..N 条）。
  // 超长帧：返回 InvalidArgument，置 broken()，此后每次调用都返回同一个错误。
  Status Feed(ByteSpan chunk, std::vector<std::vector<std::uint8_t>>* frames);

  // 还没组成完整帧的字节数（诊断/测试用：验证半包时确实"攒着"）。
  std::size_t buffered_bytes() const noexcept { return size_ - read_pos_; }
  bool broken() const noexcept { return broken_; }
  // 丢弃残留字节并解除 broken（重连时用；旧连接的半帧不能带进新连接）。
  void Reset() noexcept;

 private:
  std::vector<std::uint8_t> buffer_;
  std::size_t read_pos_{0};
  std::size_t size_{0};
  std::uint32_t max_message_bytes_;
  bool broken_{false};
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_FRAMING_HPP_
