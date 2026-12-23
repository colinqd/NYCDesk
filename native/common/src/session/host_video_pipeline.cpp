// 宿主视频泵实现（从 host_runner.cpp 拆出，NYCD-372）。
//
// 函数体逐字搬移，只把 lambda 头换成成员函数定义；成员引用与 RunHost 的局部变量同名，
// 所以除了下面列出的跨 lambda 调用改名之外，没有第二处语义改动。

#include "host_video_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

#include "nycdesk/common/capture_reselect.hpp"
#include "nycdesk/common/display_wire.hpp"
#include "nycdesk/common/percentile.hpp"
#include "nycdesk/common/redact.hpp"
#include "nycdesk/media/audio_level.hpp"
#include "nycdesk/media/config_trace.hpp"
#include "nycdesk/media/feedback_gate.hpp"
#include "nycdesk/media/idr_gate.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/session/backpressure.hpp"
#include "nycdesk/session/lock_share_report.hpp"
#include "nycdesk/session/synthetic_cursor.hpp"

namespace nycdesk {
namespace session {

HostVideoPipeline::HostVideoPipeline(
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
      media::BitrateBudget& bitrate_budget_in)
    :       config(config_in),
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
      frame_wire_bytes(frame_wire_bytes_in),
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
      viewport_device_height(viewport_device_height_in),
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

void HostVideoPipeline::ApplyAdaptive() {
  const media::AdaptiveTarget& target = adaptive.target();
  const char* kind = "bitrate";
  switch (adaptive.last_step()) {
    case media::AdaptiveStepKind::Bitrate:
      kind = "bitrate";
      break;
    case media::AdaptiveStepKind::Fps:
      kind = "fps";
      break;
    case media::AdaptiveStepKind::Resolution:
      kind = "resolution";
      break;
    case media::AdaptiveStepKind::None:
      kind = "none";
      break;
  }
  // 分辨率变化由缩放那一跳体现：下一帧的 width/height 与基线不同，
  // FrameChangeDetector::Analyze 会判"尺寸变了"→ 作废基线并强制发一帧（见 frame_change.hpp）。
  // 所以这里不需要（也不应该）手动 Reset：fps/码率变化时画面内容没变，基线就该继续有效。
  active_scale.max_width = target.width;
  if (target.fps > 0 && target.fps != config.video_fps) {
    frame_interval_us = 1000000ull / static_cast<std::uint64_t>(target.fps);
  } else {
    frame_interval_us = config.video_fps > 0
                            ? 1000000ull / static_cast<std::uint64_t>(config.video_fps)
                            : 33333ull;
  }
  if (video_encoder.encoder != nullptr && encoder_config.target_bitrate_kbps != target.kbps) {
    encoder_config.target_bitrate_kbps = target.kbps;
    encoder_config.max_bitrate_kbps = target.kbps * 3u / 2u;
    bitrate_budget.SetTargetKbps(target.kbps);
    // GOP 跟着码率档走（60/40/25 帧）：IDR 开销与"恢复延迟"的平衡点是码率的函数。
    encoder_config.keyframe_interval =
        static_cast<std::uint8_t>(media::KeyframeIntervalForKbps(target.kbps));
    // 码率只改输出类型上的均值属性：对同步 MFT（软编）这是既有路径，实测稳定。
    // 尺寸变化不走这里 —— 那条路径要新建编码器（见 pump_video 里的 rebuild_encoder）。
    const Status reconfigured = video_encoder.encoder->Configure(encoder_config);
    if (!IsOk(reconfigured)) {
      std::fprintf(stderr, "host: 自适应重配码率失败（%s）\n", StatusName(reconfigured));
    }
  }
  // 降档之后立刻要一个 IDR：不请求的话，新目标要等下一个 GOP（最长 2 秒）才见效，
  // 而这两秒正是用户看着花屏的那两秒。
  if (video_encoder.encoder != nullptr) {
    (void)video_encoder.encoder->RequestKeyframe();
    forced_keyframe_pending = true;
  }
  std::printf("adaptive step=%s from=%u to=%u reason=%s target_kbps=%u target_fps=%u "
              "target_width=%u measured_kbps=%u\n",
              kind, static_cast<unsigned>(adaptive.last_from()),
              static_cast<unsigned>(adaptive.last_to()), adaptive.last_reason(),
              static_cast<unsigned>(target.kbps), static_cast<unsigned>(target.fps),
              static_cast<unsigned>(target.width),
              static_cast<unsigned>(adaptive.measured_kbps()));
  // 地板日志（Captain 2026-11-30）：只打「不降了」看不出为什么降不动。分成两行是因为
  // 「到了地板」与「本来就要降」是两种状态：前者需要人去调 --max-width 或查链路，
  // 后者是自适应正常干活。
  // 三级诊断（Captain 2026-12-01 第 5 条）：每次生效值变化都把"设置值 → 生效值 →
  // 实际输出"打出来，不一致就带原因。用户定位"200 kbps"时缺的就是这一行。
  // 参数顺序按 ParamTrace 的声明序（C++17 没有指定初始化器）。
  std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                          "bitrate_kbps", config.video_bitrate_kbps, target.kbps,
                          adaptive.measured_kbps() == 0
                              ? -1
                              : static_cast<std::int64_t>(adaptive.measured_kbps()),
                          "adaptive"})
                          .c_str());
  std::printf("%s\n", media::FormatParamTrace(media::ParamTrace{
                          "fps", config.video_fps, target.fps, -1, "adaptive"})
                          .c_str());
  std::printf("%s\n",
              media::FormatParamTrace(media::ParamTrace{
                  "width",
                  config.scale.max_width == 0 ? source_width : config.scale.max_width,
                  target.width == 0 ? source_width : target.width, -1, "adaptive_resolution"})
                  .c_str());
  std::fflush(stdout);
  if (adaptive.last_floor_hit()) {
    std::printf("adaptive floor=%u reason=resolution_floor width_target=%u target_kbps=%u\n",
                static_cast<unsigned>(adaptive.bitrate_floor_kbps()),
                static_cast<unsigned>(target.width), static_cast<unsigned>(target.kbps));
  }
  std::fflush(stdout);
}

void HostVideoPipeline::ReleaseEncoder() {
  if (video_encoder.encoder != nullptr) {
    video_encoder.encoder->Shutdown();
    delete video_encoder.encoder;
    video_encoder.encoder = nullptr;
  }
}

bool HostVideoPipeline::RebuildEncoder(std::uint32_t width, std::uint32_t height, const char* why, bool planned) {
  // 新编码器从 0 开始数：接着会话已经发出去的号往后排，别让对端把新流当成过期帧。
  frame_id_base = frame_id_high_water + 1;
  have_last_keyframe_id = false;  // 序号空间换了，GOP 间距不能拿旧值减
  ReleaseEncoder();
  media::EncoderConfig adjusted = encoder_config;
  adjusted.width = static_cast<std::uint16_t>(width);
  adjusted.height = static_cast<std::uint16_t>(height);
  media::VideoEncoder* raw = nullptr;
  const Status created = media::CreateVideoEncoder(adjusted, &raw);
  const char* line = planned ? "encoder_rebuild" : "encoder_recover";
  if (!IsOk(created) || raw == nullptr) {
    ++encoder_rebuild_failures;
    // retry_ms 是下一次尝试的等待窗口：没有它，运维看到的是一串「正在重建」而没有节拍。
    std::printf("%s why=%s size=%ux%u ok=0 reason=%s retry_ms=%u\n", line, why,
                static_cast<unsigned>(width), static_cast<unsigned>(height),
                StatusName(created), static_cast<unsigned>(encoder_backoff.retry_delay_ms()));
    std::fflush(stdout);
    return false;
  }
  video_encoder.encoder = raw;
  encoder_config = adjusted;
  encoder_width = width;
  encoder_height = height;
  encoder_streamed = false;
  if (!planned) {
    ++encoder_recoveries;
  }
  std::printf("%s why=%s size=%ux%u ok=1 attempt=%u\n", line, why,
              static_cast<unsigned>(width), static_cast<unsigned>(height),
              static_cast<unsigned>(encoder_backoff.attempts()));
  std::fflush(stdout);
  // 新编码器的第一个包必须是 IDR，否则对端从参考断裂处一路花屏到下一个 GOP。
  if (IsOk(video_encoder.encoder->RequestKeyframe())) {
    forced_keyframe_pending = true;
  }
  // 同上：清零交给第一次真正编码成功的那一帧，不在这里做。
  return true;
}

bool HostVideoPipeline::ReinitCapture(const char* why) {
  if (capture == nullptr) {
    return false;
  }
  media::CaptureRequest request;
  request.display_id = capture_display_id;
  request.max_fps = config.video_fps;
  request.allow_cursor = !cursor_channel_active;
  request.preferred = capture->level();  // 不升不降：只重建同一级
  const Status status = capture->Init(request);
  if (!IsOk(status)) {
    std::printf("capture_recover why=%s level=%s ok=0 reason=%s retry_ms=%u\n", why,
                CaptureLevelLabel(capture->level()), StatusName(status),
                static_cast<unsigned>(capture_backoff.retry_delay_ms()));
    std::fflush(stdout);
    return false;
  }
  ++capture_recoveries;
  std::printf("capture_recover why=%s level=%s ok=1 attempt=%u\n", why,
              CaptureLevelLabel(capture->level()),
              static_cast<unsigned>(capture_backoff.attempts()));
  std::fflush(stdout);
  // 捕获重建期间丢掉的帧让对端的参考帧断了：必须补一个 IDR，否则画面要等下一个 GOP
  // 才回来（30fps × keyframe_interval 60 = 2s 的黑/花屏）。
  if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
    forced_keyframe_pending = true;
  }
  // 注意：这里**不**清零退避。Init 成功只说明「后端接受了重建」，不说明故障过去了 ——
  // 立刻清零会让「重建成功、下一帧又坏」的循环退化成每 2 帧一次 Initialize（30fps 下
  // 每秒 15 次），正是退避要防的那件事。清零交给第一帧真正取到/编码成功的地方。
  return true;
}

bool HostVideoPipeline::FallbackCapture(const char* reason) {
  if (capture == nullptr) {
    return false;
  }
  // 锁屏共享期间没有「下一档」：WGC/DXGI/GDI 在安全桌面上全都不成立，
  // 唯一正确的源是共享段。阶梯在这里必须停手，否则会把画面切到一条必然黑屏的后端。
  if (lock_capture_active) {
    return false;
  }
  const CaptureLevel from_level = capture->level();
  const char* from = CaptureLevelLabel(from_level);
  if (config.capture_forced || config.capture_ladder.empty()) {
    // `--capture X` 是用户的显式选择：**不许**偷偷换成别的后端（那会把「我要看 WGC 的
    // 问题」变成「看到的是 GDI」）。如实说没有下一档，交给同一级的退避重建。
    std::printf("capture_fallback from=%s reason=%s to=none forced=1\n", from, reason);
    std::fflush(stdout);
    return false;
  }
  const std::vector<CaptureLevel>& ladder = config.capture_ladder;
  std::size_t from_index = 0;
  bool found = false;
  for (std::size_t i = 0; i < ladder.size(); ++i) {
    if (ladder[i] == from_level) {
      from_index = i;
      found = true;
      break;
    }
  }
  const std::size_t first_candidate = found ? from_index + 1 : 0;
  if (first_candidate >= ladder.size()) {
    // 已经在阶梯的最后一档：没有下一档可降。这里**不打印** to=none —— 每拍都打一行
    // "没有下一档"会把日志灌满，而 `capture_fault ... level=<最后一档>` 已经把这件事说清楚了。
    return false;
  }
  media::CaptureRequest request;
  request.display_id = capture_display_id;
  request.max_fps = config.video_fps;
  request.allow_cursor = !cursor_channel_active;
  for (std::size_t i = first_candidate; i < ladder.size(); ++i) {
    request.preferred = ladder[i];
    if (!IsOk(capture->Init(request))) {
      continue;
    }
    ++capture_recoveries;
    capture_degraded = true;
    std::printf("capture_fallback from=%s reason=%s to=%s\n", from, reason,
                CaptureLevelLabel(ladder[i]));
    std::fflush(stdout);
    // 换后端期间丢掉的帧让对端的参考帧断了：补一颗 IDR，否则画面要等下一个 GOP。
    if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
    return true;
  }
  std::printf("capture_fallback from=%s reason=%s to=none\n", from, reason);
  std::fflush(stdout);
  return false;
}

Status HostVideoPipeline::ReselectCapture(const char* reason) {
  if (capture == nullptr) {
    return Status::NotSupported;
  }
  // 锁屏共享期间没有「下一档」：WGC/DXGI/GDI 在安全桌面上全都不成立（同 fallback_capture）。
  if (lock_capture_active) {
    return Status::NotSupported;
  }
  const CaptureLevel from_level = capture->level();
  if (config.capture_forced || config.capture_ladder.empty()) {
    // `--capture X` 是用户的显式选择：**不许**偷偷换成别的后端。
    std::printf("capture_reselect reason=%s from=%s to=none forced=1\n", reason,
                CaptureLevelLabel(from_level));
    std::fflush(stdout);
    return Status::NotSupported;
  }
  const std::vector<CaptureLevel> candidates =
      CaptureReselectOrder(config.capture_ladder, from_level);
  media::CaptureRequest request;
  request.display_id = capture_display_id;
  request.max_fps = config.video_fps;
  request.allow_cursor = !cursor_channel_active;
  for (const CaptureLevel level : candidates) {
    request.preferred = level;
    if (!IsOk(capture->Init(request))) {
      continue;
    }
    ++capture_recoveries;
    capture_degraded = level != config.capture_ladder.front();
    std::printf("capture_reselect reason=%s from=%s to=%s\n", reason,
                CaptureLevelLabel(from_level), CaptureLevelLabel(level));
    std::fflush(stdout);
    // 换级期间丢掉的帧让对端的参考帧断了：补一颗 IDR，否则画面要等下一个 GOP 才回来。
    if (video_encoder.encoder != nullptr && IsOk(video_encoder.encoder->RequestKeyframe())) {
      forced_keyframe_pending = true;
    }
    return Status::Ok;
  }
  std::printf("capture_reselect reason=%s from=%s to=none\n", reason,
              CaptureLevelLabel(from_level));
  std::fflush(stdout);
  return Status::NotSupported;
}

bool HostVideoPipeline::DisplayGeometryChanged(std::uint32_t frame_width, std::uint32_t frame_height) {
  if (capture == nullptr) {
    return false;
  }
  const CaptureLevel level = capture->level();
  if (level != CaptureLevel::GdiDesktop && level != CaptureLevel::DxgiDuplication &&
      level != CaptureLevel::WgcDisplay) {
    return false;
  }
  const std::uint64_t now_us = clock.NowUs();
  if (last_geometry_check_us != 0 && now_us - last_geometry_check_us < 1000000ull) {
    return false;
  }
  last_geometry_check_us = now_us;
  const std::vector<DisplayInfo> displays = capture->EnumerateDisplays();
  if (displays.empty()) {
    return false;   // 枚举不出屏表：无从比对，不做结论（也不要去重建一个不知几何的采集）
  }
  bool matched = false;
  for (const DisplayInfo& display : displays) {
    const bool target = capture_display_id == 0 ? display.primary : display.id == capture_display_id;
    if (!target) {
      continue;
    }
    matched = display.width == frame_width && display.height == frame_height;
    if (!matched) {
      std::printf("capture_geometry frame=%ux%u display=%ux%u display_id=%u streak=%u\n",
                  static_cast<unsigned>(frame_width), static_cast<unsigned>(frame_height),
                  static_cast<unsigned>(display.width), static_cast<unsigned>(display.height),
                  static_cast<unsigned>(capture_display_id),
                  static_cast<unsigned>(geometry_mismatch_streak + 1));
      std::fflush(stdout);
    }
    break;
  }
  // 找不到目标屏（枚举表里没有它，例如那块屏刚被拔掉）也按「不符」处理：
  // 继续拿旧表面出帧只会让用户看着一块已经不存在的屏。
  geometry_mismatch_streak = matched ? 0 : geometry_mismatch_streak + 1;
  return geometry_mismatch_streak >= 2;
}

void HostVideoPipeline::DrainEncoded() {
  if (video_encoder.encoder == nullptr) {
    return;
  }
  for (;;) {
    media::EncodedPacket packet{};
    const Status taken = video_encoder.encoder->TakePacket(&packet);
    if (taken == Status::NotFound) {
      break;
    }
    if (!IsOk(taken)) {
      // 取包失败 = 编码器这一路坏了，不是「这条会话不该再有画面」：交给重建逻辑，
      // 由 FaultBackoff 决定什么时候动手（与 Encode 失败同一条通道）。
      std::fprintf(stderr, "host: 取编码包失败（%s）\n", StatusName(taken));
      if (encoder_backoff.NoteFault()) {
        RebuildEncoder(encoder_width, encoder_height, "takepacket");
      }
      break;
    }
    ++video_packets_out;
    if (video_done) {
      continue;
    }
    packet.frame_id = frame_id_base + packet.frame_id;
    if (packet.frame_id > frame_id_high_water) {
      frame_id_high_water = packet.frame_id;
    }
    // 故障注入：模拟链路整帧丢失（诊断/自测专用，默认关闭）。
    // 为什么在上层丢而不是在 SendEncodedFrame 里丢：分片是线上事实，丢帧是会话策略，
    // 把注入点放在策略层才不会污染 wire 层。
    const bool dropped_by_range =
        config.drop_video_count > 0 && packet.frame_id >= config.drop_video_from &&
        packet.frame_id - config.drop_video_from < config.drop_video_count;
    const bool dropped_by_rate =
        config.drop_video_rate_percent > 0 &&
        DropByRate(packet.frame_id, config.drop_video_rate_seed, config.drop_video_rate_percent);
    const bool dropped_by_burst =
        config.drop_video_burst_period > 0 &&
        (packet.frame_id % config.drop_video_burst_period) < config.drop_video_burst_length;
    if (dropped_by_range || dropped_by_rate || dropped_by_burst) {
      std::printf("video_drop frame_id=%u reason=%s\n", packet.frame_id,
                  dropped_by_range ? "range" : (dropped_by_rate ? "rate" : "burst"));
      std::fflush(stdout);
      continue;
    }
    // 围住这一跳的墙钟差 = 本帧在链路上被阻塞的时长（真拥塞的唯一直接证据）。
    const std::uint64_t tx_before_us = clock.NowUs();
    const Status sent = media::SendEncodedFrame(
        send_queue, packet, packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
        static_cast<std::uint16_t>(capture_display_id), 0);
    tx_blocked_us += clock.NowUs() - tx_before_us;
    if (!IsOk(sent)) {
      // 半帧发出去了，对端要等组帧静默超时才会看出"这一帧没了"；面板上必须能数到这条。
      // 不并进 stats.dropped_frames：那一项只记"本端主动丢的最新帧"（五类分账是刻意的，
      // 见 DOC/plan/review-transport-session-security.md §8），链路把帧吃了是另一件事。
      ++video_send_failures;
      std::fprintf(stderr, "host: 视频发送失败（%s），丢弃 frame_id=%u\n", StatusName(sent),
                   packet.frame_id);
      continue;
    }
    if (gap_pending) {
      // 画面回来了：把这段静默的长度写下来 —— 用户报「画面丢了」时唯一能对上时间轴的东西。
      gap_pending = false;
      const std::uint64_t resumed_after_ms =
          last_tx_us == 0 ? 0 : (clock.NowUs() - last_tx_us) / 1000ull;
      std::printf("video_gap resumed_at_frame=%llu silent_ms=%llu\n",
                  static_cast<unsigned long long>(video_tx_frames),
                  static_cast<unsigned long long>(resumed_after_ms));
      std::fflush(stdout);
    }
    last_tx_us = clock.NowUs();
    // 光标打戳用**真的发出去过的那一帧**的 pts（不是最新采集的那一帧）。客户端按
    // `cursor.pts <= 已上屏帧的 pts` 决定画不画（§3.5 的时间对齐），而我们采集到的帧
    // 可能因为静态画面/限流根本没发出去：拿它的 pts 打戳，指针就会永远等在「那一帧」
    // 上，画面越静、指针越不动（2026-12-09 模拟机现场：cursor_rx 每秒 22 条、delta 有值，
    // 屏幕上的箭头却钉在第一次落地的位置上一动不动）。
    cursor_last_pts_us = packet.pts_us;
    ++video_tx_frames;
    video_tx_bytes += packet.size;
    frame_wire_bytes += packet.size;
    // 心跳：首帧建立基线，之后每满 1 秒打一行。数值是「这一秒内」的量，
    // 不是累计值——累计值的差分要 GUI 自己做，而 GUI 断线重连后就对不上了。
    const std::uint64_t live_now_us = last_tx_us;
    if (video_live_last_us == 0) {
      video_live_last_us = live_now_us;
      video_live_last_frames = video_tx_frames;
      video_live_last_bytes = video_tx_bytes;
    } else if (live_now_us - video_live_last_us >= 1000000ull) {
      const double window_s = static_cast<double>(live_now_us - video_live_last_us) / 1e6;
      const double fps = static_cast<double>(video_tx_frames - video_live_last_frames) / window_s;
      const double kbps = static_cast<double>(video_tx_bytes - video_live_last_bytes) * 8.0 /
                          (window_s * 1000.0);
      // 目标三个数是"系统在自动降"的唯一证据：画面变糊时，这一行要能回答降到了多少。
      std::printf(
          "video_live fps=%.1f kbps=%.1f target_kbps=%u fps_target=%u width_target=%u "
          "display_id=%u\n",
          fps, kbps, static_cast<unsigned>(adaptive.target().kbps),
          static_cast<unsigned>(adaptive.target().fps),
          static_cast<unsigned>(adaptive.target().width),
          static_cast<unsigned>(capture_display_id));
      std::fflush(stdout);
      video_live_last_us = live_now_us;
      video_live_last_frames = video_tx_frames;
      video_live_last_bytes = video_tx_bytes;
    }
    if (packet.keyframe) {
      ++video_tx_keyframes;
      last_idr_us = last_tx_us;
      // 关键帧字节数单独打一行：弱网下"关键帧多大"是判断这条链路能不能出画的第一手数字
      // （2026-11-30 的现场是 1080p/169 KB 对 24 KB/s 的链路）。GOP 60 帧，一行/2 秒，不吵。
      std::printf("video_keyframe frame_id=%u bytes=%u\n", packet.frame_id,
                  static_cast<unsigned>(packet.size));
      // GOP 实测（Captain 2026-12-01）：CodecAPI 的 SetValue + GetValue 都回成功**也不代表生效**
      // —— 实测三个档位都回"已验证"，而真正的间距是 30 帧。判据只能是实测间距，且要等
      // 三颗之后再判（前两颗是设置生效前的旧间距）。
      // 现场还发现一条机制：MF 把 GOP 解释成**整秒**（60 帧@30fps=2s 生效；40→1.33s 被抹成 1s；
      // 25→0.83s 也被抹成 1s），所以 "40/25 帧" 的档位在 30fps 下实际都是 30 帧。
      if (have_last_keyframe_id) {
        const std::uint32_t spacing = packet.frame_id - last_keyframe_id;
        ++keyframe_spacing_samples;
        if (keyframe_spacing_samples <= 3) {
          std::printf("keyframe_spacing measured=%u expected=%u samples=%u\n",
                      static_cast<unsigned>(spacing),
                      static_cast<unsigned>(encoder_config.keyframe_interval),
                      static_cast<unsigned>(keyframe_spacing_samples));
          std::fflush(stdout);
        }
        if (keyframe_spacing_samples == 3 && !gop_api_judged) {
          gop_api_judged = true;
          const std::uint32_t expected =
              static_cast<std::uint32_t>(encoder_config.keyframe_interval);
          const bool effective = spacing + 2u >= expected && spacing <= expected + 2u;
          std::printf("gop_api=%s expected=%u measured=%u granularity_note=whole_seconds\n",
                      effective ? "effective" : "ignored", static_cast<unsigned>(expected),
                      static_cast<unsigned>(spacing));
          std::fflush(stdout);
        }
      }
      last_keyframe_id = packet.frame_id;
      have_last_keyframe_id = true;
      std::fflush(stdout);

      // IDR 的账记在**这里**，不是记在"请求"处（2026-12-03，审查 6.3）：请求只是意图，
      // 而闸门的 backoff 判据问的是"距上一颗 IDR 过了多少帧"—— 那个数必须来自一颗真的
      // 发出去的 IDR。请求成功但这一帧被吞掉时，账上多一颗、画面上没有，下一次请求还会
      // 被压 30 帧，弱网下花屏时间被放大。周期性 GOP 出的 IDR 走同一条路。
      idr_tx_frame = video_tx_frames;
      // 自证：对端请求之后，编码器真的在**这一帧**给出了 IDR。
      // 只打印第一个，避免长稳日志被每 60 帧一次的常规 GOP 灌满。
      if (forced_keyframe_pending) {
        forced_keyframe_pending = false;
        std::printf("keyframe_idr frame_id=%u forced=1\n", packet.frame_id);
        std::fflush(stdout);
      }
    }
    if (config.video_frames > 0 && video_tx_frames >= config.video_frames) {
      video_done = true;
      print_stats_();
    }
  }
}

void HostVideoPipeline::NoteStall(std::uint64_t now_us) {
  // 静止跳帧是**产品行为**，不是停滞：链路好好的，只是画面真的没变。
  // 不排除掉它，用户开着一屏静止文档时日志会每 2 秒刷一条 video_stall，把真故障埋掉。
  // 连黑同理但不是同一个理由：它已经有自己那一行（capture_black skipped，每 5 秒一次，
  // 带连黑帧数与静默毫秒），再叠一条 video_stall 只是把同一件事说两遍；而锁屏/关显示器
  // 这种**合法**的黑会因此每 2 秒刷一条，反而埋掉真故障。
  if (!config.video || video_done || capture_idle || static_active || capture_black_active) {
    return;
  }
  const std::uint64_t reference = last_tx_us != 0 ? last_tx_us : next_frame_us;
  if (now_us <= reference || now_us - reference < 1000000ull) {
    return;
  }
  if (stall_reported_us != 0 && now_us - stall_reported_us < 2000000ull) {
    return;
  }
  stall_reported_us = now_us;
  gap_pending = true;
  std::printf(
      "video_stall silent_ms=%llu level=%s encoder=%s capture_faults=%u encoder_faults=%u\n",
      static_cast<unsigned long long>((now_us - reference) / 1000ull),
      capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
      video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                       : "none",
      static_cast<unsigned>(capture_backoff.faults()),
      static_cast<unsigned>(encoder_backoff.faults()));
  std::fflush(stdout);
}

Status HostVideoPipeline::RequestIdrGated(const std::string& reason, std::uint32_t frame_id, bool bypass_gate, bool peer_needs_reference) {
  if (video_encoder.encoder == nullptr) {
    return Status::NotSupported;
  }
  const std::uint64_t gate_now_us = clock.NowUs();
  const std::uint64_t frames_since_idr = video_tx_frames - idr_tx_frame;
  // 判据本身是纯函数（NYCD-150）：静止桌面上「30 帧内又出问题」恒成立，旧的内联版本
  // 因此把对端的恢复请求**永久**压掉。输入全部是本进程已有的事实，没有为它新造指标；
  // 为什么改成"以对端自报的进展为证据"、老客户端为什么不退避 —— 见 idr_gate.hpp 头注释。
  media::IdrRequestInput idr_in;
  idr_in.bypass_gate = bypass_gate;
  idr_in.now_us = gate_now_us;
  idr_in.last_on_demand_us = last_on_demand_idr_us;
  idr_in.frames_since_idr = frames_since_idr;
  idr_in.tx_frames = video_tx_frames;
  idr_in.peer_feedback_seen = feedback_samples_received > 0;
  idr_in.peer_recv_frames = peer_recv_frames_total;
  idr_in.peer_recv_at_last_idr = peer_recv_at_last_idr;
  idr_in.peer_needs_reference = peer_needs_reference;
  const media::IdrVerdict verdict = media::DecideIdrRequest(idr_in);
  if (verdict != media::IdrVerdict::Allow) {
    ++keyframe_suppressed;
    const char* why = (verdict == media::IdrVerdict::Merge) ? "rate" : "backoff";
    if (gate_now_us >= suppressed_report_us + 1000000ull) {
      suppressed_report_us = gate_now_us;
      std::printf("keyframe_suppressed reason=%s total=%llu frames_since_idr=%llu reason_str=%s\n",
                  why, static_cast<unsigned long long>(keyframe_suppressed),
                  static_cast<unsigned long long>(frames_since_idr), reason.c_str());
      std::fflush(stdout);
    }
    return Status::Busy;
  }
  // 只记"请求时刻"（闸门的 500ms 合并窗口用它），不记"出过 IDR 的帧号"——
  // 后者只属于 drain_encoded 里真正产出一颗 IDR 的那一处。
  last_on_demand_idr_us = gate_now_us;
  peer_recv_at_last_idr = peer_recv_frames_total;
  if (forced_keyframe_pending) {
    // 上一颗请求到现在还没兑现就又来了一个：那一颗是"请求了但没产出"，单独记账。
    ++idr_requests_unfulfilled;
  }
  const Status forced = video_encoder.encoder->RequestKeyframe();
  std::printf("keyframe_force reason=%s frame_id=%u encoder=%s\n", reason.c_str(), frame_id,
              IsOk(forced) ? "ok" : StatusName(forced));
  std::fflush(stdout);
  if (!IsOk(forced)) {
    return forced;
  }
  ++keyframe_forces;
  forced_keyframe_pending = true;
  return Status::Ok;
}

void HostVideoPipeline::Pump() {
  ++pump_video_calls;
  if (video_done) {
    return;
  }
  const std::uint64_t now_us = clock.NowUs();
  if (video_started_us == 0) {
    video_started_us = now_us;
  }
  // --duration-ms：按**时长**收工。帧数（--frames）在静止跳帧生效之后由内容决定，
  // 想量一段固定窗口（例如「静止 60 秒发多少字节」）只能用时长卡。
  if (config.video_duration_ms > 0 &&
      now_us - video_started_us >= static_cast<std::uint64_t>(config.video_duration_ms) * 1000ull) {
    video_done = true;
    print_stats_();
    return;
  }
  if (now_us < next_frame_us) {
    NoteStall(now_us);
    return;
  }
  next_frame_us += frame_interval_us;
  if (next_frame_us <= now_us) {
    next_frame_us = now_us + frame_interval_us;  // 不追帧：慢下来就按当前时刻重新起算
  }

  // 会话开头的第一拍：无条件要一颗 IDR（NYCD-152）。
  //
  // 为什么在这里而不是等对端来要：对端这时还不知道自己缺 IDR（它连解码器都刚起来，
  // 帧还没到过），而等它丢掉几帧再要就是几百毫秒到几秒的黑屏。为什么 bypass 闸门：
  // 这时 `last_on_demand_us` 还是 0，闸门本来就会放行；写成 bypass 是为了让"这一颗是
  // 会话契约的一部分"在代码里说清楚 —— 它不该被将来任何闸门判据压掉。
  if (!session_start_idr_done) {
    session_start_idr_done = true;
    if (video_encoder.encoder != nullptr) {
      (void)RequestIdrGated("first_frame_session_start", 0, /*bypass_gate=*/true);
    }
  }

  // ---- 这一拍想要什么几何：必须在 Acquire **之前**定下来（NYCD-114）----
  //
  // 为什么顺序反过来了：WGC 的帧本来就在 D3D11 表面上，只有在我们先说要什么几何时，
  // 它才能在 GPU 上裁好缩好再读回（读回 2.6MB 而不是 8.3MB，省掉 15–19ms 的 CPU
  // HALFTONE —— NYCD-113 的四段测量）。改前「取整帧 → 再拿 CPU 缩」意味着缩放这一跳
  // 永远发生在读回之后，GPU 快路没有入口。
  //
  // 输入（可视区、带宽上限）都是事件处理器写的，与这一帧的内容无关；只有「源多大」
  // 依赖帧本身，所以用上一帧的实测值（capture_source_width/height）。计划仍是**同一个
  // 纯函数**（ComputeViewportCrop / ComputeScaledSize），这里只是把调用点提前，
  // 不是另写一份决策。
  media::CropPlan plan{};
  protocol::ViewportReason plan_reason = protocol::ViewportReason::Normal;
  bool have_plan = false;
  // 目标几何（region + 输出尺寸）。want_resample=false = 整帧原尺寸，不需要任何重采样。
  media::FrameGeometry wanted{};
  bool want_resample = false;
  const auto plan_for = [&](std::uint32_t src_width, std::uint32_t src_height) {
    have_plan = false;
    want_resample = false;
    wanted = media::FrameGeometry{};
    plan = media::CropPlan{};
    plan_reason = protocol::ViewportReason::Normal;
    if (src_width == 0 || src_height == 0) {
      return;
    }
    if (viewport_received) {
      const media::CropRequest request{src_width,
                                       src_height,
                                       viewport_rect,
                                       viewport_device_width,
                                       viewport_device_height,
                                       viewport_client_scale,
                                       active_scale.max_width};
      have_plan = media::ComputeViewportCrop(request, &plan, &plan_reason);
    }
    if (have_plan) {
      wanted.region = media::SourceRegion{plan.source_x, plan.source_y, plan.source_width,
                                          plan.source_height};
      wanted.out_width = plan.out_width;
      wanted.out_height = plan.out_height;
    } else if (active_scale.requested()) {
      std::uint32_t target_width = 0;
      std::uint32_t target_height = 0;
      if (media::ComputeScaledSize(src_width, src_height, active_scale, &target_width, &target_height)) {
        wanted.region = media::SourceRegion::Full(src_width, src_height);
        wanted.out_width = target_width;
        wanted.out_height = target_height;
      }
    }
    // 与改前的 needs_resample 同一判据：整帧 + 输出等于源尺寸 = 这一跳可以整段跳过。
    want_resample = !scale_disabled && wanted.region.width != 0 &&
                    (!wanted.region.IsFull(src_width, src_height) ||
                     wanted.out_width != wanted.region.width || wanted.out_height != wanted.region.height);
  };
  plan_for(capture_source_width, capture_source_height);

  const std::uint8_t* pixels = nullptr;
  std::uint32_t stride = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool from_capture = false;
  bool from_stimulus = false;
  bool capture_delivered = false;  // 这一帧就是目标几何（捕获后端在 GPU 上做完的）
  media::FrameBuffer frame{};
  if (capture != nullptr && config.stimulus_frames.empty() && stimulus.empty() && geometry_supported) {
    // 只在**想要的东西变了**时发请求：既有裁剪又缩放的稳态（30fps）不该每帧问一次。
    const bool identity_now = !want_resample;
    const bool same_as_applied =
        capture_geometry_applied.region.x == wanted.region.x &&
        capture_geometry_applied.region.y == wanted.region.y &&
        capture_geometry_applied.region.width == wanted.region.width &&
        capture_geometry_applied.region.height == wanted.region.height &&
        capture_geometry_applied.out_width == wanted.out_width &&
        capture_geometry_applied.out_height == wanted.out_height;
    if (!same_as_applied) {
      const Status requested = capture->SetFrameGeometry(wanted);
      if (IsOk(requested)) {
        capture_geometry_applied = wanted;
        if (!identity_now) {
          std::printf("capture_geometry_request region=%ux%u+%u+%u dst=%ux%u\n",
                      static_cast<unsigned>(wanted.region.width),
                      static_cast<unsigned>(wanted.region.height),
                      static_cast<unsigned>(wanted.region.x),
                      static_cast<unsigned>(wanted.region.y),
                      static_cast<unsigned>(wanted.out_width),
                      static_cast<unsigned>(wanted.out_height));
          std::fflush(stdout);
        }
      } else if (requested == Status::NotSupported) {
        // 后端明确说做不到：之后不再问，回到「整帧读回 + CPU 缩放」的老路径。
        geometry_supported = false;
        std::printf("capture_geometry_request available=0 level=%s\n",
                    capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
        std::fflush(stdout);
      }
    }
  }
  if (!config.stimulus_frames.empty()) {
    // 序列激励：按会话时间取帧，循环播放。索引由时间决定，跳帧策略不会改变内容进度。
    const std::uint64_t interval_ms =
        config.stimulus_frame_interval_ms == 0 ? 33u : config.stimulus_frame_interval_ms;
    const std::size_t index = static_cast<std::size_t>((now_us / 1000ull) / interval_ms) %
                              config.stimulus_frames.size();
    from_stimulus = true;
    pixels = config.stimulus_frames[index].data();
    width = static_cast<std::uint32_t>(config.stimulus_frame_width);
    height = static_cast<std::uint32_t>(config.stimulus_frame_height);
    stride = width * 4u;
  } else if (!stimulus.empty()) {
    from_stimulus = true;
    pixels = stimulus.data();
    width = static_cast<std::uint32_t>(source_width);
    height = static_cast<std::uint32_t>(source_height);
    stride = width * 4u;
  } else if (capture != nullptr) {
    const Status acquired = capture->Acquire(&frame);
    if (IsOk(acquired) && frame.data != nullptr && frame.width > 0 && frame.height > 0) {
      if (capture_failing) {
        capture_failing = false;
        std::fprintf(stderr, "host: 捕获已恢复\n");
      }
      // 取到帧本身就是「捕获通道健康」的证据：退避清零，下次故障重新从最短窗口起。
      capture_backoff.NoteHealthy();
      capture_idle = false;
      pixels = frame.data;
      stride = frame.stride;
      width = frame.width;
      height = frame.height;
      from_capture = true;
    } else if (acquired == Status::Timeout) {
      // 桌面静止：这一拍没有新帧，不是故障（DXGI/WGC 的 NoFrame 语义），也不算 stall。
      capture_idle = true;
      // 但**静止不等于不用发**：主控端要一颗 IDR 才能起画面，而关键帧只能挂在帧上。
      // 静止超过 2 秒就把最后一帧重新提交一次（同一张图，编码器出的是极小的 P 帧），
      // 并强制要一颗 IDR —— 新连上的 peer 靠它出画面。
      const std::uint64_t idle_now_us = clock.NowUs();
      const std::uint64_t since_tx_us = last_tx_us == 0 ? idle_now_us : idle_now_us - last_tx_us;
      if (!last_frame_copy.empty() && since_tx_us >= 2000000ull) {
        pixels = last_frame_copy.data();
        width = last_frame_width;
        height = last_frame_height;
        stride = last_frame_stride;
        from_capture = false;
        capture_idle = false;
        forced_keyframe_pending = true;
      }
    } else {
      if (lock_capture_active) {
        // 助手退出/共享段失效：这条源没有「重连同一条」的语义（它绑着一次 SYSTEM 投放），
        // 收掉共享、换回普通采集。锁屏仍在时普通采集是黑的，但下一个锁状态拍会重新起。
        // 这一条只补取证，不改判据：`helper_gone`（助手已退出）与其它硬错误在这里
        // 走同一条出口，而 2026-12-21 两轮现场都卡在「宿主 share=lost ↔ 助手宿主要求
        // 停止」谁先谁后上 —— 那一层由 `stop_requested` 那一行 + 助手日志的毫秒
        // 时间戳来定，不靠猜。
        std::printf("lock_screen share=lost reason=%s\n", StatusName(acquired));
        std::fflush(stdout);
        stop_lock_share_("capture_fault", false);
        return;
      }
      // 硬错误（IoError/Internal/NotFound）：后端的接口契约是「必须重新 Init」。
      // 只在进入故障时打一行：锁屏/UAC 安全桌面会让 GDI 连续失败几十次，
      // 逐帧打印会灌满 30min 长稳的 stderr，也会掩盖真正的首因。
      if (!capture_failing) {
        capture_failing = true;
        std::fprintf(stderr, "host: 捕获失败（%s），视频降级\n", StatusName(acquired));
        capture_degraded = true;
        std::printf("capture_fault reason=%s level=%s\n", StatusName(acquired),
                    capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
        std::fflush(stdout);
        if (acquired == Status::Busy) {
          // 采集调用**超时**（后端把无限等待改成了有界等待，见 StagingReader::CopyOut）：
          // 这不是"这一拍没帧"，是那一级后端卡住了。降档，不在同一级重试 —— 理由见
          // fallback_capture 的注释。只在**进入**故障的这一拍降一次：每帧都试一遍只会
          // 把日志灌满，而"已经降到最后一档还卡"这件事由上面的 capture_fault 说清楚了。
          (void)FallbackCapture("acquire_timeout");
        }
      }
      if (capture_backoff.NoteFault()) {
        // 同一级重建了几次还是没有画面：这一级在**这一次桌面切换之后**已经不成立了
        // （NYCD-322 的 DXGI ACCESS_LOST）。按阶梯从头再探；重探也起不来才回到同级重建。
        if (CaptureReselectDue(CaptureReselectPolicy{}, capture_backoff.attempts()) &&
            IsOk(ReselectCapture(StatusName(acquired)))) {
          // 重探自己打 capture_reselect，这里不再补一行。
        } else {
          ReinitCapture(StatusName(acquired));
        }
      }
    }
  }
  if (pixels == nullptr || width == 0 || height == 0) {
    NoteStall(clock.NowUs());
    return;
  }
  // ---- 判黑：这一帧到底有没有内容（NYCD-133）----
  //
  // 必须在**静止判定之前**判，理由见上面那组变量的注释。为什么放在会话层而不是只在引擎里：
  // 产品的视频路是 `capture->Acquire` 直接取帧（引擎只贡献 capture 后端），所以
  // LinuxMediaEngine::PumpFrame 里那份判黑在产品里一次都没被调用过；而这里拿到的是
  // 采集/激励给出的**源帧**，两个平台、两种来源走的是同一条路。
  // 判源帧而不是缩放过的那张：缩放（含裁剪）不会凭空造出内容，空的缩完还是空的；
  // 而静止判据必须看真正要发出去的那张图，两者的取材点不同是刻意的。
  //
  // 宽高超过 65535 的帧跳过判定（判据接口是 uint16，截断会把一张大图判成"上半截不黑"）：
  // 那种几何本来就过不了编码器。
  FrameVerdict frame_verdict = FrameVerdict::Content;
  if (width <= 65535u && height <= 65535u) {
    const std::size_t pixel_bytes =
        from_capture ? frame.size : static_cast<std::size_t>(stride) * height;
    frame_verdict = black_detector.Inspect(ByteSpan{pixels, pixel_bytes},
                                           static_cast<std::uint16_t>(width),
                                           static_cast<std::uint16_t>(height), stride,
                                           from_capture ? frame.format : PixelFmt::BGRA8);
  }
  // ---- 「对端没有画面」的三档，共用一本账（NYCD-148）----
  //
  // 改前只有 UniformBlack 一档进账，于是另外两种「远端看到的是一片黑」在日志里根本不存在：
  //   * NoData / BlankSurface —— 这块缓冲不合法（短缓冲、宽高为零），比全黑更严重；
  //   * 平均 luma 低于 kUnreadableLumaMean —— 非黑占比被一条亮带/一个烘焙光标顶过 2% 判据，
  //     UniformBlack 判不出来，可远端看到的就是黑屏（现场 `capture_black frames=0` 与
  //     `video_static skipped=1368` 并存的成因之一）。
  //
  // 为什么三档共用同一个连黑计数与阈值：在对端看来它们是同一件事（没有画面），带宽处置也
  // 相同（都不值得重复编码同一张图）；分开计数只会让每档各自再发明一遍阈值。
  const bool black_frame = frame_verdict == FrameVerdict::UniformBlack;
  const bool unusable_frame = frame_verdict == FrameVerdict::NoData ||
                              frame_verdict == FrameVerdict::BlankSurface;
  const float frame_luma_mean = black_detector.stats().last_luma_mean;
  const float frame_non_black = black_detector.stats().last_non_black_ratio;
  const bool dark_frame = !black_frame && !unusable_frame && frame_luma_mean <= kUnreadableLumaMean;
  const bool unreadable_frame = black_frame || unusable_frame || dark_frame;
  if (unusable_frame) {
    ++capture_unusable_frames;
  }
  if (unreadable_frame) {
    ++capture_black_frames;
    if (capture_black_streak != 0xFFFFFFFFu) {
      ++capture_black_streak;
    }
    const std::uint64_t black_now_us = clock.NowUs();
    if (!capture_black_active) {
      // 进黑是**事件**（与 video_static enter 同一理由）：事后要能回答「这几秒宿主在发什么」。
      // verdict / luma_mean / non_black 必须同现：只说「黑」的日志分不出「真全黑」与
      // 「暗到看不清」，而两者的下一步处置（等锁屏解开 vs 换捕获后端）正好相反。
      capture_black_active = true;
      capture_black_since_us = black_now_us;
      capture_black_report_us = black_now_us;
      std::printf(
          "capture_black enter streak=1 frames=%llu level=%s verdict=%s luma_mean=%.1f "
          "non_black=%.4f\n",
          static_cast<unsigned long long>(capture_black_frames),
          capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
          FrameVerdictName(frame_verdict), static_cast<double>(frame_luma_mean),
          static_cast<double>(frame_non_black));
      std::fflush(stdout);
    }
    if (capture_black_streak == black_frames_to_degrade) {
      // 恰好跨过阈值：只报一次。这里改的是**健康指标本身** —— 改前那一栏从不改变，
      // 于是「黑了却报健康」根本无从观察。
      ++capture_black_degradations;
      capture_degraded = true;
      std::printf(
          "capture_black degraded=1 black_frames=%llu streak=%u threshold=%u level=%s verdict=%s "
          "luma_mean=%.1f non_black=%.4f\n",
          static_cast<unsigned long long>(capture_black_frames),
          static_cast<unsigned>(capture_black_streak),
          static_cast<unsigned>(black_frames_to_degrade),
          capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
          FrameVerdictName(frame_verdict), static_cast<double>(frame_luma_mean),
          static_cast<double>(frame_non_black));
      // host_state 是脚本读 capture_degraded 的唯一出口，而它只在启动时打过一次 ——
      // 那一刻还没有任何帧。所以降级必须在这里补一行（同一格式；「取最后一行」才是对的读法，
      // 「取第一行」正是改前假健康的读法）。
      std::printf(
          "host_state capture_level=%s capture_degraded=1 encoder=%s reason=black_frames\n",
          capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
          video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                           : "none");
      std::fflush(stdout);
      // **阶梯往下走**（NYCD-148）。改前这里只「报」不「切」：连黑到阈值只把
      // capture_degraded 置 1，捕获后端一动不动 —— 「这一级交出来的画面不可用」在日志里
      // 喊了，产品却继续用同一级失败。现场 GDI 能出画面（capture_level=gdi 供货正常），
      // 所以降一档是**当场就能恢复**的那条路；不降就只能等下一次会话。
      //
      // 换级会重建后端（buffer 会被 Shutdown 释放），所以这一帧立刻作废、直接返回：
      // 继续用 pixels 是悬垂指针。`--capture X` 显式指定时不换级（用户要看的就是这一级），
      // 那一侧由 fallback_capture 自己如实打 to=none forced=1。
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      const bool switched = FallbackCapture("black_frames");
      if (switched) {
        capture_black_streak = 0;  // 换了一级就重新计数：新一级还黑才继续往下走
      }
      return;
    }
    if (unusable_frame) {
      // 缓冲不合法：绝不送进编码器（它会按 stride×height 读一整帧，短缓冲那一下是越界读），
      // 记账后跳过这一拍。
      std::printf("capture_unusable frames=%llu verdict=%s size=%llu stride=%u\n",
                  static_cast<unsigned long long>(capture_unusable_frames),
                  FrameVerdictName(frame_verdict),
                  static_cast<unsigned long long>(from_capture ? frame.size : 0ull),
                  static_cast<unsigned>(stride));
      std::fflush(stdout);
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      NoteStall(clock.NowUs());
      return;
    }
  } else if (frame_verdict == FrameVerdict::Content && capture_black_streak != 0) {
    // 画面回来了：清连黑计数、解除「正在黑」标记（恢复路径必须能自愈）。
    // capture_degraded 是**本会话出现过降级**的口径（与捕获级别降级同一个语义），不回落；
    // 瞬时状态由这一行说清。
    std::printf("capture_black leave black_frames=%llu streak=%u after_ms=%llu\n",
                static_cast<unsigned long long>(capture_black_frames),
                static_cast<unsigned>(capture_black_streak),
                static_cast<unsigned long long>((clock.NowUs() - capture_black_since_us) / 1000ull));
    std::fflush(stdout);
    capture_black_streak = 0;
    capture_black_active = false;
  }
  // 捕获后端交出来的就是目标几何：裁剪与缩放都发生在 GPU 上，这一拍没有 CPU 缩放。
  // 判据只看帧自己的宽高 —— 后端逐帧失败时会退回整帧，那时这里自然为 false。
  capture_delivered = !from_stimulus && want_resample && wanted.out_width != 0 &&
                      width == wanted.out_width && height == wanted.out_height;
  if (!capture_delivered && (from_capture || from_stimulus) &&
      (width != capture_source_width || height != capture_source_height)) {
    // 源的几何变了（换分辨率 / 换屏 / 第一次拿到帧 / 激励图首次上屏）：上一份请求按旧源尺寸
    // 算的，作废；用这一帧的实测尺寸重算这一拍的计划（这一帧是整帧，所以照常走 CPU 缩放）。
    // 激励路径（--stimulus-bmp，不建 MediaEngine）也走这里：它的「源」就是那张图。
    capture_source_width = width;
    capture_source_height = height;
    capture_geometry_applied = media::FrameGeometry{};
    plan_for(capture_source_width, capture_source_height);
  }
  // 采集侧计数放在静止判定**之前**：用户问的"为什么只有 4.3fps"要能区分是采集本来就慢，
  // 还是采集很勤但我们主动少发（content_skip）。
  ++capture_frames;
  // 建控制器时几何还没取到（source_width 恒 0），档位表与地板档位都是空的。第一帧到手
  // 就补上，否则"降分辨率"这一步永远不生效，而地板会按"未知宽度"算。
  if (!adaptive_width_known) {
    adaptive_width_known = true;
    adaptive.SetSourceWidth(width);
  }

  // 几何变了就得重建采集：出帧尺寸与枚举到的显示器尺寸对不上时，画面要么被裁在旧尺寸
  // 里，要么整块屏的比例都不一样了。重建后这一帧作废（它还是旧几何的内容）。
  // 几何请求生效时帧尺寸**故意**不等于显示器尺寸，拿它去比会每 5s 重建一次采集。
  // 分辨率变化不会因此漏掉：WGC 重建帧池后 region 越界会被捕获层拒绝并退回整帧，
  // 上面 `width != capture_source_width` 那一段就会重新量源几何。
  if (from_capture && !capture_delivered && !want_resample && DisplayGeometryChanged(width, height)) {
    // 几何不符是**确定事实**，不是抖动，所以不走「连续故障」阈值；但也不能每帧重建：
    // 5s 一次的节拍足够跟上换分辨率，又不会在枚举结果长期对不上时把采集拖进重建风暴。
    constexpr std::uint64_t kGeometryReinitIntervalUs = 5000000ull;
    const std::uint64_t now_geometry_us = clock.NowUs();
    (void)capture->Release(&frame);
    if (last_geometry_reinit_us == 0 ||
        now_geometry_us - last_geometry_reinit_us >= kGeometryReinitIntervalUs) {
      last_geometry_reinit_us = now_geometry_us;
      ReinitCapture("geometry");
    }
    NoteStall(now_geometry_us);
    return;
  }

  // ---- 可视区裁剪（schema_rev 22）----
  //
  // 每帧都重算计划：它是纯函数，而输入（可视区、带宽上限）两样都可能在这一拍变了。
  // 计划变化分三种，处置完全不同，所以理由要写进 ack（主控端据此决定"等带宽"还是"换手势"）：
  //   * 裁剪窗口变了（用户换了手势/换了缩放）→ 重配编码器 + **无条件**一颗 IDR；
  //   * 只有输出尺寸变了（带宽降档）→ 重配编码器，IDR 走闸门合并（adaptive 本来就要一颗）；
  //   * 与上一份逐字段相同 → 什么都不做，ack 报 Static（拖动抖动都会被合并在这里）。
  //
  // 计划只是**想发什么**（上面已经按这一拍的源几何算好）。真正发出去的是下面 crop/scale
  // 之后的那一帧，日志与 ack 只认它：没有缩放后端、或捕获后端拒绝了几何请求时，计划落不了地，
  // 此时如实说"整帧、原尺寸"。改前这里直接抄 plan，于是 --stimulus-bmp 档（不建
  // MediaEngine）与"平台没有缩放后端"两种情况双双谎报裁剪 —— 主控端按假 out_* 算宽高比，
  // 把 1920 宽的整帧塞进 2x 的可视区框里（2026-12-02，NYCD-105：真机上桌面 100px 方块
  // 变成 63 宽 × 128 高，非等比正是"整帧被拉进框"的形状）。
  const std::uint32_t frame_width = width;
  const std::uint32_t frame_height = height;
  // 「这一帧实际送进编码器的几何」：默认整帧原尺寸，就是上面那两个数原样不动。
  media::CropPlan sent{};
  sent.source_width = frame_width;
  sent.source_height = frame_height;
  sent.out_width = width;
  sent.out_height = height;
  protocol::ViewportReason sent_reason =
      have_plan ? plan_reason : protocol::ViewportReason::Geometry;
  // 计划里的裁剪/缩放是否**真的**作用在这一帧上：false 时 sent 保持整帧，ack 如实回。
  bool plan_landed = false;
  // 这一帧的 pixels 是否被缩放器换成了**另一块内存**（NYCD-150）：换了就必须在送编码器
  // 之前重新判一次黑，否则判的是源帧、发的是另一块，两者可以一黑一亮。
  bool pixels_scaled = false;

  // 降规格：放在几何校验**之后**——那一步比对的是采集源尺寸与显示器尺寸，
  // 拿缩放后的尺寸去比会永远不符，于是每秒重建一次采集。
  //
  // 有可视区计划时走**先 crop 后 scale**：只把可视区那一块重采样到原生像素，
  // 而不是"整帧缩到可视区大小再放大回去"（后者在第一次降采样时就把信息丢了，
  // 这正是改前"放大必糊"的成因）。计划是整帧且输出等于源尺寸时跳过这一跳。
  if (capture_delivered) {
    // 捕获后端已经把裁剪+缩放做完了（GPU）：这一拍没有 CPU 缩放，几何按计划如实上报。
    // 打一行只在尺寸变化时出现的日志 —— 它是「产品里走的是哪条路」的唯一证据。
    if (have_plan) {
      const media::SourceRegion region = wanted.region;
      plan_landed = true;
      sent.source_x = region.x;
      sent.source_y = region.y;
      sent.source_width = region.width;
      sent.source_height = region.height;
      // 「裁了没有」按**源**尺寸判：这里的 frame_width/height 已经是输出尺寸了。
      sent.cropped = !region.IsFull(capture_source_width, capture_source_height);
    }
    if (width != scaled_dst_width || height != scaled_dst_height ||
        capture_source_width != scaled_src_width || capture_source_height != scaled_src_height) {
      scaled_src_width = capture_source_width;
      scaled_src_height = capture_source_height;
      scaled_dst_width = width;
      scaled_dst_height = height;
      std::printf("video_scale src=%ux%u crop=%ux%u dst=%ux%u max_width=%u gpu=1 capture=%s\n",
                  static_cast<unsigned>(capture_source_width),
                  static_cast<unsigned>(capture_source_height),
                  static_cast<unsigned>(wanted.region.width),
                  static_cast<unsigned>(wanted.region.height), static_cast<unsigned>(width),
                  static_cast<unsigned>(height), static_cast<unsigned>(active_scale.max_width),
                  capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
      std::fflush(stdout);
    }
  } else if (have_plan && config.frame_scaler != nullptr) {
    const media::SourceRegion region = wanted.region;
    const bool region_is_full = region.IsFull(frame_width, frame_height);
    if (want_resample) {
      const std::uint32_t scaled_from_width = width;
      const std::uint32_t scaled_from_height = height;
      const Status scaled = config.frame_scaler->Scale(pixels, width, height, stride, region,
                                                       wanted.out_width, wanted.out_height,
                                                       &scaled_frame);
      if (IsOk(scaled) && scaled_frame.data != nullptr) {
        pixels = scaled_frame.data;
        pixels_scaled = true;
        stride = scaled_frame.stride;
        width = scaled_frame.width;
        height = scaled_frame.height;
        plan_landed = true;
        sent.source_x = region.x;
        sent.source_y = region.y;
        sent.source_width = region.width;
        sent.source_height = region.height;
        sent.cropped = !region_is_full;
        if (scaled_from_width != scaled_src_width || scaled_from_height != scaled_src_height ||
            width != scaled_dst_width || height != scaled_dst_height) {
          scaled_src_width = scaled_from_width;
          scaled_src_height = scaled_from_height;
          scaled_dst_width = width;
          scaled_dst_height = height;
          std::printf("video_scale src=%ux%u crop=%ux%u dst=%ux%u max_width=%u\n",
                      static_cast<unsigned>(scaled_from_width),
                      static_cast<unsigned>(scaled_from_height),
                      static_cast<unsigned>(region.width), static_cast<unsigned>(region.height),
                      static_cast<unsigned>(width), static_cast<unsigned>(height),
                      static_cast<unsigned>(active_scale.max_width));
          std::fflush(stdout);
        }
      } else if (!scale_failed_reported) {
        scale_failed_reported = true;
        std::fprintf(stderr, "host: 裁剪缩放失败（%s），仍按原尺寸发送\n", StatusName(scaled));
        std::printf("video_scale failed=%s\n", StatusName(scaled));
        std::fflush(stdout);
      }
    } else {
      // 计划就是"整帧原尺寸"：不重采样也是落地了（sent 已经是这份几何）。
      plan_landed = true;
    }
  } else if (active_scale.requested() && !scale_disabled) {
    const std::uint32_t target_width = wanted.out_width;
    const std::uint32_t target_height = wanted.out_height;
    if (config.frame_scaler == nullptr) {
      if (!scale_unavailable_reported) {
        scale_unavailable_reported = true;
        std::fprintf(stderr,
                     "host: 本平台没有缩放后端（--max-width/--scale 不生效），仍按 %ux%u 发送\n",
                     static_cast<unsigned>(width), static_cast<unsigned>(height));
        std::printf("video_scale available=0\n");
        std::fflush(stdout);
      }
    } else if (target_width != 0 && target_height != 0) {
      const std::uint32_t scaled_from_width = width;
      const std::uint32_t scaled_from_height = height;
      const Status scaled = config.frame_scaler->Scale(
          pixels, width, height, stride, media::SourceRegion::Full(width, height), target_width,
          target_height, &scaled_frame);
      if (IsOk(scaled) && scaled_frame.data != nullptr) {
        pixels = scaled_frame.data;
        pixels_scaled = true;
        stride = scaled_frame.stride;
        width = scaled_frame.width;
        height = scaled_frame.height;
        // 只在尺寸变化时打一行：长稳日志里每帧一行没有信息量。
        if (scaled_from_width != scaled_src_width || scaled_from_height != scaled_src_height ||
            width != scaled_dst_width || height != scaled_dst_height) {
          scaled_src_width = scaled_from_width;
          scaled_src_height = scaled_from_height;
          scaled_dst_width = width;
          scaled_dst_height = height;
          std::printf("video_scale src=%ux%u dst=%ux%u max_width=%u scale=%.2f\n",
                      static_cast<unsigned>(scaled_from_width),
                      static_cast<unsigned>(scaled_from_height), static_cast<unsigned>(width),
                      static_cast<unsigned>(height),
                      static_cast<unsigned>(active_scale.max_width), active_scale.factor);
          std::fflush(stdout);
        }
      } else if (!scale_failed_reported) {
        scale_failed_reported = true;
        std::fprintf(stderr, "host: 缩放失败（%s），仍按原尺寸发送\n", StatusName(scaled));
        std::printf("video_scale failed=%s\n", StatusName(scaled));
        std::fflush(stdout);
      }
    }
  }
  // ---- 判黑必须也落在**这一帧真的要送出去的那块 buffer** 上（NYCD-150）----
  //
  // 上面那次判黑看的是**源帧**。CPU 缩放会把 pixels 换成 scaled_frame —— 两块不同的内存。
  // 缩放器交出一块尺寸正确、内容全 0 的缓冲时（未初始化的目标 buffer / HALFTONE 的目标 DC
  // 没配好 / GPU 读回失败后填零），源帧有内容，于是 `capture_black frames=0`、
  // `capture_degraded=0`、`video_static` 一切照常，而对端拿到的是纯黑。
  // 这就是现场「三层指标全绿而画面全黑」的机制：判据与被判的对象不是同一块内存。
  //
  // GPU 快路（capture_delivered）不走这里：那条路上 width/height 就是 frame 的实测值，
  // pixels 仍是 frame.data，判过的就是发出去的（同一个指针，同一帧）。
  if (pixels_scaled && width <= 65535u && height <= 65535u && scaled_frame.data != nullptr) {
    const FrameVerdict sent_verdict = black_detector.Inspect(
        ByteSpan{pixels, scaled_frame.size}, static_cast<std::uint16_t>(width),
        static_cast<std::uint16_t>(height), stride, PixelFmt::BGRA8);
    const float sent_luma = black_detector.stats().last_luma_mean;
    const bool sent_unreadable = sent_verdict != FrameVerdict::Content ||
                                 sent_luma <= kUnreadableLumaMean;
    if (sent_unreadable) {
      ++capture_scale_black;
      capture_degraded = true;
      const std::uint64_t scale_black_us = clock.NowUs();
      if (scale_black_report_us == 0 || scale_black_us - scale_black_report_us >= 5000000ull) {
        scale_black_report_us = scale_black_us;
        std::printf(
            "capture_scale_black frames=%llu src_luma=%.1f sent_luma=%.1f sent=%ux%u "
            "verdict=%s level=%s\n",
            static_cast<unsigned long long>(capture_scale_black),
            static_cast<double>(frame_luma_mean), static_cast<double>(sent_luma),
            static_cast<unsigned>(width), static_cast<unsigned>(height),
            FrameVerdictName(sent_verdict),
            capture != nullptr ? CaptureLevelLabel(capture->level()) : "none");
        std::printf("host_state capture_level=%s capture_degraded=1 encoder=%s reason=scale_black\n",
                    capture != nullptr ? CaptureLevelLabel(capture->level()) : "none",
                    video_encoder.encoder != nullptr
                        ? media::EncoderKindName(video_encoder.encoder->kind())
                        : "none");
        std::fflush(stdout);
      }
      // 自愈：不再用这一跳。黑的是缩放器的输出，源帧是好的 —— 继续缩只会每帧丢一张黑图，
      // 而换捕获后端解决不了（GDI 也走同一个 CPU 缩放器）。退回原尺寸发整帧，
      // 代价是带宽，收益是画面回来；下一帧会重算 plan，ack 如实说 Geometry。
      if (!scale_disabled) {
        scale_disabled = true;
        std::fprintf(stderr,
                     "host: 缩放后端交出全黑帧（源 luma=%.1f，输出 luma=%.1f），本次会话不再缩放\n",
                     static_cast<double>(frame_luma_mean), static_cast<double>(sent_luma));
        std::printf("video_scale disabled=1 reason=black_output\n");
        std::fflush(stdout);
      }
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      NoteStall(clock.NowUs());
      return;
    }
  }
  // 到这里 width/height 就是编码器马上要吃的那一帧的尺寸 —— ack 的输出尺寸只能来自它。
  sent.out_width = width;
  sent.out_height = height;
  if (have_plan && !plan_landed) {
    // 计划没落地（没有缩放后端 / 缩放失败）：这不是"裁剪生效了"，理由必须是"拒绝了这次裁剪"。
    sent_reason = protocol::ViewportReason::Geometry;
    if (!viewport_crop_unavailable_reported) {
      viewport_crop_unavailable_reported = true;
      std::fprintf(stderr,
                   "host: 可视区裁剪不生效（本平台没有缩放后端），仍按 %ux%u 发整帧\n",
                   static_cast<unsigned>(frame_width), static_cast<unsigned>(frame_height));
      std::printf("viewport_crop unavailable=1 reason=no_frame_scaler\n");
      std::fflush(stdout);
    }
  }
  // "Static" 的判据是**送出的几何**与上一份相同，不是计划相同：没有缩放后端时每一份
  // 计划都落成同一个整帧，反复上报不该被当成几何变化（那会换来一串无意义的 IDR）。
  const bool sent_changed = !have_applied_geometry || !(sent == applied_geometry);
  if (have_plan && sent_changed) {
    // **只有输出尺寸变了才需要 IDR**（见 media::PlanNeedsReconfigure 的说明）。判据用的是
    // `sent.out_*` —— 真正送进编码器那一帧的尺寸，不是计划：计划落不了地时它等于整帧，
    // 那种情况本来就没有编码器重配，也就没有理由要 IDR。
    // 平移（缩放倍数不变）时裁剪窗口变了、输出尺寸不变：编码器与解码器的参考帧一个字节
    // 都没改，P 帧照常解。旧实现在这里按「裁剪矩形变了」绕过闸门要 IDR，于是用户每拖一
    // 下画面就出一颗 1080p 的 IDR —— mf_software 上一颗几十毫秒，拖动因此一顿一顿的。
    const bool out_resized =
        !have_applied_geometry || media::PlanNeedsReconfigure(applied_geometry, sent);
    applied_geometry = sent;
    have_applied_geometry = true;
    ++viewport_applied;
    viewport_refresh_pending = true;
    const bool idr_requested =
        out_resized && IsOk(RequestIdrGated("Viewport", 0, /*bypass_gate=*/true));
    viewport_idr += idr_requested ? 1 : 0;
    std::printf(
        "viewport crop=%u,%u,%ux%u out=%ux%u scale=%.2f reason=%s seq=%u apply_ms=%llu%s"
        " idr=%s\n",
        static_cast<unsigned>(sent.source_x), static_cast<unsigned>(sent.source_y),
        static_cast<unsigned>(sent.source_width), static_cast<unsigned>(sent.source_height),
        static_cast<unsigned>(sent.out_width), static_cast<unsigned>(sent.out_height),
        viewport_client_scale, std::string(protocol::ViewportReasonName(sent_reason)).c_str(),
        viewport_seq,
        static_cast<unsigned long long>((clock.NowUs() - viewport_request_us) / 1000ull),
        plan_landed ? "" : " crop_unavailable=1", idr_requested ? "resize" : "no");
    std::fflush(stdout);
  } else if (have_plan && viewport_pending) {
    ++viewport_static;
  }
  if (viewport_pending) {
    viewport_pending = false;
    protocol::ViewportAck ack{};
    ack.seq = viewport_seq;
    // source_* 是**桌面**尺寸，不是这一帧（NYCD-151）。GPU 捕获后端交出来的已经是裁剪+
    // 缩放后的那一块，用 frame_width 会让 crop/source 恒等于整帧 —— 主控端把这一块当成
    // 整块桌面摆放，画面比例与落点一起偏，而 ack 自身看着完全自洽（2026-12-05 现场
    // `整帧 572×1080 → 572×1080`，同时 `ack桌面 572×1080 ≠ 618`）。
    const media::SourceExtent source_extent = media::AckSourceExtent(
        frame_width, frame_height, capture_source_width, capture_source_height);
    ack.source_width =
        static_cast<std::uint16_t>(source_extent.width > 65535u ? 65535u : source_extent.width);
    ack.source_height = static_cast<std::uint16_t>(source_extent.height > 65535u
                                                      ? 65535u
                                                      : source_extent.height);
    ack.crop_x = sent.source_x;
    ack.crop_y = sent.source_y;
    ack.crop_w = sent.source_width;
    ack.crop_h = sent.source_height;
    ack.out_width =
        static_cast<std::uint16_t>(sent.out_width > 65535u ? 65535u : sent.out_width);
    ack.out_height =
        static_cast<std::uint16_t>(sent.out_height > 65535u ? 65535u : sent.out_height);
    // !have_plan（源帧比可编码下限还窄）：照旧报 Geometry，输出尺寸仍是真值。
    ack.reason = have_plan && sent_changed ? sent_reason : protocol::ViewportReason::Static;
    if (!have_plan) {
      ack.reason = protocol::ViewportReason::Geometry;
    }
    // ack 由主循环发：pump_video 定义在 PeerSession 之前（`session` 那时还不存在），
    // 而这里是逐帧热路径 —— 为了发一条每秒最多几条的消息把它整体后移不值得。
    // 主循环在同一拍里紧接着调用 pump_video 之后发出，所以对端看到的时序不变。
    viewport_ack_out = ack;
    viewport_ack_pending = true;
  }

  // ---- 静止判定：没有真实变化就不编码、不发帧 ----
  //
  // 为什么在缩放之后判：判据必须作用在**真正要发出去的那张图**上。在原始分辨率上
  // 「变了」、缩完其实一模一样的情况并不少见（缩放本身就会抹平细小差异），
  // 拿原始图判就是白白多发一帧。
  //
  // 为什么首帧必须发：主控端此刻还没有任何画面。为什么对端请求的关键帧必须发：
  // 那是它解码器参考链断掉之后的唯一恢复手段，跳过它等于让画面永久定格。
  media::ChangeResult change{};
  if (config.static_skip && video_encoder.encoder != nullptr) {
    change = change_detector.Analyze(pixels, width, height, stride);
    last_change = change;
    if (change.edge_checked) {
      ++edge_recheck_frames;
      // 复核只在「格级判没变」时跑，所以这里的 changed 只可能是复核翻回来的。
      if (change.changed) {
        ++edge_changed_frames;
      }
    }
    const std::uint64_t gate_now_us = clock.NowUs();
    // 静止**不发媒体帧**（Captain 2026-12-01 第 4 条「静止心跳不再发全帧」）。
    //
    // 原来每秒补一帧"心跳"是为了让对端知道我还活着 —— 但这一帧几乎总是被编码器当成 IDR：
    // 实测 5 分钟静止桌面出了 10–11 颗，每颗 11.7 KB（1080p 合成图；真实桌面按用户实测
    // 是 60–120 KB）。在旧地板 200 kbps 下每颗就是 0.5–4.8 秒的预算 —— 这正是"画面糊 +
    // 帧率塌到 4.3"的一半。活性改由会话层承担：`session.stats` 每秒一条、TCP 自身的
    // 存活判定、主控端每秒的 video_feedback 都是双向的。媒体帧只在**画面真的变了**
    // （或对端要 IDR、或首帧）时发。
    // 对端有没有画面（NYCD-148）：判据只看接收侧的自报，不看我们自己发了多少。
    // 为什么这个位置：静止闸门是「这一帧要不要走编码器」的唯一决定点，而现场的症状正是
    // 「对端一帧都没解开」却一路走静止跳过 —— 拦在这里才能让「对端黑屏」这一次自我纠正。
    media::PeerPictureGate::Input peer_input;
    peer_input.feedback_seen = feedback_samples_received > 0;
    peer_input.recv_frames = peer_recv_frames_total;
    peer_input.tx_frames = video_tx_frames;
    peer_input.now_us = gate_now_us;
    const media::PeerPictureGate::Decision peer_decision = peer_picture.Observe(peer_input);
    if (peer_decision.force_send) {
      ++peer_norecv_reports;
      if (peer_norecv_report_us == 0 || gate_now_us - peer_norecv_report_us >= 5000000ull) {
        peer_norecv_report_us = gate_now_us;
        std::printf(
            "video_peer_norecv sent=%llu recv=0 samples=%u forced=%llu keyframe=1 "
            "encoder=%s\n",
            static_cast<unsigned long long>(video_tx_frames),
            static_cast<unsigned>(peer_decision.zero_samples),
            static_cast<unsigned long long>(peer_norecv_reports),
            video_encoder.encoder != nullptr ? media::EncoderKindName(video_encoder.encoder->kind())
                                             : "none");
        std::fflush(stdout);
      }
      if (peer_decision.force_keyframe) {
        (void)RequestIdrGated("peer_norecv", 0, /*bypass_gate=*/true);
      }
    }
    // 指针也是画面的一部分（2026-12-09 NYCD-200）：后端把光标烘焙进帧时，一次只移动光标、
    // 背景没变的帧可能落在静止判定的阈值以下（细描边被格子均值摊平、25 个采样点又没踩中）。
    // 判据不看像素、只看事实：**上次发帧之后指针被移动过**，就必须发。
    // 不烘焙光标的后端（Linux/X11、桌面壳自己叠本地光标）不受影响：那里的指针不在帧里。
    const bool pointer_needs_frame =
        media::PointerNeedsFrame(capture != nullptr && capture->cursor_baked(),
                                 pipeline.last_pointer_move_us(), last_tx_us);
    const bool must_send = change.changed || !change_detector.static_mode() ||
                           forced_keyframe_pending || video_tx_frames == 0 ||
                           viewport_refresh_pending || peer_decision.force_send ||
                           pointer_needs_frame;
    if (!must_send) {
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      // 「对端没有画面」的帧不走「静止」这条账（NYCD-133，NYCD-148 扩到三档）：它没有被编码，
      // 但**不是**「内容没变、一切正常」。改前两者共用 static_active / video_skipped_frames，
      // 一屏漆黑于是在日志里与一屏静止文档逐字相同（`video_static enter` + `skipped` 一路涨），
      // 而健康那一栏照旧是 0。带宽行为不变（仍然不重复编码一张一模一样的黑图），
      // 变的只是**说法**。三档（全黑/暗到看不清/缓冲不合法）在这里必须同口径 ——
      // 只把 UniformBlack 排除在外，正是「暗到看不清」还会掉进静止账的原因。
      if (unreadable_frame) {
        ++capture_black_skipped;
        const std::uint64_t black_skip_us = clock.NowUs();
        if (black_skip_us - capture_black_report_us >= 5000000ull) {
          // 每 5 秒一行：长稳日志里能看出「黑了多久」，又不至于每秒刷屏。
          capture_black_report_us = black_skip_us;
          std::printf("capture_black skipped=%llu streak=%u silent_ms=%llu\n",
                      static_cast<unsigned long long>(capture_black_skipped),
                      static_cast<unsigned>(capture_black_streak),
                      static_cast<unsigned long long>((black_skip_us - last_tx_us) / 1000ull));
          std::fflush(stdout);
        }
        return;
      }
      ++video_skipped_frames;
      const std::uint64_t skip_now_us = gate_now_us;
      if (!static_active) {
        // 进静止是**事件**：一行日志，事后才能回答「这 60 秒为什么一个字节没发」。
        static_active = true;
        content_static = true;
        static_enter_us = skip_now_us;
        static_report_us = skip_now_us;
        std::printf("video_static enter streak=%u cell_threshold=%u after_frames=%llu\n",
                    static_cast<unsigned>(change_detector.static_streak()),
                    static_cast<unsigned>(change_detector.config().cell_threshold),
                    static_cast<unsigned long long>(video_tx_frames));
        std::fflush(stdout);
      } else if (skip_now_us - static_report_us >= 5000000ull) {
        // 每 5 秒一行心跳：长稳日志里能看出「静止了多久」，又不至于每秒刷屏。
        static_report_us = skip_now_us;
        // luma_mean / non_black 是这两秒**实际采集到的那张图**的实测值（NYCD-148）：
        // 静止那一行原来看不出「对端手里那张图是亮的还是黑的」，于是「一屏静止的桌面」
        // 与「一片漆黑」在这条心跳上逐字相同 —— 现场正是靠这两个数才分得开。
        std::printf("video_static skipped=%llu silent_ms=%llu luma_mean=%.1f non_black=%.4f\n",
                    static_cast<unsigned long long>(video_skipped_frames),
                    static_cast<unsigned long long>((skip_now_us - last_tx_us) / 1000ull),
                    static_cast<double>(black_detector.stats().last_luma_mean),
                    static_cast<double>(black_detector.stats().last_non_black_ratio));
        std::fflush(stdout);
      }
      return;  // 既不编码也不发：这才是「不烧带宽」
    }
    // "离开静止"只在**内容真的变了**（或对端要关键帧/首帧）时发生。原来只要发了帧就清
    // static_active，而心跳每秒发一帧 —— 于是静止态每秒 enter/leave 一次：日志里刷满
    // `video_static enter/leave`，反馈门（status=static_state）也永远踩空（实测 5 分钟
    // 静止桌面里 enter/leave 各 30 次以上）。心跳只是"证明我还活着"，不是"画面变了"。
    const bool static_really_ended = change.changed || forced_keyframe_pending ||
                                     !change_detector.static_mode() || viewport_refresh_pending;
    if (static_active && static_really_ended) {
      static_active = false;
      // 「变化才恢复」的判据是**脏区有多大**，不是"有没有变化"：光标移动、插入符闪烁、
      // 托盘小动效都会让静止判定退出，而画面在用户眼里一动不动。2% 屏是分界：一块光标
      // （现场 32x16@720,448 = 0.08%）远低于它，换窗口/滚动/打字整行都在它之上。
      content_static = change.dirty_area_ratio < media::kContentStaticDirtyRatio;
      const std::uint64_t silent_ms =
          last_tx_us == 0 ? 0 : (clock.NowUs() - last_tx_us) / 1000ull;
      // 字段名按产品口径写全（dirty_*）：这行是「静止了多久 + 哪里在变」的唯一现场，
      // 事后要能拿它回答「刚才那一下是整屏在动还是一小块在动」。
      std::printf(
          "video_static leave skipped=%llu silent_ms=%llu dirty_block_count=%u "
          "dirty_area_ratio=%.4f dirty_bbox=%ux%u@%u,%u dirty_bbox_area_ratio=%.4f "
          "dirty_regions_count=%u dirty_motion_score=%.3f edge_block_count=%u\n",
          static_cast<unsigned long long>(video_skipped_frames),
          static_cast<unsigned long long>(silent_ms),
          static_cast<unsigned>(change.dirty_block_count), change.dirty_area_ratio,
          static_cast<unsigned>(change.dirty_bbox_width),
          static_cast<unsigned>(change.dirty_bbox_height),
          static_cast<unsigned>(change.dirty_bbox_x), static_cast<unsigned>(change.dirty_bbox_y),
          change.dirty_bbox_area_ratio, static_cast<unsigned>(change.dirty_regions_count),
          change.dirty_motion_score, static_cast<unsigned>(change.edge_block_count));
      std::fflush(stdout);
      if (change.dirty_bbox_full_frame) {
        // 脏块分散 → 包围盒盖住大半屏，没有信息量：明确说「这一帧走的是全画面路径」，
        // 而不是让下游拿一个 90% 屏的包围盒当局部区域用。
        ++scattered_bbox_reports;
        std::printf(
            "dirty_bbox full_frame=1 reason=scattered dirty_regions_count=%u "
            "dirty_area_ratio=%.4f dirty_bbox_area_ratio=%.4f\n",
            static_cast<unsigned>(change.dirty_regions_count), change.dirty_area_ratio,
            change.dirty_bbox_area_ratio);
        std::fflush(stdout);
      }
    }
  }

  // ---- 文字区域保护 ----
  //
  // 改的是「编码器将要看到的像素」：文字/边缘块锐化，其余块按档位平滑。
  // 为什么必须写进一份可变缓冲：激励图（--stimulus-bmp）是每帧重复使用的同一块内存，
  // 原地锐化会逐帧叠加，几十帧后画面会变成浮雕 —— 这类缺陷在只看一帧的测试里看不见。
  // ---- 文字保护：两层判据 ----
  //
  // 外层（链路）：目标码率双阈值滞回。只有弱链路上才值得动编码器输入像素。
  // 内层（内容）：文字覆盖率双阈值滞回（进入 4%、退出 1.5%，实测覆盖率见 text_mask.hpp）。
  //   单阈值会在「这一帧 4.9%、下一帧 5.1%」时逐帧开关，主控端看到字一会儿锐一会儿糊。
  // 显式给了强度（--text-protect 1|2）就跳过两层判据按固定强度跑 —— 脚本要可复现。
  bool text_detect_needed = false;
  bool text_force_apply = false;
  if (config.text_protect_auto && !config.region_filter.active()) {
    media::TextProtectEvent kbps_event = media::TextProtectEvent::None;
    const std::uint32_t now_kbps = adaptive.target().kbps;
    const bool weak_link = text_protect_gate.Update(now_kbps, &kbps_event);
    if (kbps_event != media::TextProtectEvent::None) {
      const bool hysteresis =
          kbps_event == media::TextProtectEvent::HoldOn || kbps_event == media::TextProtectEvent::HoldOff;
      std::printf("text_protect %s reason=%s kbps=%u enter=%u exit=%u\n",
                  weak_link ? "on" : "off", hysteresis ? "hysteresis" : "kbps",
                  static_cast<unsigned>(now_kbps),
                  static_cast<unsigned>(text_protect_gate.enter_kbps()),
                  static_cast<unsigned>(text_protect_gate.exit_kbps()));
      std::fflush(stdout);
    }
    text_detect_needed = weak_link;
    if (!weak_link) {
      // 离开弱链路：内层门回到「关」，下次进弱链路时重新按覆盖率决定，
      // 而不是沿用上一段弱链路里的状态。
      coverage_gate.Reset();
    }
  } else if (config.region_filter.active()) {
    text_detect_needed = true;
    text_force_apply = true;
  }

  if (text_detect_needed) {
    std::uint8_t* mutable_pixels = nullptr;
    if (from_capture) {
      mutable_pixels = frame.data;
    } else if (pixels == scaled_frame.data) {
      mutable_pixels = scaled_frame.data;
    } else if (from_stimulus) {
      // 激励图是每帧重复使用的**同一块**内存：先拷一份再改，否则锐化会逐帧叠加。
      stimulus_filtered.assign(pixels, pixels + static_cast<std::size_t>(stride) * height);
      mutable_pixels = stimulus_filtered.data();
      pixels = mutable_pixels;
    }
    if (mutable_pixels != nullptr) {
      media::DetectText(mutable_pixels, width, height, stride, config.text_mask, &text_mask);
      text_coverage_sum += text_mask.coverage();
      ++text_filter_frames;
      bool apply = text_force_apply;
      if (!text_force_apply) {
        const bool previous = coverage_gate.active();
        const bool on = coverage_gate.Update(text_mask.coverage());
        if (on != previous) {
          std::printf("text_protect %s reason=coverage ratio=%.4f enter=%.3f exit=%.3f\n",
                      on ? "on" : "off", text_mask.coverage(), coverage_gate.enter_ratio(),
                      coverage_gate.exit_ratio());
          std::fflush(stdout);
        }
        apply = on;
      }
      // 自动模式用半强度锐化：全强度会把抗锯齿边缘推成锯齿（8 Mbps 实测过冲 P99
      // 5→78，半强度 53）。平涂平滑保持启动参数 —— 它改的是静态外观，不替用户默认打开。
      active_filter.text_sharpen =
          apply ? (text_force_apply ? config.region_filter.text_sharpen : 1u) : 0u;
      active_filter.background_smooth = apply ? config.region_filter.background_smooth : 0u;
      if (active_filter.active()) {
        (void)media::ApplyRegionFilter(text_mask, active_filter, mutable_pixels, width, height,
                                      stride);
      }
    }
  }

  if (video_encoder.encoder == nullptr) {
    // 编码器已经坏了（或从没建起来）：每来一帧都算一次故障，退避窗口到了才重建。
    if (encoder_backoff.NoteFault()) {
      RebuildEncoder(width, height, "unavailable");
    }
    if (from_capture) {
      (void)capture->Release(&frame);
    }
    NoteStall(clock.NowUs());
    return;
  }

  if (width != encoder_width || height != encoder_height) {
    // 首帧几何：编码器是按估计尺寸建的（见上面的 initial_width），还没出过任何一帧，
    // 此时 Configure 是初始化而不是「改一个活动对象」，不需要换新也不需要重新要 IDR。
    if (!encoder_streamed) {
      media::EncoderConfig adjusted = encoder_config;
      adjusted.width = static_cast<std::uint16_t>(width);
      adjusted.height = static_cast<std::uint16_t>(height);
      const Status configured = video_encoder.encoder->Configure(adjusted);
      if (!IsOk(configured)) {
        std::fprintf(stderr, "host: 编码器初始化几何 %ux%u 失败（%s）\n",
                     static_cast<unsigned>(width), static_cast<unsigned>(height),
                     StatusName(configured));
        if (from_capture) {
          (void)capture->Release(&frame);
        }
        NoteStall(clock.NowUs());
        return;
      }
      encoder_config = adjusted;
      encoder_width = width;
      encoder_height = height;
    } else if (!RebuildEncoder(width, height, "resize", /*planned=*/true)) {
      // 尺寸变了：**新建**一个编码器，不在活动对象上 Configure。
      //
      // 为什么（2026-12-12 三次现场 + 本机复现）：MF 的硬件 MFT 是异步的，我们曾用
      // `MF_TRANSFORM_ASYNC_UNLOCK` 把它当同步用。`Configure` 的 FLUSH → SetOutputType
      // → START，以及 `Shutdown` 后的释放，都会和它自己的 RTWorkQ 工作线程撞上 ——
      // nvEncMFTH264x.dll 里 read/write 0xffffffffffffffff / 0x24，崩溃线程是 RTWorkQ。
      // 平台层现在直接拒绝异步 MFT（见 mf_common.hpp 的 ConfigureSyncTransform），但尺寸
      // 变化仍然只走"新建对象"这一条：不在一个已经出过帧的编码器上改媒体类型。
      if (from_capture) {
        (void)capture->Release(&frame);
      }
      NoteStall(clock.NowUs());
      return;
    }
  }
  // 先 drain 再看积压。
  DrainEncoded();
  // 最新帧优先：在途的视频已经排了超过「链路 250ms 的量」时，这一帧**直接丢**。
  //
  // ★ NYCD-129 改判据：以前看的是 `channel.stats().send_queue_messages >= 2`，而那个数在
  //   本拍被采样时**恒为 0** —— Tick 刚把整个发送缓冲同步写完并清零，紧接着才轮到 pump_video。
  //   于是"我们产出的比链路送得出去的多"这件事实从来没被记下来过，`frames_dropped_stale`
  //   永远是 0，自适应的三条降档证据全都不响（400 kbps 限速 14 秒、29 个样本、一次 `adaptive
  //   step=` 都没有）。现在视频走分级队列，积压落在视频道上，是一个任何时刻都读得到的实数。
  //
  // 判据用**时间**而不是消息条数：一条 1080p 的帧约 50 条分片，而不同分辨率/内容的帧差三倍，
  // "≥2 条"在不同帧上对应的等待时间相差一个数量级。按链路实测速率折算成毫秒，
  // 含义才与 SendQueue 的 channel_queue_budget_ms 一致（同一个字节预算在快慢链路上
  // 对应的时间差三个数量级）。速率未知（会话刚开始）时给一个大预算：宁可短暂多压一点，
  // 也不要在还不知道带宽的时候把画面全丢光。
  const std::size_t video_queued_bytes = send_queue.stats().video.queued_bytes;
  if (video_queued_bytes >= VideoBacklogLimit(feedback_link_kbps)) {
    ++frames_dropped_stale;
    if (from_capture) {
      (void)capture->Release(&frame);
    }
    return;
  }

  // 超出码率预算就不发这一帧。为什么在编码之前判：编了再丢是白花 CPU，而且帧率也不会降。
  // 为什么必须在这里判：编码器自己在不可压内容上根本不执行码控（BitrateBudget 头注释的实测）。
  if (!bitrate_budget.TryAdmit(clock.NowUs() / 1000ull, last_frame_bytes)) {
    ++frames_skipped_budget;
    if (from_capture) {
      (void)capture->Release(&frame);
    }
    // 每 30 次打一行：这是'目标码率真的在管住实际输出'的唯一直接证据，但不能刷屏。
    if (frames_skipped_budget % 30u == 1u) {
      std::printf("video_budget refused=%llu cap_kbps=%u target_kbps=%u last_frame_bytes=%u"
                  "%c",
                  static_cast<unsigned long long>(frames_skipped_budget),
                  static_cast<unsigned>(bitrate_budget.cap_kbps()),
                  static_cast<unsigned>(bitrate_budget.target_kbps()),
                  static_cast<unsigned>(last_frame_bytes), 10);
      std::fflush(stdout);
    }
    return;
  }
  const std::size_t bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
  const std::uint64_t pts_us = video_frame_index * frame_interval_us;
  // 这里**不**给光标打戳：这一帧还没发出去（限流/静态跳过都可能让它留在本地），
  // 用它的 pts 打戳会让主控端把光标一直等在一帧永远不会上屏的画面上。
  // 打戳在 drain_encoded 里「真的发出去」之后做（见 cursor_last_pts_us 的声明处）。
  cursor_frame_width = width;
  cursor_frame_height = height;
  ++video_submitted;
  const std::uint64_t encode_start_us = clock.NowUs();
  Status encoded = video_encoder.encoder->Encode(MakeSpan(pixels, bytes), stride, pts_us);
  for (int retry = 0; encoded == Status::Busy && retry < 5; ++retry) {
    DrainEncoded();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    encoded = video_encoder.encoder->Encode(MakeSpan(pixels, bytes), stride, pts_us);
  }
  // 缓存这一帧（见 last_frame_copy 的声明处）：静止时靠它重新提交。
  if (bytes > 0 && bytes <= static_cast<std::size_t>(stride) * height) {
    last_frame_copy.assign(pixels, pixels + bytes);
    last_frame_width = width;
    last_frame_height = height;
    last_frame_stride = stride;
  }
  if (from_capture) {
    (void)capture->Release(&frame);
  }
  {
    // 编码耗时按「提交到返回」记（不含后续 drain）：用户看到的延迟大头是编码+发送队列，
    // 这一项是唯一能判断"是不是编码器跟不上"的数。
    const std::uint64_t encode_us = clock.NowUs() - encode_start_us;
    const std::uint32_t encode_us32 =
        static_cast<std::uint32_t>(encode_us > 0xFFFFFFFFull ? 0xFFFFFFFFull : encode_us);
    encode_latency_us_ring.push_back(encode_us32);
    if (encode_latency_us_ring.size() > 120) {
      encode_latency_us_ring.erase(encode_latency_us_ring.begin());
    }
  }
  if (!IsOk(encoded)) {
    std::fprintf(stderr, "host: 编码失败（%s）\n", StatusName(encoded));
    // 同上：Encode 失败是「编码器这一路坏了」，不是「这条会话不该再有画面」。
    if (encoder_backoff.NoteFault()) {
      RebuildEncoder(width, height, "encode");
    }
    NoteStall(clock.NowUs());
    return;
  }
  encoder_backoff.NoteHealthy();
  encoder_streamed = true;
  // 这一帧真的编码了（并且马上要发出去）：把它的亮度格记为基线。
  // 注意顺序 —— 必须在 Encode 成功之后，否则「编码失败被跳过」的那些帧会污染基线，
  // 下次明明该发的变化会被判成没变。
  if (config.static_skip) {
    change_detector.Commit();
  }
  // 这一帧已经带上了新计划的内容：清掉「必须发一帧」的标记。放在 Encode 成功之后，
  // 编码失败/被丢帧时它仍然挂着，下一拍会重试。
  viewport_refresh_pending = false;
  ++video_frame_index;
  DrainEncoded();
  // 按**真实**字节数记账：估计值只用来判'放不放行'，账只记一次。
  bitrate_budget.Commit(clock.NowUs() / 1000ull,
                        static_cast<std::uint32_t>(frame_wire_bytes > 0xFFFFFFFFull
                                                          ? 0xFFFFFFFFull
                                                          : frame_wire_bytes));
  last_frame_bytes = static_cast<std::uint32_t>(frame_wire_bytes > 0xFFFFFFFFull
                                                     ? 0xFFFFFFFFull
                                                     : frame_wire_bytes);
  frame_wire_bytes = 0;
}

}  // namespace session
}  // namespace nycdesk
