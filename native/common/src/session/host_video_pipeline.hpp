// 宿主视频泵：采集 → 判黑/静止/文字保护 → 裁剪缩放 → 编码 → 发送 → 恢复。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块（约 2,900 行）只通过引用读写会话状态，
// 不拥有任何对象；拆成独立 TU 之后 host_runner.cpp 只剩会话编排与消息接线。
//
// 为什么成员是引用而不是值：这些状态的生命周期仍属于 RunHost（锁屏共享、主循环统计、
// 消息处理器都要读写同一份），引用成员让搬移后的函数体逐字不变，行为零差异。

#ifndef NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_
#define NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/fault_backoff.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/input/input_pipeline.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/media/bitrate_budget.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_change.hpp"
#include "nycdesk/media/frame_scale.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/peer_picture.hpp"
#include "nycdesk/media/region_filter.hpp"
#include "nycdesk/media/text_mask.hpp"
#include "nycdesk/media/viewport_crop.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/send_queue.hpp"

#include "host_runner_internal.hpp"

namespace nycdesk {
namespace session {

class HostVideoPipeline {
 public:
  HostVideoPipeline(
      const HostConfig& config_in,
      SteadyClock& clock_in,
      media::CaptureBackend*& capture_in,
      bool& capture_degraded_in,
      bool& video_done_in,
      transport::SendQueue& send_queue_in,
      input::InputPipeline& pipeline_in,
      bool& cursor_channel_active_in,
      std::uint32_t& capture_display_id_in,
      const std::vector<std::uint8_t>& stimulus_in,
      int source_width_in,
      int source_height_in,
      bool& lock_capture_active_in,
      VideoEncoderOwner& video_encoder_in,
      media::EncoderConfig& encoder_config_in,
      std::uint32_t& encoder_width_in,
      std::uint32_t& encoder_height_in,
      bool& encoder_streamed_in,
      media::AdaptiveRateController& adaptive_in,
      bool& adaptive_width_known_in,
      media::ScaleRequest& active_scale_in,
      media::CropPlan& applied_geometry_in,
      bool& have_applied_geometry_in,
      BlackFrameDetector& black_detector_in,
      const std::uint32_t& black_frames_to_degrade_in,
      bool& capture_black_active_in,
      std::uint32_t& capture_black_degradations_in,
      std::uint64_t& capture_black_frames_in,
      std::uint64_t& capture_black_report_us_in,
      std::uint64_t& capture_black_since_us_in,
      std::uint64_t& capture_black_skipped_in,
      std::uint32_t& capture_black_streak_in,
      bool& capture_failing_in,
      std::uint64_t& capture_frames_in,
      media::FrameGeometry& capture_geometry_applied_in,
      bool& capture_idle_in,
      std::uint64_t& capture_recoveries_in,
      std::uint64_t& capture_scale_black_in,
      std::uint32_t& capture_source_height_in,
      std::uint32_t& capture_source_width_in,
      std::uint64_t& capture_unusable_frames_in,
      bool& content_static_in,
      std::uint32_t& cursor_frame_height_in,
      std::uint32_t& cursor_frame_width_in,
      std::uint64_t& cursor_last_pts_us_in,
      std::uint64_t& edge_changed_frames_in,
      std::uint64_t& edge_recheck_frames_in,
      std::vector<std::uint32_t>& encode_latency_us_ring_in,
      std::uint64_t& encoder_rebuild_failures_in,
      std::uint64_t& encoder_recoveries_in,
      std::uint32_t& feedback_link_kbps_in,
      std::uint64_t& feedback_samples_received_in,
      bool& forced_keyframe_pending_in,
      std::uint32_t& frame_id_base_in,
      std::uint32_t& frame_id_high_water_in,
      std::uint64_t& frame_interval_us_in,
      std::uint64_t& frame_wire_bytes_in,
      std::uint64_t& frames_dropped_stale_in,
      std::uint64_t& frames_skipped_budget_in,
      bool& gap_pending_in,
      std::uint32_t& geometry_mismatch_streak_in,
      bool& geometry_supported_in,
      bool& gop_api_judged_in,
      bool& have_last_keyframe_id_in,
      std::uint64_t& idr_requests_unfulfilled_in,
      std::uint64_t& idr_tx_frame_in,
      std::uint64_t& keyframe_forces_in,
      std::uint32_t& keyframe_spacing_samples_in,
      std::uint64_t& keyframe_suppressed_in,
      media::ChangeResult& last_change_in,
      std::uint32_t& last_frame_bytes_in,
      std::vector<std::uint8_t>& last_frame_copy_in,
      std::uint32_t& last_frame_height_in,
      std::uint32_t& last_frame_stride_in,
      std::uint32_t& last_frame_width_in,
      std::uint64_t& last_geometry_check_us_in,
      std::uint64_t& last_geometry_reinit_us_in,
      std::uint64_t& last_idr_us_in,
      std::uint32_t& last_keyframe_id_in,
      std::uint64_t& last_on_demand_idr_us_in,
      std::uint64_t& last_tx_us_in,
      std::uint64_t& next_frame_us_in,
      std::uint64_t& peer_norecv_report_us_in,
      std::uint64_t& peer_norecv_reports_in,
      media::PeerPictureGate& peer_picture_in,
      std::uint64_t& peer_recv_at_last_idr_in,
      std::uint64_t& peer_recv_frames_total_in,
      std::uint64_t& pump_video_calls_in,
      std::uint64_t& scale_black_report_us_in,
      bool& scale_disabled_in,
      bool& scale_failed_reported_in,
      bool& scale_unavailable_reported_in,
      std::uint32_t& scaled_dst_height_in,
      std::uint32_t& scaled_dst_width_in,
      media::FrameBuffer& scaled_frame_in,
      std::uint32_t& scaled_src_height_in,
      std::uint32_t& scaled_src_width_in,
      std::uint64_t& scattered_bbox_reports_in,
      bool& session_start_idr_done_in,
      std::uint64_t& stall_reported_us_in,
      bool& static_active_in,
      std::uint64_t& static_enter_us_in,
      std::uint64_t& static_report_us_in,
      std::vector<std::uint8_t>& stimulus_filtered_in,
      std::uint64_t& suppressed_report_us_in,
      double& text_coverage_sum_in,
      std::uint64_t& text_filter_frames_in,
      media::TextMask& text_mask_in,
      std::uint64_t& tx_blocked_us_in,
      std::uint64_t& video_frame_index_in,
      std::uint64_t& video_live_last_bytes_in,
      std::uint64_t& video_live_last_frames_in,
      std::uint64_t& video_live_last_us_in,
      std::uint64_t& video_packets_out_in,
      std::uint64_t& video_send_failures_in,
      std::uint64_t& video_skipped_frames_in,
      std::uint64_t& video_started_us_in,
      std::uint64_t& video_submitted_in,
      std::uint64_t& video_tx_bytes_in,
      std::uint64_t& video_tx_frames_in,
      std::uint64_t& video_tx_keyframes_in,
      protocol::ViewportAck& viewport_ack_out_in,
      bool& viewport_ack_pending_in,
      std::uint64_t& viewport_applied_in,
      double& viewport_client_scale_in,
      bool& viewport_crop_unavailable_reported_in,
      std::uint32_t& viewport_device_height_in,
      std::uint32_t& viewport_device_width_in,
      std::uint64_t& viewport_idr_in,
      bool& viewport_pending_in,
      bool& viewport_received_in,
      media::NormRectQ16& viewport_rect_in,
      bool& viewport_refresh_pending_in,
      std::uint64_t& viewport_request_us_in,
      std::uint32_t& viewport_seq_in,
      std::uint64_t& viewport_static_in,
      media::FrameChangeDetector& change_detector_in,
      media::TextProtectGate& text_protect_gate_in,
      media::TextCoverageGate& coverage_gate_in,
      media::RegionFilterConfig& active_filter_in,
      FaultBackoff& capture_backoff_in,
      FaultBackoff& encoder_backoff_in,
      media::BitrateBudget& bitrate_budget_in);

  void SetPrintStatsCallback(std::function<void()> cb) { print_stats_ = std::move(cb); }
  void SetStopLockShareCallback(std::function<void(const char*, bool)> cb) {
    stop_lock_share_ = std::move(cb);
  }

  void Pump();
  void ApplyAdaptive();
  Status RequestIdrGated(const std::string& reason, std::uint32_t frame_id, bool bypass_gate,
                         bool peer_needs_reference = false);
  Status ReselectCapture(const char* reason);

 private:
  void ReleaseEncoder();
  bool RebuildEncoder(std::uint32_t width, std::uint32_t height, const char* why,
                      bool planned = false);
  bool ReinitCapture(const char* why);
  bool FallbackCapture(const char* reason);
  bool DisplayGeometryChanged(std::uint32_t frame_width, std::uint32_t frame_height);
  void DrainEncoded();
  void NoteStall(std::uint64_t now_us);

  const HostConfig& config;
  SteadyClock& clock;
  media::CaptureBackend*& capture;
  bool& capture_degraded;
  bool& video_done;
  transport::SendQueue& send_queue;
  input::InputPipeline& pipeline;
  bool& cursor_channel_active;
  std::uint32_t& capture_display_id;
  const std::vector<std::uint8_t>& stimulus;
  int source_width;
  int source_height;
  bool& lock_capture_active;
  VideoEncoderOwner& video_encoder;
  media::EncoderConfig& encoder_config;
  std::uint32_t& encoder_width;
  std::uint32_t& encoder_height;
  bool& encoder_streamed;
  media::AdaptiveRateController& adaptive;
  bool& adaptive_width_known;
  media::ScaleRequest& active_scale;
  media::CropPlan& applied_geometry;
  bool& have_applied_geometry;
  BlackFrameDetector& black_detector;
  const std::uint32_t& black_frames_to_degrade;
  bool& capture_black_active;
  std::uint32_t& capture_black_degradations;
  std::uint64_t& capture_black_frames;
  std::uint64_t& capture_black_report_us;
  std::uint64_t& capture_black_since_us;
  std::uint64_t& capture_black_skipped;
  std::uint32_t& capture_black_streak;
  bool& capture_failing;
  std::uint64_t& capture_frames;
  media::FrameGeometry& capture_geometry_applied;
  bool& capture_idle;
  std::uint64_t& capture_recoveries;
  std::uint64_t& capture_scale_black;
  std::uint32_t& capture_source_height;
  std::uint32_t& capture_source_width;
  std::uint64_t& capture_unusable_frames;
  bool& content_static;
  std::uint32_t& cursor_frame_height;
  std::uint32_t& cursor_frame_width;
  std::uint64_t& cursor_last_pts_us;
  std::uint64_t& edge_changed_frames;
  std::uint64_t& edge_recheck_frames;
  std::vector<std::uint32_t>& encode_latency_us_ring;
  std::uint64_t& encoder_rebuild_failures;
  std::uint64_t& encoder_recoveries;
  std::uint32_t& feedback_link_kbps;
  std::uint64_t& feedback_samples_received;
  bool& forced_keyframe_pending;
  std::uint32_t& frame_id_base;
  std::uint32_t& frame_id_high_water;
  std::uint64_t& frame_interval_us;
  std::uint64_t& frame_wire_bytes;
  std::uint64_t& frames_dropped_stale;
  std::uint64_t& frames_skipped_budget;
  bool& gap_pending;
  std::uint32_t& geometry_mismatch_streak;
  bool& geometry_supported;
  bool& gop_api_judged;
  bool& have_last_keyframe_id;
  std::uint64_t& idr_requests_unfulfilled;
  std::uint64_t& idr_tx_frame;
  std::uint64_t& keyframe_forces;
  std::uint32_t& keyframe_spacing_samples;
  std::uint64_t& keyframe_suppressed;
  media::ChangeResult& last_change;
  std::uint32_t& last_frame_bytes;
  std::vector<std::uint8_t>& last_frame_copy;
  std::uint32_t& last_frame_height;
  std::uint32_t& last_frame_stride;
  std::uint32_t& last_frame_width;
  std::uint64_t& last_geometry_check_us;
  std::uint64_t& last_geometry_reinit_us;
  std::uint64_t& last_idr_us;
  std::uint32_t& last_keyframe_id;
  std::uint64_t& last_on_demand_idr_us;
  std::uint64_t& last_tx_us;
  std::uint64_t& next_frame_us;
  std::uint64_t& peer_norecv_report_us;
  std::uint64_t& peer_norecv_reports;
  media::PeerPictureGate& peer_picture;
  std::uint64_t& peer_recv_at_last_idr;
  std::uint64_t& peer_recv_frames_total;
  std::uint64_t& pump_video_calls;
  std::uint64_t& scale_black_report_us;
  bool& scale_disabled;
  bool& scale_failed_reported;
  bool& scale_unavailable_reported;
  std::uint32_t& scaled_dst_height;
  std::uint32_t& scaled_dst_width;
  media::FrameBuffer& scaled_frame;
  std::uint32_t& scaled_src_height;
  std::uint32_t& scaled_src_width;
  std::uint64_t& scattered_bbox_reports;
  bool& session_start_idr_done;
  std::uint64_t& stall_reported_us;
  bool& static_active;
  std::uint64_t& static_enter_us;
  std::uint64_t& static_report_us;
  std::vector<std::uint8_t>& stimulus_filtered;
  std::uint64_t& suppressed_report_us;
  double& text_coverage_sum;
  std::uint64_t& text_filter_frames;
  media::TextMask& text_mask;
  std::uint64_t& tx_blocked_us;
  std::uint64_t& video_frame_index;
  std::uint64_t& video_live_last_bytes;
  std::uint64_t& video_live_last_frames;
  std::uint64_t& video_live_last_us;
  std::uint64_t& video_packets_out;
  std::uint64_t& video_send_failures;
  std::uint64_t& video_skipped_frames;
  std::uint64_t& video_started_us;
  std::uint64_t& video_submitted;
  std::uint64_t& video_tx_bytes;
  std::uint64_t& video_tx_frames;
  std::uint64_t& video_tx_keyframes;
  protocol::ViewportAck& viewport_ack_out;
  bool& viewport_ack_pending;
  std::uint64_t& viewport_applied;
  double& viewport_client_scale;
  bool& viewport_crop_unavailable_reported;
  std::uint32_t& viewport_device_height;
  std::uint32_t& viewport_device_width;
  std::uint64_t& viewport_idr;
  bool& viewport_pending;
  bool& viewport_received;
  media::NormRectQ16& viewport_rect;
  bool& viewport_refresh_pending;
  std::uint64_t& viewport_request_us;
  std::uint32_t& viewport_seq;
  std::uint64_t& viewport_static;
  media::FrameChangeDetector& change_detector;
  media::TextProtectGate& text_protect_gate;
  media::TextCoverageGate& coverage_gate;
  media::RegionFilterConfig& active_filter;
  FaultBackoff& capture_backoff;
  FaultBackoff& encoder_backoff;
  media::BitrateBudget& bitrate_budget;

  std::function<void()> print_stats_;
  std::function<void(const char*, bool)> stop_lock_share_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_
