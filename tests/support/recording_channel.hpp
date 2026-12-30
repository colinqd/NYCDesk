// 测试二进制共用的假通道（`tests/support/`）。
//
// 为什么抽出来：dup 门禁是比例制，而"每加一个用例就贴一遍 RecordingChannel"会让余量
// 一批批被吃掉（2026-12-01 实测 headroom 从 279 掉到 −1060）。这些通道只在测试里用，
// 抽成一份既不改产品行为，也不推高重复率 —— 抽公共段才是唯一正确的解法，不许抬 cap。

#ifndef NYCDESK_TESTS_SUPPORT_RECORDING_CHANNEL_HPP_
#define NYCDESK_TESTS_SUPPORT_RECORDING_CHANNEL_HPP_

#include <cstdint>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk_test {

/**
 * 记录型通道：把 SendMessage 的字节原样收进 `messages`，PollMessage 永远 NotFound。
 *
 * 覆盖的是「发出去的字节能被自己收回来」那一层，不需要 socket、不需要线程。
 */
class RecordingChannel final : public nycdesk::transport::Channel {
 public:
  nycdesk::Status SendMessage(nycdesk::ByteSpan payload) override {
    if (closed_) {
      return nycdesk::Status::InvalidArgument;
    }
    messages.emplace_back(payload.data, payload.data + payload.size);
    return nycdesk::Status::Ok;
  }
  nycdesk::Status SendSensitiveMessage(nycdesk::ByteSpan payload) override {
    return SendMessage(payload);
  }
  nycdesk::Status PollMessage(std::vector<std::uint8_t>* out) override {
    (void)out;
    return nycdesk::Status::NotFound;
  }
  nycdesk::Status Tick(std::uint64_t /*now_ms*/) override { return nycdesk::Status::Ok; }
  nycdesk::transport::ChannelState state() const override {
    return closed_ ? nycdesk::transport::ChannelState::Closed
                   : nycdesk::transport::ChannelState::Open;
  }
  nycdesk::transport::ChannelStats stats() const override {
    return nycdesk::transport::ChannelStats{};
  }
  void Close() override { closed_ = true; }

  std::vector<std::vector<std::uint8_t>> messages;

 private:
  bool closed_{false};
};

/**
 * 发一帧单分片视频（600 字节载荷），字节留在 `channel->messages` 里供测试自己消费。
 *
 * 参数就是协议里的帧号/关键帧标志/时间戳，不另造一套夹具口径 —— CREW.md 的硬教训是
 * "夹具和实现错在同一个假设上，单测会永远绿"，所以这里直接走 `SendEncodedFrame`。
 */
inline void EncodeSingleFragmentFrame(RecordingChannel* channel, std::uint32_t frame_id,
                                      bool keyframe, std::size_t payload_bytes = 600) {
  std::vector<std::uint8_t> payload(payload_bytes,
                                    static_cast<std::uint8_t>(frame_id & 0xFFu));
  nycdesk::media::EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = keyframe;
  packet.frame_id = frame_id;
  packet.pts_us = static_cast<std::uint64_t>(frame_id) * 33000ull;
  // 桌面流固定走 stream_id 0：这份夹具只服务桌面链路的用例，第二路流另有专门的用例。
  (void)nycdesk::media::SendEncodedFrame(*channel, packet, frame_id, frame_id * 33u, 0, 0);
}

}  // namespace nycdesk_test

#endif  // NYCDESK_TESTS_SUPPORT_RECORDING_CHANNEL_HPP_
