// 宿主媒体流（摄像头 + 麦克风）：会话状态机接线、编码器生命周期、取帧/编码/发送与每秒读数。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块只依赖 config/clock/event_sink/send_queue 与
// PeerSession 的发送口，状态全部归本类所有；拆成独立 TU 之后 host_runner.cpp 只剩会话编排
// 与桌面视频。

#include "host_media_streams.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/media/audio_level.hpp"
#include "nycdesk/media/audio_timing.hpp"
#include "nycdesk/media/idr_gate.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/session/audio_wire.hpp"
#include "nycdesk/session/backpressure.hpp"
#include "nycdesk/session/camera_wire.hpp"

namespace nycdesk {
namespace session {

void HostMediaStreams::ReleaseAudioEncoder() {
    if (audio_encoder.encoder != nullptr) {
      audio_encoder.encoder->Shutdown();
      delete audio_encoder.encoder;
      audio_encoder.encoder = nullptr;
    }
  };

bool HostMediaStreams::EnsureAudioEncoder() {
    if (audio_encoder.encoder != nullptr) {
      return true;
    }
    audio_encoder_config.sample_rate = audio.sample_rate();
    audio_encoder_config.channels = audio.channels();
    audio_encoder_config.bitrate_kbps = audio.kbps();
    media::AudioEncoder* raw = nullptr;
    const Status created = media::CreateAudioEncoder(audio_encoder_config, &raw);
    if (!IsOk(created) || raw == nullptr) {
      std::printf("audio_encoder ok=0 reason=%s\n", StatusName(created));
      std::fflush(stdout);
      return false;
    }
    audio_encoder.encoder = raw;
    const std::string_view kind = raw->kind();
    std::printf("audio_encoder ok=1 sample_rate=%u channels=%u kbps=%u frame_ms=%u kind=%.*s\n",
                static_cast<unsigned>(audio.sample_rate()),
                static_cast<unsigned>(audio.channels()), static_cast<unsigned>(audio.kbps()),
                static_cast<unsigned>(raw->frame_ms()), static_cast<int>(kind.size()),
                kind.data());
    std::fflush(stdout);
    return true;
  };

void HostMediaStreams::ReleaseCameraEncoder() {
    if (camera_encoder.encoder != nullptr) {
      camera_encoder.encoder->Shutdown();
      delete camera_encoder.encoder;
      camera_encoder.encoder = nullptr;
    }
    camera_encoder_width = 0;
    camera_encoder_height = 0;
    // 请求挂在那个实例上：实例没了，"这一颗 IDR 已上路"的欠账也一并作废。
    camera_forced_keyframe_pending = false;
  };

bool HostMediaStreams::EnsureCameraEncoder(std::uint16_t width, std::uint16_t height) {
    if (camera_encoder.encoder != nullptr && camera_encoder_width == width &&
        camera_encoder_height == height) {
      return true;
    }
    ReleaseCameraEncoder();
    camera_encoder_config.width = width;
    camera_encoder_config.height = height;
    camera_encoder_config.fps = camera.effective_fps();
    camera_encoder_config.target_bitrate_kbps = camera.effective_kbps();
    camera_encoder_config.max_bitrate_kbps = camera.effective_kbps() * 3u / 2u;
    // 摄像头关键帧间隔 2 秒（15fps × 30）：间隔太短会在辅助流上烧带宽，
    // 太长则丢一帧之后花屏要等很久才恢复。
    camera_encoder_config.keyframe_interval = 30;
    media::VideoEncoder* raw = nullptr;
    const Status created = media::CreateVideoEncoder(camera_encoder_config, &raw);
    if (!IsOk(created) || raw == nullptr) {
      std::printf("camera_encoder ok=0 size=%ux%u reason=%s\n"
, static_cast<unsigned>(width),
                  static_cast<unsigned>(height), StatusName(created));
      std::fflush(stdout);
      return false;
    }
    camera_encoder.encoder = raw;
    camera_encoder_width = width;
    camera_encoder_height = height;
    std::printf("camera_encoder ok=1 size=%ux%u fps=%u kbps=%u encoder=%s\n"
,
                static_cast<unsigned>(width), static_cast<unsigned>(height),
                static_cast<unsigned>(camera.effective_fps()),
                static_cast<unsigned>(camera.effective_kbps()),
                media::EncoderKindName(camera_encoder.encoder->kind()));
    std::fflush(stdout);
    // 新编码器的第一包必须是 IDR（与桌面那条「会话开头主动要一颗」同一条理由，NYCD-152）：
    // 摄像头解码器是主控端**新建**的，手上没有参考帧，而"等下一个 GOP"最多要 2 秒 ——
    // 那 2 秒正是用户眼里的「摄像头开着、画面没有」。编码器重建（拥塞降分辨率）也走这里。
    if (IsOk(camera_encoder.encoder->RequestKeyframe())) {
      ++camera_keyframe_forces;
      camera_last_on_demand_us = clock.NowUs();
      camera_forced_keyframe_pending = true;
      std::printf("camera_keyframe_force stream=%u reason=encoder_created frame_id=0 encoder=ok\n",
                  static_cast<unsigned>(kCameraStreamId));
      std::fflush(stdout);
    }
    return true;
  };

Status HostMediaStreams::RequestCameraIdrGated(const std::string& reason, std::uint32_t frame_id,
                                            bool peer_needs_reference) {
    if (camera_encoder.encoder == nullptr) {
      std::printf("camera_keyframe_force stream=%u reason=%s frame_id=%u encoder=none\n",
                  static_cast<unsigned>(kCameraStreamId), reason.c_str(), frame_id);
      std::fflush(stdout);
      return Status::NotSupported;
    }
    media::IdrRequestInput idr_in;
    idr_in.bypass_gate = false;
    idr_in.now_us = clock.NowUs();
    idr_in.last_on_demand_us = camera_last_on_demand_us;
    idr_in.frames_since_idr =
        camera_tx_frames >= camera_idr_tx_frame ? camera_tx_frames - camera_idr_tx_frame : 0;
    idr_in.tx_frames = camera_tx_frames;
    // video_feedback 目前只报桌面那一路，摄像头这一路**没有**"对端收到几帧"的证据，
    // 判据因此落在"没有证据"那一侧（1 秒一次、不按帧数退避），理由见 idr_gate.hpp 头注释。
    idr_in.peer_feedback_seen = false;
    idr_in.peer_recv_frames = 0;
    idr_in.peer_recv_at_last_idr = 0;
    idr_in.peer_needs_reference = peer_needs_reference;
    const media::IdrVerdict verdict = media::DecideIdrRequest(idr_in);
    if (verdict != media::IdrVerdict::Allow) {
      ++camera_keyframe_suppressed;
      std::printf("camera_keyframe_suppressed stream=%u reason=%s total=%llu\n",
                  static_cast<unsigned>(kCameraStreamId),
                  verdict == media::IdrVerdict::Merge ? "rate" : "backoff",
                  static_cast<unsigned long long>(camera_keyframe_suppressed));
      std::fflush(stdout);
      return Status::Busy;
    }
    camera_last_on_demand_us = idr_in.now_us;
    const Status forced = camera_encoder.encoder->RequestKeyframe();
    std::printf("camera_keyframe_force stream=%u reason=%s frame_id=%u encoder=%s\n",
                static_cast<unsigned>(kCameraStreamId), reason.c_str(), frame_id,
                IsOk(forced) ? "ok" : StatusName(forced));
    std::fflush(stdout);
    if (!IsOk(forced)) {
      return forced;
    }
    ++camera_keyframe_forces;
    camera_forced_keyframe_pending = true;
    return Status::Ok;
  };

  // 一条 camera_state 的**唯一**出口：协议回报、日志行、可见指示三件事必须同时发生，
  // 分开写就会出现「客户端收到 denied、宿主日志里没有」这种事后无法取证的状态。
  //
  // 拆成 report / publish 两层是**必须**的，不是洁癖：camera_start/stop 的响应由 PeerSession
  // 在处理器返回后统一发出，处理器里再 publish 一次，线上就有两条一模一样的 camera_state
  // （2026-12-09 用 CLI 实测：一次 camera_start 收到两条 Streaming）。客户端的状态机是幂等的，
  // 所以它不会坏，但它让「一条状态 = 一次状态变化」这个前提失效 —— 排查时数状态条数会数错。
  // 与麦克风那一路同构（见 ReportAudioState）。
void HostMediaStreams::ReportCameraState(const protocol::CameraState& state) {
    PrintCameraStateLine(state);
    log::Event camera_event("camera.state");
    camera_event.Role("host")
        .Text("state", std::string(protocol::CameraStreamStateName(state.state)))
        .Text("camera_id", state.camera_id)
        .Text("error_code", state.error_code)
        .Count("occluded", state.occluded ? 1u : 0u);
    event_sink.Write(camera_event);
    if (state.state == protocol::CameraStreamState::Denied) {
      // 隐私审计行：未授权时的请求必须留下这一行（谁在什么时候要过摄像头）。
      std::printf("camera_denied camera_id=%s reason=%s", state.camera_id.c_str(),
                  state.error_code.c_str());
      std::fflush(stdout);
    }
    // 可见指示（CLI 形态）：GUI 壳会把同一状态画到托盘/状态栏。指示与状态同源，
    // 不允许壳自己猜一个。
    std::printf("camera_indicator state=%.*s user_visible=1\n",
                static_cast<int>(protocol::CameraStreamStateName(state.state).size()),
                protocol::CameraStreamStateName(state.state).data());
    std::fflush(stdout);
  };

  // 主动推送（不是对某条请求的响应）：记账 + 上线。
void HostMediaStreams::PublishCameraState(PeerSession& session,
                                           const protocol::CameraState& state) {
    ReportCameraState(state);
    (void)session.SendCameraState(state);
  };

  // 设备表：会话建立时推一次（未授权也推 —— allowed=false 与空表是两件事，客户端要能
  // 区分「这台机器没有摄像头」与「对方没允许」）。
void HostMediaStreams::AnnounceCameraList(PeerSession& session) {
    std::vector<media::CameraDeviceInfo> devices;
    (void)camera.ListDevices(&devices);
    protocol::CameraList list{};
    list.allowed = camera.allowed();
    for (const media::CameraDeviceInfo& device : devices) {
      protocol::CameraDevice item{};
      item.camera_id = device.camera_id;
      item.name = device.name;
      for (const media::CameraFormatInfo& format : device.formats) {
        protocol::CameraFormat entry{};
        entry.width = format.width;
        entry.height = format.height;
        entry.max_fps = format.max_fps;
        item.formats.push_back(entry);
      }
      list.cameras.push_back(std::move(item));
    }
    (void)session.SendCameraList(list);
    std::printf("camera_list allowed=%d cameras=%u\n"
, camera.allowed() ? 1 : 0,
                static_cast<unsigned>(list.cameras.size()));
    std::fflush(stdout);
  };

  // 一条 audio_state 的**唯一**出口：协议回报、日志行、可见指示三件事必须同时发生。
  // 与 PublishCameraState 同构；多做的唯一一件事是把 ASC 填进 streaming 状态 ——
  // 主控端没有 ASC 就建不起 MediaCodec（Android 的 csd-0），而会话层不持有编码器，
  // 所以只能在这个"编码器已经存在"的出口补上。
  //
  // ★ 为什么要拆成两个：audio_start/stop 的响应由 PeerSession **在处理器返回后**统一发出，
  //   而"设备消失 / 编码器建不起来 / 发送失败"这几条只有我们自己知道、必须主动发。
  //   合成一个"记账 + 发送"的 lambda 会让每个请求在线上产生两条一模一样的 audio_state
  //   （实测：客户端收到 2 条 denied，用例红）。摄像头那一路今天就是这个形状，留待
  //   合并前统一处理（不在本任务范围内改它）。
void HostMediaStreams::ReportAudioState(protocol::AudioState state) {
    PrintAudioStateLine(state);
    log::Event audio_event("audio.state");
    audio_event.Role("host")
        .Text("state", std::string(protocol::AudioStreamStateName(state.state)))
        .Text("audio_id", state.audio_id)
        .Text("error_code", state.error_code);
    event_sink.Write(audio_event);
    if (state.state == protocol::AudioStreamState::Denied) {
      // 隐私审计行：未授权时的请求必须留下这一行（谁在什么时候要过麦克风）。
      std::printf("audio_denied audio_id=%s reason=%s\n", state.audio_id.c_str(),
                  state.message.c_str());
      std::fflush(stdout);
    }
    // 可见指示：与摄像头同一条纪律 —— 用户必须能从本机看到"麦克风正在被远端使用"。
    std::printf("audio_indicator state=%.*s user_visible=1\n",
                static_cast<int>(protocol::AudioStreamStateName(state.state).size()),
                protocol::AudioStreamStateName(state.state).data());
    std::fflush(stdout);
  };

  // 主动推送（不是对某条请求的响应）：记账 + 上线。
void HostMediaStreams::PublishAudioState(PeerSession& session, protocol::AudioState state) {
    ReportAudioState(state);
    (void)session.SendAudioState(state);
  };

  // 设备表：会话建立时推一次（未授权也推 —— allowed=false 与空表是两件事，主控端要能
  // 区分「这台机器没有麦克风」与「对方没允许打开麦克风」）。
void HostMediaStreams::AnnounceAudioList(PeerSession& session) {
    std::vector<media::AudioDeviceInfo> devices;
    (void)audio.ListDevices(&devices);
    protocol::AudioList list{};
    list.allowed = audio.allowed();
    for (const media::AudioDeviceInfo& device : devices) {
      protocol::AudioDevice item{};
      item.audio_id = device.audio_id;
      item.name = device.name;
      item.is_default = device.is_default;
      // 端点类型（PR-2，NYCD-433）：主控端据此把「听麦克风」与「听扬声器」分开，
      // 也据此校验 audio_start.source 与设备类型一致。
      item.endpoint = device.endpoint == media::AudioEndpoint::Render
                          ? protocol::AudioEndpoint::Render
                          : protocol::AudioEndpoint::Capture;
      list.devices.push_back(std::move(item));
    }
    (void)session.SendAudioList(list);
    PrintAudioListLine(list);
  };

void HostMediaStreams::WireHandlers(PeerSession& session) {
  // ---- 摄像头消息接线（schema_rev 21）----
  session.SetCameraStartHandler(
      [this](const protocol::CameraStart& request, protocol::CameraState* response) {
        std::printf("camera_request camera_id=%s width=%u height=%u fps=%u kbps=%u allow=%d\n"
,
                    request.camera_id.c_str(), static_cast<unsigned>(request.width),
                    static_cast<unsigned>(request.height), static_cast<unsigned>(request.fps),
                    static_cast<unsigned>(request.kbps), config.allow_camera ? 1 : 0);
        std::fflush(stdout);
        const bool was_streaming = camera.streaming();
        const std::string previous_camera_id = camera.active_camera_id();
        *response = camera.Start(request);
        const bool idempotent_start =
            was_streaming && camera.streaming() &&
            camera.active_camera_id() == previous_camera_id &&
            (request.camera_id.empty() || request.camera_id == previous_camera_id);
        if (!idempotent_start) {
          // 每次真正起流/停流/失败都重置遮挡检测：上一场的遮挡状态不能带进新会话。
          // 幂等 camera_start（已 streaming 且同设备）保留当前遮挡状态，避免响应把
          // 覆盖层清掉、像素计数重来。合成摄像头（测试源）显式豁免，永不报遮挡。
          camera_occlusion.Reset();
          camera_occlusion_reported = false;
          camera_occlusion_hw_logged = false;
          camera_occlusion_poll_us = 0;
        }
        if (camera.streaming()) {
          if (!idempotent_start) {
            camera_occlusion.SetSynthetic(camera.active_camera_id().rfind("synthetic:", 0) == 0);
          }
          // 每次起流都重建编码器：分辨率的参考链上一段已经不存在了，复用旧实例只会
          // 让客户端先花屏一段再自愈（而且 IDR 未必紧接着出现）。
          ReleaseCameraEncoder();
          if (!EnsureCameraEncoder(camera.effective_width(), camera.effective_height())) {
            // 与音频分支对齐：编码器建不起来时不能回 Streaming —— 主控端会以为画面在出，
            // 实际只有一行 camera_encoder ok=0 和黑屏。
            (void)camera.Stop("camera encoder unavailable");
            response->state = protocol::CameraStreamState::Error;
            response->error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::CaptureFailed));
            response->message = "this build has no H.264 encoder";
          } else {
            next_camera_us = clock.NowUs();
            camera_frame_index = 0;
            camera_tx_frames = 0;
            camera_tx_bytes = 0;
            camera_tx_keyframes = 0;
            camera_congested = false;
          }
        }
        if (idempotent_start) {
          // 幂等 start 的响应必须带上当前遮挡状态，否则主控端会把覆盖层清掉。
          camera_occlusion_reported = camera_occlusion.occluded();
          response->occluded = camera_occlusion_reported;
        }
        // 只记账，不发：响应由 PeerSession 在处理器返回后统一发出（发两次 = 线上两条同样的状态）。
        ReportCameraState(*response);
      });
  session.SetCameraStopHandler(
      [this](const protocol::CameraStop& request, protocol::CameraState* response) {
        std::printf("camera_stop camera_id=%s detail=%s\n"
, request.camera_id.c_str(),
                    request.detail.c_str());
        std::fflush(stdout);
        *response = camera.Stop(request.detail);
        ReleaseCameraEncoder();
        camera_occlusion.Reset();
        camera_occlusion_reported = false;
        camera_occlusion_hw_logged = false;
        camera_occlusion_poll_us = 0;
        next_camera_us = 0;
        ReportCameraState(*response);
      });
  // ---- 麦克风消息接线（schema_rev 24）----
  session.SetAudioStartHandler(
      [this](const protocol::AudioStart& request, protocol::AudioState* response) {
        std::printf("audio_request audio_id=%s kbps=%u allow=%d source=%s\n", request.audio_id.c_str(),
                    static_cast<unsigned>(request.kbps), config.allow_audio ? 1 : 0,
                    protocol::AudioSourceName(request.source).data());
        std::fflush(stdout);
        *response = audio.Start(request);
        if (audio.streaming()) {
          // 每次起流都重建 AAC 编码器：码率/采样率是这一段会话的属性，复用上一段的实例
          // 会让客户端先收到几条与它手里的 ASC 不一致的帧。
          ReleaseAudioEncoder();
          if (!EnsureAudioEncoder()) {
            (void)audio.Stop("audio encoder unavailable");
            response->state = protocol::AudioStreamState::Error;
            response->error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::CaptureFailed));
            response->message = "this build has no AAC encoder";
          } else {
            audio_tx_frames = 0;
            audio_tx_bytes = 0;
            audio_send_failures = 0;
            audio_dropped_frames = 0;
            audio_have_first_pts = false;
            audio_agc.Reset();
            // ASC 必须随这条 streaming 状态一起到客户端（MediaCodec 的 csd-0），
            // 而发送在 PeerSession 那一侧、处理器返回之后 —— 所以在这里填好。
            if (audio_encoder.encoder != nullptr) {
              (void)audio_encoder.encoder->AudioSpecificConfig(&response->asc);
            }
          }
        }
        ReportAudioState(*response);
      });
  session.SetAudioStopHandler(
      [this](const protocol::AudioStop& request, protocol::AudioState* response) {
        std::printf("audio_stop audio_id=%s detail=%s\n", request.audio_id.c_str(),
                    request.detail.c_str());
        std::fflush(stdout);
        *response = audio.Stop(request.detail);
        ReleaseAudioEncoder();
        ReportAudioState(*response);
      });
}

  // 摄像头编码包 → 线上（stream_id=1）。发送失败按「先丢帧、再降帧率、最后降分辨率」
  // 处理，并且**只动摄像头这一路**的编码器与节奏 —— 桌面的码率/帧率不在这里被碰。
void HostMediaStreams::DrainCameraEncoded(PeerSession& session) {
    if (camera_encoder.encoder == nullptr) {
      return;
    }
    for (;;) {
      media::EncodedPacket packet{};
      const Status taken = camera_encoder.encoder->TakePacket(&packet);
      if (taken == Status::NotFound) {
        break;
      }
      if (!IsOk(taken)) {
        ReleaseCameraEncoder();
        break;
      }
      // 摄像头走自己的道（SendClass::Camera）：与桌面同一条道时，桌面那一路的积压会
      // 让摄像头的每一片都在 SendFront 上撞 Busy（实测 15 fps 下 0 帧发出）。
      media::EncodedPacket wire{};
      wire.data = packet.data;
      wire.size = packet.size;
      wire.pts_us = packet.pts_us;
      // ★ 关键帧位必须跟着帧走。2026-12-09 实测：漏掉这一行之后，摄像头每一片在线上都是
      // 「delta」，而主控端的 KeyframeGate 只从 IDR 起解 —— 帧到得整整齐齐、装配计数一路涨
      // （assembled_frames=1764），解码器却一个输出都不给，界面上是「已开、等待画面」，
      // 日志里**没有一行错误**。这条字段是「能不能出画面」的唯一开关，不是可选的元数据。
      wire.keyframe = packet.keyframe;
      const Status sent = media::SendMediaPacket(
          send_queue, transport::SendClass::Camera, protocol::MediaKind::Video, wire,
          packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
          /*display_id=*/0, kCameraStreamId, /*duration_ms=*/0);
      if (!IsOk(sent)) {
        ++camera_send_failures;
        const CameraAdjustment adjustment = camera.NoteCongestion();
        camera_congested = true;
        if (adjustment == CameraAdjustment::ResolutionChanged) {
          ReleaseCameraEncoder();
          (void)EnsureCameraEncoder(camera.effective_width(), camera.effective_height());
        } else if (camera_encoder.encoder != nullptr) {
          camera_encoder_config.fps = camera.effective_fps();
          (void)camera_encoder.encoder->Configure(camera_encoder_config);
        }
        protocol::CameraState state{};
        state.state = protocol::CameraStreamState::Streaming;
        state.camera_id = camera.active_camera_id();
        state.width = camera.effective_width();
        state.height = camera.effective_height();
        state.fps = camera.effective_fps();
        state.kbps = camera.effective_kbps();
        state.occluded = camera_occlusion_reported;
        PublishCameraState(session, state);
        const char* step = adjustment == CameraAdjustment::ResolutionChanged ? "resolution"
                           : adjustment == CameraAdjustment::FpsChanged        ? "fps"
                                                                               : "none";
        std::printf("camera_adapt step=%s reason=send_backpressure fps=%u width=%u height=%u\n",
                    step, static_cast<unsigned>(camera.effective_fps()),
                    static_cast<unsigned>(camera.effective_width()),
                    static_cast<unsigned>(camera.effective_height()));
        std::fflush(stdout);
        continue;
      }
      if (camera_congested) {
        camera_congested = false;
        if (camera.NoteRecovered() == CameraAdjustment::FpsChanged &&
            camera_encoder.encoder != nullptr) {
          camera_encoder_config.fps = camera.effective_fps();
          (void)camera_encoder.encoder->Configure(camera_encoder_config);
        }
        std::printf("camera_recover fps=%u\n", static_cast<unsigned>(camera.effective_fps()));
        std::fflush(stdout);
      }
      ++camera_tx_frames;
      camera_tx_bytes += packet.size;
      if (packet.keyframe) {
        ++camera_tx_keyframes;
        // 与桌面那条同一口径：账记在**真的交出去**的那一帧上（请求只是意图）。
        camera_idr_tx_frame = camera_tx_frames;
        if (camera_forced_keyframe_pending) {
          camera_forced_keyframe_pending = false;
          std::printf("camera_keyframe_idr stream=%u frame_id=%u forced=1\n",
                      static_cast<unsigned>(kCameraStreamId), packet.frame_id);
          std::fflush(stdout);
        }
      }
    }
  };

// 摄像头遮挡检测（schema_rev 37，NYCD-446）：每拍喂帧（像素回退）+ 250ms 轮询硬件信号；
// 只有遮挡状态真的变化时才发一条 state=Streaming 的 camera_state（与起流响应同一条通道）。
// 为什么不在起流响应里等第一帧：起流响应必须立刻回，遮挡结论要等硬件回调/连续 N 帧。
void HostMediaStreams::UpdateCameraOcclusion(PeerSession& session,
                                             const media::FrameBuffer* frame) {
  if (!camera.streaming()) {
    return;
  }
  if (frame != nullptr) {
    camera_occlusion.NoteFrame(*frame);
  }
  const std::uint64_t now_us = clock.NowUs();
  if (camera_occlusion_poll_us == 0 || now_us >= camera_occlusion_poll_us) {
    camera_occlusion_poll_us = now_us + 250000ull;
    bool hardware_occluded = false;
    const bool hardware_available = camera.HardwareOcclusion(&hardware_occluded);
    camera_occlusion.NoteHardware(hardware_available, hardware_occluded);
    if (!camera_occlusion_hw_logged) {
      camera_occlusion_hw_logged = true;
      std::printf("camera_occlusion_signal available=%d\n", hardware_available ? 1 : 0);
      std::fflush(stdout);
    }
  }
  const bool occluded = camera_occlusion.occluded();
  if (occluded == camera_occlusion_reported) {
    return;
  }
  camera_occlusion_reported = occluded;
  protocol::CameraState state{};
  state.state = protocol::CameraStreamState::Streaming;
  state.camera_id = camera.active_camera_id();
  state.width = camera.effective_width();
  state.height = camera.effective_height();
  state.fps = camera.effective_fps();
  state.kbps = camera.effective_kbps();
  state.occluded = occluded;
  PublishCameraState(session, state);
  const char* source = camera_occlusion.hardware_occluded() ? "hardware" : "pixel";
  std::printf("camera_occlusion occluded=%d source=%s mean=%.2f sd=%.2f frames=%d\n",
              occluded ? 1 : 0, occluded ? source : "none",
              static_cast<double>(camera_occlusion.last_stats().luma_mean),
              static_cast<double>(camera_occlusion.last_stats().luma_stddev),
              camera_occlusion.consecutive_black_frames());
  std::fflush(stdout);
}

void HostMediaStreams::PumpCamera(PeerSession& session) {
    // 摄像头按**自己的节拍**取帧，不再看桌面这一拍有没有帧。
    //
    // 老规则是"桌面这一拍有帧 → 摄像头这一拍不动"，实机上后果是：桌面有动作时（正是用户
    // 最需要摄像头的时候）每一拍都有桌面帧，于是 camera 一拍都不跑；桌面静止一两秒后才
    // 偶尔跑一次，用户看到的是"摄像头已打开、画面偶尔跳一下"。桌面优先应该体现在**发送
    // 队列的优先级**上（Camera 排在 Video 之前、有保底一条），而不是体现在"这一拍不许取帧"。
    if (!camera.streaming()) {
      return;
    }
    // 硬件遮挡信号不依赖新帧：即使设备这一拍没出帧，也要按节拍轮询并上报变化。
    UpdateCameraOcclusion(session, nullptr);
    const std::uint64_t now_us = clock.NowUs();
    if (next_camera_us != 0 && now_us < next_camera_us) {
      return;
    }
    media::FrameBuffer frame{};
    const Status acquired = camera.Acquire(&frame);
    if (acquired == Status::NotFound) {
      return;  // 这一拍设备没有新帧：正常，不是错误
    }
    if (!IsOk(acquired)) {
      std::printf("camera_fault acquire=%s\n", StatusName(acquired));
      std::fflush(stdout);
      return;
    }
    UpdateCameraOcclusion(session, &frame);
    const std::uint16_t fps = std::max<std::uint16_t>(1, camera.effective_fps());
    next_camera_us = now_us + 1000000ull / static_cast<std::uint64_t>(fps);
    if (!EnsureCameraEncoder(frame.width, frame.height)) {
      camera.Release(&frame);
      return;
    }
    // 最新帧优先：**摄像头自己的道**积压超过预算时丢这一帧。
    //
    // 判据只看 camera 道（CameraBacklogLimit），不看桌面那一路 —— 桌面有积压就去丢摄像头
    // 的帧，正是"摄像头 0 帧"那条现场结论（见 CameraBacklogLimit 的注释）。桌面那一路的
    // 优先级由发送队列保证，不由这里保证。
    if (send_queue.stats().camera.queued_bytes >=
        CameraBacklogLimit(camera.effective_kbps())) {
      ++camera_dropped_stale;
      camera.Release(&frame);
      return;
    }
    const std::size_t bytes = static_cast<std::size_t>(frame.stride) * frame.height;
    const std::uint64_t pts_us =
        camera_frame_index * (1000000ull / static_cast<std::uint64_t>(fps));
    Status encoded =
        camera_encoder.encoder->Encode(MakeSpan(frame.data, bytes), frame.stride, pts_us);
    camera.Release(&frame);
    if (!IsOk(encoded)) {
      std::printf("camera_fault encode=%s\n", StatusName(encoded));
      std::fflush(stdout);
      ReleaseCameraEncoder();
      return;
    }
    ++camera_frame_index;
    DrainCameraEncoded(session);
  };

  // 音频编码帧 → 线上（kind=Audio、stream_id=3、Audio 道）。
  //
  // 为什么走 SendMediaPacket 而不是自己拼包头：20 字节头的字段口径是协议事实，
  // 第二个实现者迟早把 frag_total/frag_index 写成别的口径，而症状是「对端每隔几帧
  // 乱一下」，最难归因。为什么发送失败只记账不重试：音频帧有**时效**，重试一帧 21ms
  // 前的音频只会把延迟越推越大；丢帧由 audio_dropped_frames 如实记账。
void HostMediaStreams::DrainAudioEncoded() {
    if (audio_encoder.encoder == nullptr) {
      return;
    }
    for (;;) {
      media::AudioEncodedPacket packet{};
      const Status taken = audio_encoder.encoder->TakePacket(&packet);
      if (taken == Status::NotFound) {
        break;
      }
      const std::uint64_t taken_us = clock.NowUs();
      const std::uint64_t submit_us = audio_last_submit_us;
      if (!IsOk(taken)) {
        ++audio_send_failures;
        ReleaseAudioEncoder();
        break;
      }
      media::EncodedPacket wire{};
      wire.data = packet.data;
      wire.size = packet.size;
      wire.pts_us = packet.pts_us;
      const std::uint8_t duration_ms = static_cast<std::uint8_t>(media::AudioFrameDurationMs(
          packet.frame_id, media::kAacFrameSamples, audio.sample_rate()));
      const Status sent = media::SendMediaPacket(
          send_queue, transport::SendClass::Audio, protocol::MediaKind::Audio, wire,
          packet.frame_id, static_cast<std::uint32_t>(packet.pts_us / 1000u),
          /*display_id=*/0, kAudioStreamId, duration_ms);
      if (!IsOk(sent)) {
        ++audio_send_failures;
        ++audio_dropped_frames;
        std::printf("audio_send_failed frame_id=%u reason=%s\n", packet.frame_id,
                    StatusName(sent));
        std::fflush(stdout);
        continue;
      }
      ++audio_tx_frames;
      audio_tx_bytes += packet.size;
      // 分段延迟（两个都只在本端时钟上量，不含网络）：
      //   enc_ms   = 提交编码 → 取到包（含 AAC 的 1024 样本成帧，48 kHz 下约 21 ms）
      //   queue_ms = 取到包 → 真正写进发送队列（背压时是唯一会变大的那一段）
      // 用户说"声音越来越晚"时，要看的是 queue_ms 在涨还是在 enc_ms 在涨 ——
      // 两者一个怪链路、一个怪本机。
      ++audio_live_window_latency_frames;
      audio_live_window_enc_us += submit_us == 0 || taken_us < submit_us ? 0 : taken_us - submit_us;
      const std::uint64_t sent_us = clock.NowUs();
      audio_live_window_queue_us += sent_us < taken_us ? 0 : sent_us - taken_us;
      ++audio_live_window_frames;
      audio_live_window_bytes += packet.size;
    }
  };

  // 每一拍都跑，**不看**桌面这一拍有没有帧（与 PumpCamera 的桌面优先相反，理由见声明处）。
void HostMediaStreams::PumpAudio(PeerSession& session) {
    if (!audio.streaming()) {
      return;
    }
    // 设备在推流中消失：如实回报并收工，**不发静音**。
    protocol::AudioState lost{};
    if (audio.TakeDeviceLost(&lost)) {
      ReleaseAudioEncoder();
      PublishAudioState(session, lost);
      return;
    }
    if (!EnsureAudioEncoder()) {
      ReleaseAudioEncoder();
      protocol::AudioState failed{};
      failed.state = protocol::AudioStreamState::Error;
      failed.audio_id = audio.active_audio_id();
      failed.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::CaptureFailed));
      failed.message = "audio encoder could not be created";
      (void)audio.Stop("audio encoder unavailable");
      PublishAudioState(session, failed);
      return;
    }
    // 跟随默认设备时系统默认变了（PR-2 复核 medium 1）：停旧开新并回报新设备。
    // 编码器配置（采样率/声道/码率）没变，重启采集即可，不必重建编码器；但 Streaming
    // 状态必须带 ASC（schema 契约），且新设备的时间戳原点与 AGC 状态要复位。
    protocol::AudioState changed{};
    if (audio.TakeDefaultChanged(&changed)) {
      std::printf("audio_default_changed audio_id=%s state=%.*s\n",
                  changed.audio_id.c_str(),
                  static_cast<int>(protocol::AudioStreamStateName(changed.state).size()),
                  protocol::AudioStreamStateName(changed.state).data());
      std::fflush(stdout);
      if (!audio.streaming()) {
        ReleaseAudioEncoder();
        PublishAudioState(session, changed);
        return;
      }
      audio_have_first_pts = false;
      audio_agc.Reset();
      if (audio_encoder.encoder != nullptr) {
        (void)audio_encoder.encoder->AudioSpecificConfig(&changed.asc);
      }
      PublishAudioState(session, changed);
    }
    for (;;) {
      media::PcmBlock block{};
      const Status got = audio.Acquire(&block);
      if (got == Status::NotFound) {
        break;  // 这一拍还没有新数据：不是错误
      }
      if (!IsOk(got)) {
        // 采集侧的硬错误：停流并如实回报（不许继续空转，也不许发静音）。
        const protocol::AudioState failed = audio.Stop(StatusName(got));
        ReleaseAudioEncoder();
        PublishAudioState(session, failed);
        return;
      }
      if (!audio_have_first_pts) {
        audio_first_pts_us = block.timestamp_us;
        audio_have_first_pts = true;
      }
      const std::uint64_t pts_us =
          block.timestamp_us >= audio_first_pts_us ? block.timestamp_us - audio_first_pts_us : 0;
      // 增益与电平：两级都作用在**复制出来**的 PCM 上（后端的缓冲是只读视图）。
      const std::uint8_t channels = audio.channels() == 0 ? 1 : audio.channels();
      const std::size_t sample_count =
          static_cast<std::size_t>(block.frames) * static_cast<std::size_t>(channels);
      audio_gain_buffer.resize(sample_count);
      std::memcpy(audio_gain_buffer.data(), block.data, sample_count * sizeof(std::int16_t));
      const media::PcmLevel level = media::MeasurePcm(audio_gain_buffer.data(), sample_count);
      const media::GainResult gain =
          audio_agc.Process(audio_gain_buffer.data(), sample_count, config.audio_gain_db);
      // 电平按平方和累计，再在 audio_live 那一行开方 —— 平均的是功率，不是 dB。
      // "平均 dB" 在安静段会被一个很低的数拉下去，读起来像"麦克风坏了"。
      const double block_power =
          level.rms_dbfs <= media::kSilentDbfs ? 0.0 : std::pow(10.0, level.rms_dbfs / 10.0);
      audio_live_window_sum_squares += block_power * static_cast<double>(sample_count);
      audio_live_window_samples += sample_count;
      if (level.peak_dbfs > audio_live_window_peak_dbfs) {
        audio_live_window_peak_dbfs = level.peak_dbfs;
      }
      audio_live_window_limited += gain.limited_blocks;
      audio_live_window_clipped += gain.clipped_samples;
      if (!audio_gain_seen) {
        audio_gain_applied_db_max = gain.applied_db;
        audio_gain_seen = true;
      } else {
        audio_gain_applied_db_max = std::max(audio_gain_applied_db_max, gain.applied_db);
      }
      audio_last_submit_us = clock.NowUs();
      const Status encoded = audio_encoder.encoder->Encode(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(audio_gain_buffer.data()),
                   sample_count * sizeof(std::int16_t)),
          block.frames, pts_us);
      if (!IsOk(encoded)) {
        std::printf("audio_fault encode=%s\n", StatusName(encoded));
        std::fflush(stdout);
        ReleaseAudioEncoder();
        const protocol::AudioState failed = audio.Stop("encode failed");
        PublishAudioState(session, failed);
        return;
      }
      DrainAudioEncoded();
    }
  };

void HostMediaStreams::Pump(PeerSession& session) {
  PumpCamera(session);
  PumpAudio(session);
}

void HostMediaStreams::AnnounceLists(PeerSession& session) {
  // 未授权也推一次（allowed=false + 空表）：主控端在用户点之前就能给出可执行文案
  // 「对方未允许打开麦克风」，而不是让用户点了才收到一条 denied。摄像头那边只在授权时推，
  // 因为它的设备表本身就是隐私；麦克风的 allowed 位不泄露设备数量，推出去没有代价。
  AnnounceAudioList(session);
  if (config.allow_camera) {
    AnnounceCameraList(session);
  }
}

void HostMediaStreams::PrintTxStats() {
    // 摄像头这一路单独一行：老脚本按 "video_tx frames=" 解析桌面统计，混在一起会改口径。
    if (config.allow_camera) {
      std::printf(
          "camera_tx frames=%llu bytes=%llu keyframes=%llu dropped_stale=%llu send_failures=%llu "
          "state=%.*s forced_idr=%llu gate_suppressed=%llu\n",
          static_cast<unsigned long long>(camera_tx_frames),
          static_cast<unsigned long long>(camera_tx_bytes),
          static_cast<unsigned long long>(camera_tx_keyframes),
          static_cast<unsigned long long>(camera_dropped_stale),
          static_cast<unsigned long long>(camera_send_failures),
          static_cast<int>(protocol::CameraStreamStateName(camera.state()).size()),
          protocol::CameraStreamStateName(camera.state()).data(),
          static_cast<unsigned long long>(camera_keyframe_forces),
          static_cast<unsigned long long>(camera_keyframe_suppressed));
      std::fflush(stdout);
    }
    // 麦克风这一路同样单独一行：它的帧率是**产品承诺**（约 48 帧/秒 = 21ms 一帧），
    // 与视频的 fps 不是同一个口径，混进 video_tx 会让两个数都读不出来。
    if (config.allow_audio) {
      const std::string_view audio_state_name =
          protocol::AudioStreamStateName(audio.state());
      std::printf("audio_tx frames=%llu bytes=%llu send_failures=%llu dropped=%llu state=%.*s\n",
                  static_cast<unsigned long long>(audio_tx_frames),
                  static_cast<unsigned long long>(audio_tx_bytes),
                  static_cast<unsigned long long>(audio_send_failures),
                  static_cast<unsigned long long>(audio_dropped_frames),
                  static_cast<int>(audio_state_name.size()), audio_state_name.data());
      std::fflush(stdout);
    }
}

void HostMediaStreams::PrintLiveStats() {
    // 摄像头每秒一行：**与有没有发出帧无关**。
    //
    // 逐流可观测是这次任务的要求，而"摄像头 0 帧"那次现场拿不到任何证据，正是因为老写法
    // 只在发帧成功时打日志。这里带上 queued（自己这条道的积压）、target（编码器承诺）、
    // dropped_stale（本端主动丢）与 state（会话状态机），四者合起来才能区分
    // "没开""开但没帧可采""采到了但发不出去"。
    // 麦克风每秒一行，判据同摄像头那条：**与有没有发出帧无关**。
    //
    // 「声音特别小」只能靠 rms_dbfs 说话：没有这个数，谁也分不清是麦克风电平低、
    // 系统采集音量低、还是编码器把它压了。gain_applied_db 与 gain_db 的差、
    // 以及 limited/clipped 两列，回答的是「调大之后为什么有杂音」——
    // 限幅次数在涨说明加得太多了，削顶样本非 0 说明这一层有问题。
    if (config.allow_audio) {
      const std::uint64_t audio_now_ms = clock.NowUs() / 1000ull;
      if (audio_live_window_ms == 0) {
        audio_live_window_ms = audio_now_ms;
      } else if (audio_now_ms - audio_live_window_ms >= 1000ull) {
        const double window_s = static_cast<double>(audio_now_ms - audio_live_window_ms) / 1000.0;
        const double audio_fps = static_cast<double>(audio_live_window_frames) / window_s;
        const double audio_kbps =
            static_cast<double>(audio_live_window_bytes) * 8.0 / (window_s * 1000.0);
        const double window_rms_dbfs =
            audio_live_window_samples == 0
                ? media::kSilentDbfs
                : media::AmplitudeToDbfs(
                      std::sqrt(audio_live_window_sum_squares /
                                static_cast<double>(audio_live_window_samples)));
        const double latency_frames = static_cast<double>(
            audio_live_window_latency_frames == 0 ? 1 : audio_live_window_latency_frames);
        const std::string_view audio_state_name = protocol::AudioStreamStateName(audio.state());
        std::printf(
            "audio_live fps=%.1f kbps=%.1f rms_dbfs=%.1f peak_dbfs=%.1f agc_db=%.1f gain_db=%.1f "
            "gain_applied_db=%.1f gain_limited=%llu clipped=%llu enc_ms=%.1f queue_ms=%.1f "
            "state=%.*s\n",
            audio_fps, audio_kbps, window_rms_dbfs, audio_live_window_peak_dbfs, audio_agc.gainDb(),
            config.audio_gain_db, audio_gain_seen ? audio_gain_applied_db_max : 0.0,
            static_cast<unsigned long long>(audio_live_window_limited),
            static_cast<unsigned long long>(audio_live_window_clipped),
            static_cast<double>(audio_live_window_enc_us) / 1000.0 / latency_frames,
            static_cast<double>(audio_live_window_queue_us) / 1000.0 / latency_frames,
            static_cast<int>(audio_state_name.size()), audio_state_name.data());
        std::fflush(stdout);
        audio_live_window_ms = audio_now_ms;
        audio_live_window_frames = 0;
        audio_live_window_bytes = 0;
        audio_live_window_samples = 0;
        audio_live_window_sum_squares = 0.0;
        audio_live_window_peak_dbfs = media::kSilentDbfs;
        audio_live_window_limited = 0;
        audio_live_window_clipped = 0;
        audio_live_window_enc_us = 0;
        audio_live_window_queue_us = 0;
        audio_live_window_latency_frames = 0;
      }
    }
    if (config.allow_camera) {
      const std::uint64_t camera_now_ms = clock.NowUs() / 1000ull;
      if (camera_live_last_ms == 0) {
        camera_live_last_ms = camera_now_ms;
        camera_live_last_frames = camera_tx_frames;
        camera_live_last_bytes = camera_tx_bytes;
      } else if (camera_now_ms - camera_live_last_ms >= 1000ull) {
        const double window_s = static_cast<double>(camera_now_ms - camera_live_last_ms) / 1000.0;
        const double camera_fps =
            static_cast<double>(camera_tx_frames - camera_live_last_frames) / window_s;
        const double camera_kbps = static_cast<double>(camera_tx_bytes - camera_live_last_bytes) *
                                   8.0 / (window_s * 1000.0);
        const std::string_view camera_state_name = protocol::CameraStreamStateName(camera.state());
        std::printf(
            "camera_live fps=%.1f kbps=%.1f target_fps=%u target_kbps=%u queued_bytes=%llu "
            "dropped_stale=%llu send_failures=%llu occluded=%d state=%.*s\n",
            camera_fps, camera_kbps, static_cast<unsigned>(camera.effective_fps()),
            static_cast<unsigned>(camera.effective_kbps()),
            static_cast<unsigned long long>(send_queue.stats().camera.queued_bytes),
            static_cast<unsigned long long>(camera_dropped_stale),
            static_cast<unsigned long long>(camera_send_failures),
            camera_occlusion.occluded() ? 1 : 0,
            static_cast<int>(camera_state_name.size()), camera_state_name.data());
        std::fflush(stdout);
        camera_live_last_ms = camera_now_ms;
        camera_live_last_frames = camera_tx_frames;
        camera_live_last_bytes = camera_tx_bytes;
      }
    }
}

HostMediaStreams::HostMediaStreams(const HostConfig& config_in, SteadyClock& clock_in,
                                   log::EventSink& event_sink_in,
                                   transport::SendQueue& send_queue_in)
    : config(config_in),
      clock(clock_in),
      event_sink(event_sink_in),
      send_queue(send_queue_in),
      camera({config_in.allow_camera, config_in.camera_backend}),
      audio({config_in.allow_audio, config_in.audio_backend}) {}

HostMediaStreams::~HostMediaStreams() { audio.Shutdown(); }

}  // namespace session
}  // namespace nycdesk
