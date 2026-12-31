// H.264 录像器：旁路压缩帧 → 有界队列 + 写线程 → MP4 文件（.part → 校验 → rename）。
//
// 语义与 Android H264Mp4Recorder / RecorderHost 同口径（只录视频、不含音频；停止即封装；
// 首个样本必须是 wire keyframe 位 + 真实 IDR NAL；队列溢出/写入失败删 .part 并报原因；
// 分辨率/参数集变化保留已录部分并停）。
//
// 线程模型：
//   * FFI/UI 线程调 Start / Stop / Snapshot / message / path；
//   * 会话线程调 OfferFrame / PollKeyframeRequest / OnStreamStopped / Shutdown；
//   * 写线程只碰队列与写入端（Mp4Muxer），所有共享状态由 Core::mutex 保护；
//   * 状态回调在锁外触发，回调里可以安全再读 Snapshot；
//   * 写线程持有 Core 的 shared_ptr：Shutdown 超时后可 detach 让写线程自行收尾，
//     H264Recorder 析构不会 UAF，也不会在会话线程/UI 线程上无限 join。

#ifndef NYCDESK_MEDIA_H264_RECORDER_HPP_
#define NYCDESK_MEDIA_H264_RECORDER_HPP_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

enum class RecordingKind : std::int32_t {
  kScreen = 0,
  kCamera = 1,
};

enum class RecordingState : std::int32_t {
  kIdle = 0,
  kWaitingKeyframe = 1,
  kRecording = 2,
  kFinalizing = 3,
  kFailed = 4,
};

// 文件名里的流标签（NYCDesk-{screen,camera}-<epochMs>.mp4）。
const char* RecordingKindTag(RecordingKind kind) noexcept;

struct RecordingSnapshot {
  RecordingState state{RecordingState::kIdle};
  std::uint64_t frames{0};
  std::uint64_t bytes{0};
  std::uint64_t duration_ms{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
};

struct RecordingOptions {
  // 有界队列：90 帧 ≈ 30fps 下 3 秒的写盘余量（与 Android 一致）。
  std::uint32_t queue_capacity{90};
  // 等首个 IDR 时每 500ms 重发一次 keyframe_request(Recovery)，5s 超时判失败。
  std::uint32_t keyframe_retry_ms{500};
  std::uint32_t keyframe_timeout_ms{5000};
};

// 写入端抽象：默认实现是 Mp4Muxer 写盘；测试可注入假写入端（阻塞/报错）。
class H264RecordingWriter {
 public:
  virtual ~H264RecordingWriter() = default;
  virtual Status Open(const std::string& final_path) = 0;
  virtual Status WriteSample(const std::uint8_t* annexb, std::size_t size, std::uint64_t pts_us,
                             bool keyframe) = 0;
  virtual Status Finish(std::uint64_t end_pts_us) = 0;
  virtual void Abort() = 0;
  virtual const std::string& final_path() const = 0;
  virtual std::uint64_t duration_ms() const = 0;
};

using RecordingWriterFactory = std::function<std::unique_ptr<H264RecordingWriter>()>;

// 确保录像目录存在（不存在则逐级创建）。空串 -> InvalidArgument；路径不是目录 -> InvalidArgument；
// 创建失败 -> IoError。
Status EnsureRecordingDirectory(const std::string& directory);

class H264Recorder {
 public:
  explicit H264Recorder(RecordingKind kind, RecordingOptions options = RecordingOptions{});
  ~H264Recorder();
  H264Recorder(const H264Recorder&) = delete;
  H264Recorder& operator=(const H264Recorder&) = delete;

  // 状态变化回调（任意线程、锁外调用）。每个状态转换触发一次。
  void SetStateCallback(std::function<void(RecordingState)> callback);
  // 测试注入写入端；必须在 Start 之前设置（空 = 默认 Mp4Muxer）。
  void SetWriterFactory(RecordingWriterFactory factory);

  // 开始录制：进入 waiting_keyframe，生成唯一目标路径（不创建文件，首个 IDR 到达时才建 .part）。
  // 该路处于 waiting/recording/finalizing -> Busy；目录非法/创建失败 -> InvalidArgument/IoError。
  Status Start(const std::string& directory, std::uint64_t epoch_ms, std::uint64_t now_ms);

  // 请求停止（幂等）：idle/failed -> Ok；waiting -> 取消回 idle（不产生文件）；
  // recording -> finalizing（写线程排空队列、封装、校验、rename）。
  Status Stop(std::uint64_t now_us);

  // 会话线程：投递一帧压缩画面（只投本路 stream；非阻塞）。非首帧/首帧规则见头注释。
  void OfferFrame(const std::uint8_t* annexb, std::size_t size, bool keyframe, std::uint64_t recv_us);

  // 会话线程：等关键帧节拍。仍在 waiting 返回 true；*send_request=1 表示现在该发一条
  // keyframe_request(Recovery)；超时 -> 状态 failed（message 给出原因）并返回 false。
  bool PollKeyframeRequest(std::uint64_t now_ms, bool* send_request);

  // 会话线程：摄像头画面停止（off/error/关窗）时兜底收尾（只对摄像头录像器生效）。
  void OnStreamStopped(std::uint64_t now_us);

  // 会话线程：会话结束收尾（取消等待中的录制或封装已录部分），有界等待写线程最多 wait_ms：
  // 超时则 detach（写线程持有共享 Core，自行收尾），不会无限 join。
  void Shutdown(std::uint64_t now_us, std::uint32_t wait_ms);

  // 等待进入非 finalizing 状态（有界）；返回是否已收尾。
  bool WaitFinalized(std::uint32_t timeout_ms);

  RecordingSnapshot Snapshot() const;
  std::string message() const;
  // 已成功保存的最终 .mp4 路径（空 = 还没保存成功）。
  std::string path() const;
  RecordingKind kind() const noexcept;

 private:
  struct Core;
  std::shared_ptr<Core> core_;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_H264_RECORDER_HPP_
