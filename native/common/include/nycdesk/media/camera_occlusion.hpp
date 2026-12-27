// 摄像头遮挡检测（schema_rev 37，NYCD-446）：硬件信号 + 像素统计回退。
//
// 为什么需要它：DHL 的机械隐私开关关闭时，摄像头仍正常出流（指示灯亮），但帧是近黑
// 均匀噪声（NYCD-445 实测 BGRA 均值 11.25、sd 6.5、max 15）。用户看到「灯亮 + 全黑」
// 无法自判，只能反复排查链路。硬件遮挡信号（Win11 的 CameraOcclusionInfo / MF 的
// MFCreateCameraOcclusionStateMonitor）能直接给出遮挡状态；Win10 1809 没有该 API，
// 用像素统计回退。
//
// 判据（保守，避免把暗房间误报）：
//   * 硬件信号可用时以硬件为准（硬件接口就是事实源）；像素结果不参与，避免暗房间
//     被像素判据误报成「请打开隐私开关」。
//   * 硬件信号不可用时（如 Win10 1809）才用像素回退：
//     - 近黑：luma 均值 <= max_luma_mean（默认 16，445 实测 11.25）；
//     - 均匀：luma 标准差 <= max_luma_stddev（默认 8.0，445 实测 6.5；正常室内通常 >8）；
//     - 连续 N 帧（默认 8）都满足才触发；任一帧不满足立即清除像素判据。
//   * 硬件状态变化需要连续 2 次轮询一致才生效（去抖，避免快速推拉闪烁/刷日志）；
//     首次可用时的初始状态立即生效。
// 合成摄像头（camera_id 以 "synthetic:" 开头）不参与检测：它的画面是测试图案，且没有
// 真实硬件遮挡；显式跳过避免测试源误报。
//
// 纯逻辑：不碰 OS API，平台层只负责把硬件遮挡状态喂进 NoteHardware。

#ifndef NYCDESK_MEDIA_CAMERA_OCCLUSION_HPP_
#define NYCDESK_MEDIA_CAMERA_OCCLUSION_HPP_

#include <cstdint>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

struct CameraOcclusionConfig {
  float max_luma_mean{16.0f};
  float max_luma_stddev{8.0f};
  int consecutive_frames{8};
  std::uint32_t sample_step{7};
};

struct CameraOcclusionStats {
  float luma_mean{0.0f};
  float luma_stddev{0.0f};
  bool uniform_black{false};
};

// 量一帧的 luma 均值/标准差，并按阈值给出「近黑且均匀」判据。非法帧一律判 false。
CameraOcclusionStats MeasureCameraOcclusion(const FrameBuffer& frame,
                                            const CameraOcclusionConfig& config);

class CameraOcclusionTracker {
 public:
  explicit CameraOcclusionTracker(CameraOcclusionConfig config = CameraOcclusionConfig{});

  // 清空全部信号状态（起流/停流/换设备时调用）；合成标志也一并复位。
  void Reset();

  // 合成摄像头（测试源）不参与检测：即使喂进黑帧或硬件遮挡也永不报遮挡。
  void SetSynthetic(bool synthetic);

  // 喂一帧；返回像素判据当前是否成立（连续 N 帧后）。
  bool NoteFrame(const FrameBuffer& frame);

  // 硬件信号（available=false 表示本平台/本系统没有该信号，例如 Win10 1809）。
  // 硬件可用时以硬件为准；不可用时才用像素回退。硬件状态变化连续 2 次轮询一致才生效。
  void NoteHardware(bool available, bool occluded);

  bool hardware_available() const noexcept { return hardware_available_; }
  bool hardware_occluded() const noexcept { return hardware_occluded_; }
  bool pixel_occluded() const noexcept { return pixel_occluded_; }
  bool occluded() const noexcept {
    if (synthetic_) {
      return false;
    }
    return hardware_available_ ? hardware_occluded_ : pixel_occluded_;
  }
  bool synthetic() const noexcept { return synthetic_; }
  int consecutive_black_frames() const noexcept { return consecutive_black_; }
  const CameraOcclusionStats& last_stats() const noexcept { return last_stats_; }

 private:
  CameraOcclusionConfig config_;
  bool synthetic_{false};
  bool hardware_available_{false};
  bool hardware_occluded_{false};
  bool hardware_candidate_occluded_{false};
  int hardware_candidate_count_{0};
  bool pixel_occluded_{false};
  int consecutive_black_{0};
  CameraOcclusionStats last_stats_{};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_CAMERA_OCCLUSION_HPP_
