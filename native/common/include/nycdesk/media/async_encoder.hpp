// 异步视频编码包装（NYCD-506 P1）：把 Encode 的阻塞（1080p 软编的 BGRA→NV12 + MFT
// ProcessInput/ProcessOutput）挪到独立线程，会话循环每拍只做一次帧拷贝与入队。
//
// 为什么放在 common：宿主视频泵在 common，平台编码器（MF/OpenH264）只负责编；包装层
// 与平台无关，MinGW 单测可以用一个"Encode 会睡 80ms"的假编码器钉住「Encode 不阻塞」
// 与「包晚一拍也能取到」。
//
// 线程语义：内部编码器只由 worker 线程调用 Encode/TakePacket；Configure/SetTargetBitrate/
// RequestKeyframe/Shutdown 由调用线程与 worker 通过同一把 inner_mu_ 串行化（控制调用很少，
// 允许等当前这一帧编完）。TakePacket 只读包装层自己的就绪队列，永不阻塞会话循环。

#ifndef NYCDESK_MEDIA_ASYNC_ENCODER_HPP_
#define NYCDESK_MEDIA_ASYNC_ENCODER_HPP_

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace media {

class AsyncVideoEncoder final : public VideoEncoder {
 public:
  // 接管 inner 的所有权；inner 为空时所有调用返回 InvalidArgument/Internal。
  explicit AsyncVideoEncoder(VideoEncoder* inner);
  ~AsyncVideoEncoder() override;

  AsyncVideoEncoder(const AsyncVideoEncoder&) = delete;
  AsyncVideoEncoder& operator=(const AsyncVideoEncoder&) = delete;

  Status Configure(const EncoderConfig& config) override;
  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) override;
  Status TakePacket(EncodedPacket* out) override;
  Status SetTargetBitrate(std::uint32_t kbps) override;
  Status RequestKeyframe() override;
  EncoderKind kind() const override;
  EncoderCaps caps() const override;
  void Shutdown() override;
  bool busy() const override { return busy_.load(std::memory_order_acquire); }

 private:
  struct Job {
    std::vector<std::uint8_t> pixels;
    std::uint32_t stride{0};
    std::uint64_t pts_us{0};
  };
  struct ReadyPacket {
    std::vector<std::uint8_t> bytes;
    bool keyframe{false};
    std::uint64_t pts_us{0};
    std::uint32_t frame_id{0};
    std::uint8_t nals{0};
    bool has_sps_pps{false};
  };

  void Worker();
  Status CollectLocked(std::vector<ReadyPacket>* out);

  VideoEncoder* inner_{nullptr};
  mutable std::mutex inner_mu_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::thread worker_;
  Job job_;
  bool job_ready_{false};
  bool stop_{false};
  std::atomic<bool> shutdown_{false};
  std::atomic<bool> busy_{false};
  Status pending_error_{Status::Ok};
  std::deque<ReadyPacket> ready_;
  ReadyPacket delivered_;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_ASYNC_ENCODER_HPP_
