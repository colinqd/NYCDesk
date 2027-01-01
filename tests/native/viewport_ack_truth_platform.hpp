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

/** 编码器的生命周期账（2026-12-12）：新建了几颗、有没有人拿活动编码器去改媒体类型。 */
struct EncoderLifecycle {
  std::uint64_t creates{0};           // CreateVideoEncoder 成功交付的颗数
  std::uint64_t live_reconfigures{0}; // 已经出过帧的实例又被 Configure 改尺寸的次数
};

/** 清空记录（每个场景开始前调一次：两个场景在同一个进程里先后跑）。 */
void ResetEncodedInput();
/** 读当前记录。encodes == 0 表示"什么都没送进去"，那不是通过，是夹具坏了。 */
EncodedInput ReadEncodedInput();

EncoderLifecycle ReadEncoderLifecycle();
void RecordEncoderCreated();
void RecordLiveReconfigure();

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

/** 假编码器要不要真的吐包（2026-12-03 起：IDR 记账与发送失败两条判据要用真包）。 */
enum class EncoderPacketMode : std::uint8_t {
  /** 恒 NotFound：viewport ack 用例的形状（那里断言的是"送进去多大"，不是"码流对不对"）。 */
  kNone = 0,
  /** 每次 Encode 吐一个 900 B 的包；被认可的 keyframe_request 让**下一包**是 IDR。 */
  kEmitPackets,
  /** 每次 Encode 吐一个**空**包（data=nullptr/size=0）：宿主侧发送必失败，用来数失败帧。 */
  kEmitEmptyPackets,
};

/** 假编码器的出包账（宿主消费之后读；宿主只认 VideoEncoder 接口）。 */
struct EncoderPacketRecord {
  std::uint64_t packets{0};          // TakePacket 成功交付的包数
  std::uint64_t keyframes{0};        // 其中 keyframe=true 的（= 真正出去的 IDR）
  std::uint64_t request_calls{0};    // RequestKeyframe 被调的次数（含被"故意吞掉"的）
  std::uint64_t ignored_requests{0}; // 其中假编码器**假装没收到**的次数
};

void SetEncoderPacketMode(EncoderPacketMode mode);
/** 让 CreateVideoEncoder 失败（模拟本机没有 H.264 编码器；默认 true = 正常交付）。 */
void SetRecordingEncoderAvailable(bool available);
bool RecordingEncoderAvailable();
/** 让前 count 次 RequestKeyframe 被吞掉（模拟"编码器没收下这个请求"）。 */
void SetEncoderIgnoredRequests(std::uint64_t count);
/**
 * 让记录型编码器的 Encode 持续返回 Internal（NYCD-511 M1：worker 异步失败）。
 *
 * 为什么需要它：AsyncVideoEncoder::Encode 只负责入队并返回 Ok，真正的失败由 worker
 * 经 TakePacket 暴露；只有让内层 Encode 持续失败，才能钉住「宿主必须连续两次取包失败
 * 后重建编码器」，而不是在 Encode 入队成功时就把故障计数清零。
 */
void SetRecordingEncoderFailEncode(bool fail);
void ResetEncoderPacketRecord();
EncoderPacketRecord ReadEncoderPacketRecord();

/**
 * 按编码器**已配置的输入几何**分开记的 RequestKeyframe 次数（NYCD-256）。
 *
 * 为什么 `request_calls` 不够：桌面与摄像头（stream_id=0 / 1）是两个独立编码器实例，
 * 而那个计数只回答"一共问了几次"。判据「摄像头那一路的请求落到了**摄像头编码器**上、
 * 而不是桌面那颗」—— 漏掉分派时两种情形在总数上长得一模一样，唯一的区别是桌面白吃一颗
 * 1080p 的 IDR 而摄像头照旧冻着。几何就是这两个实例在账上唯一可分的那一格。
 */
std::uint64_t RequestKeyframeCallsFor(std::uint16_t width, std::uint16_t height);
std::uint64_t RequestKeyframeCallsTotal();
void ResetRequestKeyframeTallies();

/** 记录型缩放后端（进程内一份）。没有它的时候宿主拿到的就是 nullptr。 */
media::FrameScaler* RecordingFrameScaler();

/**
 * 让那个缩放器交出"尺寸正确、内容全 0"的帧（NYCD-150 故障注入，默认关）。
 *
 * 为什么需要它：判黑一直看的是**源帧**，而 CPU 缩放会把要发出去的 pixels 换成另一块内存。
 * 这块内存全 0 时，源帧有内容 → `capture_black frames=0` → 三层指标全绿，对端全黑。
 * 不注入这种输出，这条判据就永远测不到（它只在"缩放器把好画面弄黑"时才红）。
 */
void SetRecordingScalerEmitsBlack(bool on);

/**
 * 允许记录型缩放器做非 1:1 的最近邻重采样（NYCD-506，默认关）。
 *
 * 默认关时非 1:1 仍如实返回 NotSupported（既有用例靠它区分「裁剪落地」与「整帧」）；
 * 打开后用于验证「放大态整帧 + 自适应带宽上限」这条路径真的把帧缩到目标尺寸再送编码器。
 */
void SetRecordingScalerResamples(bool on);

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TEST_VIEWPORT_ACK_TRUTH_PLATFORM_HPP_
