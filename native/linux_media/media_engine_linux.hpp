// Linux 媒体引擎：把 X11 捕获、软件 H.264 编码器、码控与黑帧/降级策略装配成一个
// `media::MediaEngine`。这是 native/linux_media 对外的**唯一**实现（其余头都是内部件），
// 会话层只通过 `media::CreateMediaEngine` 拿到它。
//
// 装配关系（谁决定什么，写死不让后来的人重新发明）：
//   * 抓哪块屏、怎么抓      → X11CaptureBackend（本平台）；坐标一律交给 common 的 DisplayMap；
//   * 「这一帧是不是黑」    → common 的 BlackFrameDetector（本层不写任何阈值）；
//   * 「黑到什么程度算故障」→ common 的 LadderPolicy.black_frames_to_fallback（本层不写数字）。
//     注意 Linux **不实例化** CaptureLadder：它的档位模型是 Windows 的四级链
//     （WGC→DXGI→WGC 窗口→GDI），在一台只有一档 X11 的机器上，Report(Black) 会依次尝试
//     「切到 DxgiDuplication」这类本平台不存在的目标，事件日志里就会出现从未发生过的切换。
//     所以这里只用它的阈值判据 + 一个「无级可退」结论，见 media_engine_linux.cpp。
//   * 码率与关键帧          → common 的 EncoderConfig + 会话层请求，本层只透传给编码器。
// 本文件出现上述任何一条的**判据**都是越界（tools/ci/boundary_check.py 的规则②管的是
// include，规则背后的意思管的是这里）。
//
// 为什么引擎自己实现 CaptureBackend 而不只做转发：`capture()` 必须返回一个会记账的后端，
// 而「抓了多少帧、黑了多久、编码出多少」只有引擎知道（与 Windows 侧同一个理由）。
//
// 一键推进：`PumpFrame` 是「取帧 → 判黑 → 编码 → 取包」的一次调用。为什么把它放在引擎里
// 而不是让每个调用方各写一遍：这四步之间的顺序（编码前必须 Release？判黑在编码前还是后？）
// 一旦散落在多处，就会出现「某条路径忘记 Release」这种只在长稳里才暴露的泄漏。

#ifndef NYCDESK_LINUX_MEDIA_MEDIA_ENGINE_LINUX_HPP_
#define NYCDESK_LINUX_MEDIA_MEDIA_ENGINE_LINUX_HPP_

#include <cstdint>

#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace linux_media {

class LinuxMediaEngine final : public media::MediaEngine, public media::CaptureBackend {
 public:
  LinuxMediaEngine();
  ~LinuxMediaEngine() override;

  // 不可拷贝：状态全在 Impl 里且由裸指针持有，拷贝出来会得到两个「看起来独立、
  // 实际共享同一份 X 连接与编码器」的引擎（析构时双 free）。移动同理，一律不提供。
  LinuxMediaEngine(const LinuxMediaEngine&) = delete;
  LinuxMediaEngine& operator=(const LinuxMediaEngine&) = delete;

  // ---- media::MediaEngine ----
  Status Init(const media::MediaConfig& config) override;
  Status Start() override;
  Status Stop() override;
  media::CaptureBackend& capture() override;
  media::InputBackend& input() override;
  media::EncoderCaps QueryCaps() const override;
  Status RequestKeyframe(media::KeyframeReason reason) override;
  // 降规格 / 可视区裁剪的 Linux 实现（frame_scaler_cpu）。不返回 nullptr 是**语义**：
  // 返回 nullptr 会让会话层把 plan 算完却不应用，于是 ack 报 out=960x540 而实际发整帧。
  media::FrameScaler* scaler() override;
  media::MediaStats Stats() const override;

  // ---- media::CaptureBackend（capture() 返回的就是本对象）----
  CaptureLevel level() const override;
  std::vector<DisplayInfo> EnumerateDisplays() const override;
  bool cursor_baked() const override;
  Status Init(const media::CaptureRequest& request) override;
  Status Acquire(media::FrameBuffer* out) override;
  void Release(media::FrameBuffer* frame) override;
  void Shutdown() override;

  // ---- Linux 专有：会话宿主与用例用的推进接口 ----
  struct PumpOutput {
    media::FrameBuffer frame{};  // 仅供读取像素：PumpFrame 返回前已经 Release
    media::EncodedPacket packet{};
    bool has_frame{false};
    bool has_packet{false};
    bool black{false};  // 本帧被判为全黑（触发了一次阶梯 Report(Black)）
  };

  // 推进一帧。返回的 Status 描述**捕获**这一跳的结果：
  //   Ok         —— 取到帧（无论是否判黑、是否有编码包）；见 PumpOutput 的 has_* 字段；
  //   Timeout    —— 这一段没有新帧（静态桌面的正常现象），已按 NoFrame 报给阶梯；
  //   其余       —— 捕获失败，同样已报给阶梯，调用方据 Status 决定要不要记日志。
  // 编码失败不属于「捕获链路」，用 Status 原样返回（调用方必须当成故障处理）。
  Status PumpFrame(PumpOutput* out);

  // 运行期改码率（码控入口）。未 Init 时返回 InvalidArgument，不静默攒着。
  Status SetTargetBitrate(std::uint32_t kbps);

  // 本次进程内装配的软件编码器；未 Init 时为 nullptr。会话宿主要么用它，
  // 要么自己 `media::CreateVideoEncoder` —— 两条路指向同一个实现，不是两套编码策略。
  media::VideoEncoder* encoder() const noexcept;

  // 诊断用：本机实际选中的编码器品牌名（来自编码器自己报的 EncoderKind，经 common 的
  // EncoderKindName 拼出，例如 "openh264"；未建编码器时为 "none"）。
  const char* encoder_name() const noexcept;

  std::uint64_t black_frames() const noexcept;

  // 连续黑帧已经超过 common 的 LadderPolicy 阈值：本平台**没有**更低的级别可退。
  // 为什么把它作为一个显式事实报出来：静默地「黑了就黑着」与「降级链已用尽」在日志里
  // 长得一模一样，而这两种状态该做的事完全不同（前者等对端解锁，后者该报警）。
  bool black_exhausted() const noexcept;

 private:
  struct Impl;
  Impl* impl_;
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_MEDIA_ENGINE_LINUX_HPP_
