// 宿主媒体流（摄像头 + 麦克风）：会话状态机接线、编码器生命周期、取帧/编码/发送与每秒读数。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块只依赖 config/clock/event_sink/send_queue 与
// PeerSession 的发送口，状态全部归本类所有；拆成独立 TU 之后 host_runner.cpp 只剩会话编排
// 与桌面视频。

#ifndef NYCDESK_SESSION_HOST_MEDIA_STREAMS_HPP_
#define NYCDESK_SESSION_HOST_MEDIA_STREAMS_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/audio_level.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/camera_occlusion.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/audio_session.hpp"
#include "nycdesk/session/camera_session.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/transport/send_queue.hpp"

#include "host_runner_internal.hpp"

namespace nycdesk {
namespace session {

class HostMediaStreams {
 public:
  HostMediaStreams(const HostConfig& config_in, SteadyClock& clock_in,
                   log::EventSink& event_sink_in, transport::SendQueue& send_queue_in);
  ~HostMediaStreams();
  HostMediaStreams(const HostMediaStreams&) = delete;
  HostMediaStreams& operator=(const HostMediaStreams&) = delete;

  void WireHandlers(PeerSession& session);
  void AnnounceLists(PeerSession& session);
  void Pump(PeerSession& session);
  void PrintTxStats();
  void PrintLiveStats();
  Status RequestCameraIdrGated(const std::string& reason, std::uint32_t frame_id,
                               bool peer_needs_reference);

 private:
  void ReportCameraState(const protocol::CameraState& state);
  void PublishCameraState(PeerSession& session, const protocol::CameraState& state);
  void AnnounceCameraList(PeerSession& session);
  void ReportAudioState(protocol::AudioState state);
  void PublishAudioState(PeerSession& session, protocol::AudioState state);
  void AnnounceAudioList(PeerSession& session);
  void ReleaseAudioEncoder();
  bool EnsureAudioEncoder();
  void ReleaseCameraEncoder();
  bool EnsureCameraEncoder(std::uint16_t width, std::uint16_t height);
  void DrainCameraEncoded(PeerSession& session);
  void PumpCamera(PeerSession& session);
  void UpdateCameraOcclusion(PeerSession& session, const media::FrameBuffer* frame);
  void DrainAudioEncoded();
  void PumpAudio(PeerSession& session);

  const HostConfig& config;
  SteadyClock& clock;
  log::EventSink& event_sink;
  transport::SendQueue& send_queue;

  // ---- 摄像头（schema_rev 21）----
  //
  // 状态机在 common/session/camera_session.cpp（可离线单测）；这里只做三件事：
  // 把 camera_start/stop 接到它、按「桌面优先」的节奏取帧编码、把每次状态变化如实回报。
  CameraSession camera;
  VideoEncoderOwner camera_encoder;
  media::EncoderConfig camera_encoder_config;
  std::uint32_t camera_encoder_width = 0;
  std::uint32_t camera_encoder_height = 0;
  std::uint64_t next_camera_us = 0;
  std::uint64_t camera_frame_index = 0;
  std::uint64_t camera_tx_frames = 0;
  std::uint64_t camera_tx_bytes = 0;
  std::uint64_t camera_tx_keyframes = 0;
  std::uint64_t camera_dropped_stale = 0;
  std::uint64_t camera_send_failures = 0;
  bool camera_congested = false;
  // 摄像头那一路**自己**的按需 IDR 账（NYCD-256）。
  //
  // 为什么必须各自一份：桌面与摄像头是两个编码器、两条独立的参考链、两块独立的解码器。
  // 共用一份账时，一颗给桌面要的 IDR 就把摄像头那 500ms 的合并窗口吃掉（反之亦然），
  // 而这两颗 IDR 谁也替不了谁 —— 现场表现是"主控端要摄像头 IDR、桌面白吃一颗、摄像头照旧黑"。
  std::uint64_t camera_last_on_demand_us = 0;
  // 上一颗**真的交出去**的摄像头 IDR 那一刻的 camera_tx_frames（闸门的帧数判据用它）。
  std::uint64_t camera_idr_tx_frame = 0;
  std::uint64_t camera_keyframe_forces = 0;
  std::uint64_t camera_keyframe_suppressed = 0;
  bool camera_forced_keyframe_pending = false;
  // 每秒一行的 camera_live（判据要能回答"这一秒是 0 帧"）。
  //
  // 为什么不在发帧成功时打：老写法只有发出帧才有日志，而这次要查的正是"一帧都没发出去"，
  // 那一刻恰恰什么都不会打。节拍必须来自会话循环，与有没有帧无关。
  std::uint64_t camera_live_last_ms = 0;
  std::uint64_t camera_live_last_frames = 0;
  std::uint64_t camera_live_last_bytes = 0;
  // 摄像头遮挡检测（schema_rev 37，NYCD-446）：硬件信号 + 像素回退。状态机在
  // common/media/camera_occlusion.cpp；这里只喂帧/硬件状态，并在变化时发一条
  // state=Streaming 的 camera_state（occluded=true/false）。
  media::CameraOcclusionTracker camera_occlusion;
  bool camera_occlusion_reported{false};
  bool camera_occlusion_hw_logged{false};
  std::uint64_t camera_occlusion_poll_us = 0;

  // ---- 麦克风（schema_rev 24）----
  //
  // 与摄像头同构，但有三处**刻意**的不同，三条都是需求本身：
  //   1. 不看桌面这一拍有没有帧。音频是实时流：视频静止时它必须照常出声（static_skip
  //      一跳帧，用户听到的就是断续的音频）。摄像头反过来是「桌面优先」，因为它是辅助画面。
  //   2. 有自己的编码器与自己的发车道：桌面/摄像头的编码器重建不会碰它，文件传输也不会
  //      把它顶成几秒静音。
  //   3. 设备在推流中消失 → 立刻转 Error{AUDIO_NO_DEVICE} 并回报，**绝不**用静音续命。
  AudioSession audio;
  AudioEncoderOwner audio_encoder;
  media::AudioEncoderConfig audio_encoder_config;
  std::uint64_t audio_tx_frames = 0;
  std::uint64_t audio_tx_bytes = 0;
  std::uint64_t audio_send_failures = 0;
  // 设备消失/编码失败时那一段没发出去的帧数：丢帧要如实记账，
  // 不许让它悄悄表现为"对端那边一直很安静"。
  std::uint64_t audio_dropped_frames = 0;
  // 采集时间戳（微秒）→ 线上 timestamp_ms 的基准：录音卡的第一块通常不从 0 起，
  // 减掉第一块的时间戳，主控端的抖动缓冲才有可比的时间轴。
  std::uint64_t audio_first_pts_us = 0;
  bool audio_have_first_pts = false;
  // ---- 电平/增益/延迟（NYCD-198「声音特别小」那一半）----
  //
  // 每秒一行 audio_live，四个数是用户的一句话拆出来的：「特别小」→ rms_dbfs，
  // 「调大了有杂音」→ gain_applied_db 与 limited_blocks，「听起来延迟大」→ enc_ms/queue_ms。
  // 窗口量在 audio_live_* 里（每秒清零）；audio_gain_applied_db_max 是整段会话的最大增益。
  // 自动增益（COL-230）：把采集电平自动抬到接近满刻度。用户报「音量偏小且调不动」的
  // 根因是**源就小**（媒体音量顶格时音量键只能往小调），不是播放端被压。
  media::AudioAgc audio_agc;
  double audio_gain_applied_db_max = 0.0;
  bool audio_gain_seen = false;
  std::uint64_t audio_live_window_ms = 0;
  std::uint64_t audio_live_window_frames = 0;
  std::uint64_t audio_live_window_bytes = 0;
  std::uint64_t audio_live_window_samples = 0;
  double audio_live_window_sum_squares = 0.0;
  double audio_live_window_peak_dbfs = media::kSilentDbfs;
  std::uint64_t audio_live_window_limited = 0;
  std::uint64_t audio_live_window_clipped = 0;
  std::uint64_t audio_live_window_enc_us = 0;
  std::uint64_t audio_live_window_queue_us = 0;
  std::uint64_t audio_live_window_latency_frames = 0;
  // 最近一次 Encode 提交的时刻。
  //
  // 为什么只留**一个**时刻而不是按块排队的队列：采集块的粒度与编码包的粒度不一样
  // （10 ms 的 PCM 块攒成 21 ms 的 AAC 帧），队列会以 2:1 的比例越长越长 ——
  // 实测 enc_ms 每秒涨 550 ms，而帧率完全正常。那个数字看起来非常像"编码器越来越慢"，
  // 实际是记账口径错了。用最近一次提交时刻算出的，是"编码器里最年轻的那份 PCM 已经等了
  // 多久"，有界、可解释，且不会随会话时长漂移。
  std::uint64_t audio_last_submit_us = 0;
  // 施加增益要改样本，而 CaptureBackend 给的是**只读**视图（它指向后端自己的环形缓冲）：
  // 就地改会污染后端，所以复制到这个缓冲再改。容量按会话复用，不在 21 ms 的路径上分配。
  std::vector<std::int16_t> audio_gain_buffer;
  // 退出时释放麦克风（隐私设备不能留在后台采着）。
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_MEDIA_STREAMS_HPP_
