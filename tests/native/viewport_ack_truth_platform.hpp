// 「真正送进编码器的那一帧」的记录面（viewport_ack_truth 用例专用）。
//
// 为什么是全局量而不是给 RunHost 加一个回调：编码器是平台出口（`CreateVideoEncoder`），
// 会话层只认识接口，不认识"谁在记录"。测试把这一跳换成记录型 sink，于是"送进去多大"
// 从"日志里的一句话"变成"这个进程里的一个事实"—— 断言的两边都不是猜测。

#ifndef NYCDESK_TEST_VIEWPORT_ACK_TRUTH_PLATFORM_HPP_
#define NYCDESK_TEST_VIEWPORT_ACK_TRUTH_PLATFORM_HPP_

#include <cstdint>

namespace nycdesk {

namespace media {
class FrameScaler;
}  // namespace media

namespace test {

/** 最近一次 `VideoEncoder::Encode` 被调用时，编码器**已配置**的输入几何。 */
struct EncodedInput {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t stride{0};
  std::uint64_t encodes{0};
  std::uint64_t configures{0};
};

/** 清空记录（每个场景开始前调一次：两个场景在同一个进程里先后跑）。 */
void ResetEncodedInput();
/** 读当前记录。encodes == 0 表示"什么都没送进去"，那不是通过，是夹具坏了。 */
EncodedInput ReadEncodedInput();

/** 最近一次缩放请求：裁了源帧的哪一块、输出多大。 */
struct ScaledRegion {
  std::uint32_t crop_x{0};
  std::uint32_t crop_y{0};
  std::uint32_t crop_w{0};
  std::uint32_t crop_h{0};
  std::uint32_t out_w{0};
  std::uint32_t out_h{0};
  std::uint64_t calls{0};
};

void ResetScaledRegion();
ScaledRegion ReadScaledRegion();

/** 假的平台出口在每一次真实调用里落账（只给假实现用，产品代码不调用）。 */
void RecordEncoderConfigured();
void RecordEncodedInput(std::uint32_t width, std::uint32_t height, std::uint32_t stride);
void RecordScaledRegion(std::uint32_t crop_x, std::uint32_t crop_y, std::uint32_t crop_w,
                        std::uint32_t crop_h, std::uint32_t out_w, std::uint32_t out_h);

/** 记录型缩放后端（进程内一份）。没有它的时候宿主拿到的就是 nullptr。 */
media::FrameScaler* RecordingFrameScaler();

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TEST_VIEWPORT_ACK_TRUTH_PLATFORM_HPP_
