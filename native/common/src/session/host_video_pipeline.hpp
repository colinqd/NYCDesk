// 宿主视频泵：采集 → 判黑/静止/文字保护 → 裁剪缩放 → 编码 → 发送 → 恢复。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块（约 2,900 行）只通过引用读写会话状态，
// 不拥有任何对象；拆成独立 TU 之后 host_runner.cpp 只剩会话编排与消息接线。
//
// 为什么成员是引用而不是值：这些状态的生命周期仍属于 RunHost（锁屏共享、主循环统计、
// 消息处理器都要读写同一份），引用成员让搬移后的函数体逐字不变，行为零差异。

#ifndef NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_
#define NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/fault_backoff.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/input/input_pipeline.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/media/config_trace.hpp"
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
#include "nycdesk/session/backpressure.hpp"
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
      bool& encoder_has_input_in,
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
      media::BitrateBudget& bitrate_budget_in,
      bool& video_enabled_in)
    :       config(config_in),
      video_enabled(video_enabled_in),
      clock(clock_in),
      capture(capture_in),
      capture_degraded(capture_degraded_in),
      video_done(video_done_in),
      send_queue(send_queue_in),
      pipeline(pipeline_in),
      cursor_channel_active(cursor_channel_active_in),
      capture_display_id(capture_display_id_in),
      stimulus(stimulus_in),
      source_width(source_width_in),
      source_height(source_height_in),
      lock_capture_active(lock_capture_active_in),
      video_encoder(video_encoder_in),
      encoder_config(encoder_config_in),
      encoder_width(encoder_width_in),
      encoder_height(encoder_height_in),
      encoder_streamed(encoder_streamed_in),
      encoder_has_input(encoder_has_input_in),
      adaptive(adaptive_in),
      adaptive_width_known(adaptive_width_known_in),
      active_scale(active_scale_in),
      applied_geometry(applied_geometry_in),
      have_applied_geometry(have_applied_geometry_in),
      black_detector(black_detector_in),
      black_frames_to_degrade(black_frames_to_degrade_in),
      capture_black_active(capture_black_active_in),
      capture_black_degradations(capture_black_degradations_in),
      capture_black_frames(capture_black_frames_in),
      capture_black_report_us(capture_black_report_us_in),
      capture_black_since_us(capture_black_since_us_in),
      capture_black_skipped(capture_black_skipped_in),
      capture_black_streak(capture_black_streak_in),
      capture_failing(capture_failing_in),
      capture_frames(capture_frames_in),
      capture_geometry_applied(capture_geometry_applied_in),
      capture_idle(capture_idle_in),
      capture_recoveries(capture_recoveries_in),
      capture_scale_black(capture_scale_black_in),
      capture_source_height(capture_source_height_in),
      capture_source_width(capture_source_width_in),
      capture_unusable_frames(capture_unusable_frames_in),
      content_static(content_static_in),
      cursor_frame_height(cursor_frame_height_in),
      cursor_frame_width(cursor_frame_width_in),
      cursor_last_pts_us(cursor_last_pts_us_in),
      edge_changed_frames(edge_changed_frames_in),
      edge_recheck_frames(edge_recheck_frames_in),
      encode_latency_us_ring(encode_latency_us_ring_in),
      encoder_rebuild_failures(encoder_rebuild_failures_in),
      encoder_recoveries(encoder_recoveries_in),
      feedback_link_kbps(feedback_link_kbps_in),
      feedback_samples_received(feedback_samples_received_in),
      forced_keyframe_pending(forced_keyframe_pending_in),
      frame_id_base(frame_id_base_in),
      frame_id_high_water(frame_id_high_water_in),
      frame_interval_us(frame_interval_us_in),
      frames_dropped_stale(frames_dropped_stale_in),
      frames_skipped_budget(frames_skipped_budget_in),
      gap_pending(gap_pending_in),
      geometry_mismatch_streak(geometry_mismatch_streak_in),
      geometry_supported(geometry_supported_in),
      gop_api_judged(gop_api_judged_in),
      have_last_keyframe_id(have_last_keyframe_id_in),
      idr_requests_unfulfilled(idr_requests_unfulfilled_in),
      idr_tx_frame(idr_tx_frame_in),
      keyframe_forces(keyframe_forces_in),
      keyframe_spacing_samples(keyframe_spacing_samples_in),
      keyframe_suppressed(keyframe_suppressed_in),
      last_change(last_change_in),
      last_frame_bytes(last_frame_bytes_in),
      last_frame_copy(last_frame_copy_in),
      last_frame_height(last_frame_height_in),
      last_frame_stride(last_frame_stride_in),
      last_frame_width(last_frame_width_in),
      last_geometry_check_us(last_geometry_check_us_in),
      last_geometry_reinit_us(last_geometry_reinit_us_in),
      last_idr_us(last_idr_us_in),
      last_keyframe_id(last_keyframe_id_in),
      last_on_demand_idr_us(last_on_demand_idr_us_in),
      last_tx_us(last_tx_us_in),
      next_frame_us(next_frame_us_in),
      peer_norecv_report_us(peer_norecv_report_us_in),
      peer_norecv_reports(peer_norecv_reports_in),
      peer_picture(peer_picture_in),
      peer_recv_at_last_idr(peer_recv_at_last_idr_in),
      peer_recv_frames_total(peer_recv_frames_total_in),
      pump_video_calls(pump_video_calls_in),
      scale_black_report_us(scale_black_report_us_in),
      scale_disabled(scale_disabled_in),
      scale_failed_reported(scale_failed_reported_in),
      scale_unavailable_reported(scale_unavailable_reported_in),
      scaled_dst_height(scaled_dst_height_in),
      scaled_dst_width(scaled_dst_width_in),
      scaled_frame(scaled_frame_in),
      scaled_src_height(scaled_src_height_in),
      scaled_src_width(scaled_src_width_in),
      scattered_bbox_reports(scattered_bbox_reports_in),
      session_start_idr_done(session_start_idr_done_in),
      stall_reported_us(stall_reported_us_in),
      static_active(static_active_in),
      static_enter_us(static_enter_us_in),
      static_report_us(static_report_us_in),
      stimulus_filtered(stimulus_filtered_in),
      suppressed_report_us(suppressed_report_us_in),
      text_coverage_sum(text_coverage_sum_in),
      text_filter_frames(text_filter_frames_in),
      text_mask(text_mask_in),
      tx_blocked_us(tx_blocked_us_in),
      video_frame_index(video_frame_index_in),
      video_live_last_bytes(video_live_last_bytes_in),
      video_live_last_frames(video_live_last_frames_in),
      video_live_last_us(video_live_last_us_in),
      video_packets_out(video_packets_out_in),
      video_send_failures(video_send_failures_in),
      video_skipped_frames(video_skipped_frames_in),
      video_started_us(video_started_us_in),
      video_submitted(video_submitted_in),
      video_tx_bytes(video_tx_bytes_in),
      video_tx_frames(video_tx_frames_in),
      video_tx_keyframes(video_tx_keyframes_in),
      viewport_ack_out(viewport_ack_out_in),
      viewport_ack_pending(viewport_ack_pending_in),
      viewport_applied(viewport_applied_in),
      viewport_client_scale(viewport_client_scale_in),
      viewport_crop_unavailable_reported(viewport_crop_unavailable_reported_in),
      viewport_device_width(viewport_device_width_in),
      viewport_idr(viewport_idr_in),
      viewport_pending(viewport_pending_in),
      viewport_received(viewport_received_in),
      viewport_rect(viewport_rect_in),
      viewport_refresh_pending(viewport_refresh_pending_in),
      viewport_request_us(viewport_request_us_in),
      viewport_seq(viewport_seq_in),
      viewport_static(viewport_static_in),
      change_detector(change_detector_in),
      text_protect_gate(text_protect_gate_in),
      coverage_gate(coverage_gate_in),
      active_filter(active_filter_in),
      capture_backoff(capture_backoff_in),
      encoder_backoff(encoder_backoff_in),
      bitrate_budget(bitrate_budget_in) {}

  void SetPrintStatsCallback(std::function<void()> cb) { print_stats_ = std::move(cb); }
  void SetStopLockShareCallback(std::function<void(const char*, bool)> cb) {
    stop_lock_share_ = std::move(cb);
  }

  void Pump();
  /**
   * 会话循环是否应该用注入的精确睡眠（NYCD-511 L2）：只有活跃视频/采集才需要高节拍；
   * 空闲或 video_enable off 时返回 false，循环回到 sleep_for 的原节拍（NYCD-433 省电）。
   */
  bool WantsPreciseSleep() const noexcept {
    return config.video && video_enabled && !video_done &&
           (capture != nullptr || !stimulus.empty() || !config.stimulus_frames.empty());
  }
  void ApplyAdaptive();
  Status RequestIdrGated(const std::string& reason, std::uint32_t frame_id, bool bypass_gate,
                         bool peer_needs_reference = false);
  Status ReselectCapture(const char* reason);
  /** 视频道上还没发完的关键帧字节数（反馈门折算积压时扣掉它，见 backpressure.hpp）。 */
  std::size_t InflightKeyframeBytes() const;
  /**
   * 在途队头帧的剩余字节数（NYCD-506）：关键帧与 P 帧都算。单帧在飞是必须整颗送达的
   * 突发，按内容码率折算会变成几百毫秒的假积压，把自适应按到码率地板（1700）→ 预算拒发
   * → 1s 停顿；队头之后压着的帧才由 VideoBacklogBytes 扣出真积压。
   */
  std::size_t InflightFrameBytes();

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
  // 画面开关（schema_rev 36，NYCD-433 任务 B）：false = 这一拍整个跳过（不采、不编、
  // 不发）。引用 RunHost 的状态——开关由 session.video_enable 的处理器写，泵在这边读；
  // 同一线程先后执行，无需同步。恢复（重新 Init + 补 IDR）由 RunHost 的处理器做，
  // 不在这里做：它要按锁屏共享的组合状态选路径（见 host_runner.cpp）。
  bool& video_enabled;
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
  bool& encoder_has_input;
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

  // 下一帧的字节估计（NYCD-414）：预算放行用它判「这一帧放不放」。上一帧是关键帧时
  // 不能拿关键帧的大小估下一帧（下一帧几乎必然是 P 帧）—— 低目标下那会让预算在每颗
  // 关键帧之后拒发整整一秒（2300 kbps 窗口 330 KB，228 KB 关键帧之后 228+228 > 330）。
  std::uint32_t next_frame_estimate_{4096};
  std::uint32_t last_p_frame_bytes_{0};
  std::uint64_t encode_submit_us_{0};
  InflightKeyframeTracker keyframe_inflight_;
  InflightFrameTracker frame_inflight_;

  std::function<void()> print_stats_;
  std::function<void(const char*, bool)> stop_lock_share_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_VIDEO_PIPELINE_HPP_
