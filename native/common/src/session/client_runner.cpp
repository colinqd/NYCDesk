// Client 运行器实现：发送节奏 + 回声校验 + RTT 分位数。
//
// 发送策略：最多 `kMaxInFlight` 条未确认消息在途。为什么要限：
//   一次性把 1000 条全塞进发送队列，测到的是"本地缓冲"，不是链路 —— 而且很容易撞上
//   队列上限返回 Busy（那是正确行为，但会让联调看起来像失败）。在途窗口让收发互相咬合，
//   顺带把 TCP 流量控制真正跑起来。

#include "nycdesk/session/client_runner.hpp"

#include "nycdesk/session/file_manager_bridge.hpp"
#include "nycdesk/session/audio_client.hpp"
#include "nycdesk/session/audio_wire.hpp"
#include "nycdesk/session/camera_wire.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/common/percentile.hpp"
#include "nycdesk/common/zeroize.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/quality.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/session/peer_error_report.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/session/receive_budget.hpp"
#include "nycdesk/session/recording_control.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace session {
namespace {

using transport::Channel;

constexpr std::uint32_t kMaxInFlight = 64;

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

void LogCameraStartSent(const protocol::CameraStart& request) {
  std::printf("camera_start_sent camera_id=%s width=%u height=%u fps=%u kbps=%u\n",
              request.camera_id.c_str(), static_cast<unsigned>(request.width),
              static_cast<unsigned>(request.height), static_cast<unsigned>(request.fps),
              static_cast<unsigned>(request.kbps));
  std::fflush(stdout);
}

// Q16 归一化（0..65535 表示 0..1）。四舍五入而不是截断：宿主把 Q16 还原成像素时也做
// 四舍五入（viewport_crop.cpp 的 Q16ToPixels），两端用同一种舍入，1:1 的矩形才不会
// 因为差半像素被宿主 even-floor 掉一列 —— 那会让"1:1 命中"变成"少一列的裁剪"。
std::uint16_t ToQ16(std::uint32_t pixels, std::uint32_t extent) {
  if (extent == 0) {
    return 0;
  }
  const std::uint64_t scaled =
      (static_cast<std::uint64_t>(pixels) * 65535ull + extent / 2ull) / extent;
  return static_cast<std::uint16_t>(scaled > 65535ull ? 65535ull : scaled);
}

// 一次切换的现场：从发出 viewport 到"本端真的解出新分辨率的帧"的全部事实。
//
// 为什么首帧用「尺寸变了」判定：客户端不该复制宿主的裁剪数学（复制一份就等于有两份
// 判据）；而"分辨率变了"是产品可见的那件事本身。同尺寸换裁剪区（两半屏都是 960x540）
// 不产生新分辨率，这类切换用 out_frames（解出过 ack 输出尺寸的帧数）判"新计划生效了"。
// 宿主若根本没换分辨率（没有缩放后端/计划是 Static），两者都会是 0 —— 报「0 个样本」
// 是诚实结论，"用整帧冒充新分辨率"不是。
struct ViewportSwitch {
  std::uint32_t seq{0};
  std::uint64_t sent_us{0};
  std::uint32_t rect_index{0};
  std::uint32_t pre_w{0};  // 发出时本端最后看到的尺寸
  std::uint32_t pre_h{0};
  bool ack{false};
  std::uint32_t out_w{0};
  std::uint32_t out_h{0};
  std::uint32_t crop_w{0};
  std::uint32_t crop_h{0};
  std::uint32_t src_w{0};
  std::uint32_t src_h{0};
  std::string reason;
  std::uint64_t first_us{0};
  // 第一条**发出去之后**解出来的帧（不论尺寸变没变）：同尺寸换裁剪区时分辨率不变，
  // 「首帧新分辨率」这个判据不适用，但「新计划生效后多久有新帧」仍然要说清。
  std::uint64_t first_after_us{0};
  std::uint32_t first_w{0};
  std::uint32_t first_h{0};
  std::uint32_t frames{0};
  // 本窗内**尺寸等于 ack 输出尺寸**的帧数：1:1 命中的最后一条证据是"解出来的像素就是
  // 那个尺寸"，而不是"计划里写了这个尺寸"。ack 未到之前不计（那时还不知道目标）。
  std::uint32_t out_frames{0};
  std::uint32_t keyframes{0};  // 本窗内到达的关键帧颗数（与宿主 keyframe_force 对账）
};

// 「会话已建立」只报一次。
//
// 为什么需要一次性（COL-77）：回声循环每拍都 Tick，通道 Open 之后每拍都会经过同一条
// 判断；直接把回调挂在判断上会让壳收到成百上千次「已建立」，界面上的状态灯会闪。
// 视频路径在 Open 循环之后只走一次，但两条路径共用同一个口径，免得将来再加一条路径时
// 又各写一份"要不要报"的判断。
class SessionReadySignal {
 public:
  explicit SessionReadySignal(const std::function<void()>& callback) : callback_(callback) {}

  // 通道进入 Open 时调用；重复调用无副作用。
  void Fire() {
    if (fired_ || !callback_) {
      return;
    }
    fired_ = true;
    try {
      callback_();
    } catch (...) {
      // 壳的回调异常不能把会话弄死：它只影响「界面知不知道」，不影响链路。
    }
  }

 private:
  bool fired_ = false;
  std::function<void()> callback_;
};

struct RttSamples {
  std::vector<std::uint32_t> values_us;

  void Add(std::uint64_t sent_us, std::uint64_t now_us) {
    if (now_us < sent_us) {
      values_us.push_back(0);
      return;
    }
    values_us.push_back(static_cast<std::uint32_t>(now_us - sent_us));
  }

  // 分位数用最近秩法；样本为空时返回 0（不能让打印炸掉）。
  std::uint32_t Percentile(double ratio) const {
    if (values_us.empty()) {
      return 0;
    }
    std::vector<std::uint32_t> sorted = values_us;
    std::sort(sorted.begin(), sorted.end());
    std::size_t index = static_cast<std::size_t>(ratio * static_cast<double>(sorted.size()));
    if (index >= sorted.size()) {
      index = sorted.size() - 1;
    }
    return sorted[index];
  }
};

// 解码器生命周期：Shutdown 必须显式调用（MF 的 MFT 要释放），unique_ptr 只析构。
struct VideoDecoderOwner {
  media::VideoDecoder* decoder{nullptr};
  VideoDecoderOwner() = default;
  VideoDecoderOwner(const VideoDecoderOwner&) = delete;
  VideoDecoderOwner& operator=(const VideoDecoderOwner&) = delete;
  ~VideoDecoderOwner() {
    if (decoder != nullptr) {
      decoder->Shutdown();
      delete decoder;
    }
  }
};

// NV12 → BGRA8（BT.601 limited）。只为落盘 BMP：常量与 BgraToNv12 互逆。
Status FrameToBgra(const media::DecodedFrame& frame, std::vector<std::uint8_t>* bgra) {
  if (frame.data == nullptr || frame.width == 0 || frame.height == 0 || bgra == nullptr) {
    return Status::InvalidArgument;
  }
  const std::uint32_t width = frame.width;
  const std::uint32_t height = frame.height;
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  bgra->resize(row_bytes * static_cast<std::size_t>(height));
  if (frame.format == PixelFmt::BGRA8) {
    for (std::uint32_t row = 0; row < height; ++row) {
      std::memcpy(bgra->data() + static_cast<std::size_t>(row) * row_bytes,
                  frame.data + static_cast<std::size_t>(row) * frame.stride, row_bytes);
    }
    return Status::Ok;
  }
  if (frame.format != PixelFmt::NV12) {
    return Status::NotSupported;
  }
  const std::uint8_t* uv_plane = frame.data + static_cast<std::size_t>(frame.stride) * height;
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::uint8_t* y_row = frame.data + static_cast<std::size_t>(row) * frame.stride;
    const std::uint8_t* uv_row = uv_plane + static_cast<std::size_t>(row / 2u) * frame.stride;
    std::uint8_t* target = bgra->data() + static_cast<std::size_t>(row) * row_bytes;
    for (std::uint32_t col = 0; col < width; ++col) {
      const std::uint32_t chroma = (col / 2u) * 2u;
      // 浮点公式只服务于落盘，不要求与 BgraToNv12 逐位互逆。
      const double luma = 1.164 * (static_cast<double>(y_row[col]) - 16.0);
      const double pb = static_cast<double>(uv_row[chroma]) - 128.0;
      const double pr = static_cast<double>(uv_row[chroma + 1u]) - 128.0;
      target[static_cast<std::size_t>(col) * 4u + 2u] =
          media::ClampChannel(static_cast<int>(luma + 1.596 * pr));
      target[static_cast<std::size_t>(col) * 4u + 1u] =
          media::ClampChannel(static_cast<int>(luma - 0.391 * pb - 0.813 * pr));
      target[static_cast<std::size_t>(col) * 4u + 0u] =
          media::ClampChannel(static_cast<int>(luma + 2.018 * pb));
      target[static_cast<std::size_t>(col) * 4u + 3u] = 0xFF;
    }
  }
  return Status::Ok;
}

// 收满 N 帧的端到端接收路径：媒体包 → VideoReceiver 组帧 → 解码 → 落盘/比较。
Status RunVideoClient(const ClientConfig& config, transport::Channel& channel, Clock& clock) {
  log::EventSink event_sink(std::cout);
  const Status opened = WaitForSessionOpen(channel, clock, config.timeout_ms);
  if (!IsOk(opened)) {
    return opened;
  }

  // 走到这里才叫「连上了」：通道已 Open，且（配置了码时）SRP 已在 RunClient 里通过。
  // 位置必须在这里而不是 RunClient 开头——开头只是把拨号排进队列，通道还没 Open。
  SessionReadySignal ready(config.on_session_ready);
  ready.Fire();

  media::DecoderConfig decoder_config;
  decoder_config.prefer_hardware = false;
  media::VideoDecoder* raw_decoder = nullptr;
  const Status created = media::CreateVideoDecoder(decoder_config, &raw_decoder);
  if (!IsOk(created) || raw_decoder == nullptr) {
    std::fprintf(stderr, "client: 创建解码器失败（%s）\n", StatusName(created));
    return Status::Internal;
  }
  VideoDecoderOwner decoder_owner;
  decoder_owner.decoder = raw_decoder;
  media::VideoDecoder& decoder = *raw_decoder;

  // 摄像头（schema_rev 21）：独立解码器 + 独立计数。request_camera=false 时整段不建，
  // 老路径（含所有既有脚本）的行为逐字节不变。
  VideoDecoderOwner camera_decoder_owner;
  std::uint64_t camera_frames_done = 0;
  std::uint64_t camera_bytes = 0;
  std::uint64_t camera_decode_errors = 0;
  std::uint64_t camera_fps_window_frames = 0;
  std::uint64_t camera_first_frame_ms = 0;
  std::uint64_t camera_start_sent_ms = 0;
  bool camera_first_saved = false;
  bool camera_streaming = false;
  // CLI 验收口径：收满 N 帧摄像头帧就收工（0 = 不限）。放进主循环判据而不是只 break
  // 内层排空循环 —— 后者只退出"这一拍把积压帧取完"，主循环还会再等下一拍，永远不结束。
  bool camera_finished = false;
  protocol::CameraState camera_last_state{};
  // 最近一次起流请求里带的 camera_id（可能为空 = 让被控端选第一台）：对端还没回报
  // camera_state 时停流只能退回它，否则没有可用的判别键。
  std::string camera_requested_id;
  if (config.request_camera || config.camera_control != nullptr) {
    media::VideoDecoder* raw_camera_decoder = nullptr;
    const Status camera_decoder_status =
        media::CreateVideoDecoder(decoder_config, &raw_camera_decoder);
    if (!IsOk(camera_decoder_status) || raw_camera_decoder == nullptr) {
      // 摄像头解码器建不起来**不能**拖垮桌面会话：报出来、继续收桌面帧。
      std::printf("camera_decoder ok=0 reason=%s\n", StatusName(camera_decoder_status));
      std::fflush(stdout);
    } else {
      camera_decoder_owner.decoder = raw_camera_decoder;
    }
  }

  std::vector<std::uint8_t> reference_bgra;
  std::vector<std::uint8_t> reference_nv12;
  media::Nv12Layout reference_layout{};
  int reference_width = 0;
  int reference_height = 0;
  if (!config.reference_bmp.empty()) {
    const Status read =
        media::ReadBmpBgra32(config.reference_bmp, &reference_bgra, &reference_width, &reference_height);
    if (!IsOk(read)) {
      std::fprintf(stderr, "client: 读取参考图 %s 失败（%s）\n", config.reference_bmp.c_str(),
                   StatusName(read));
      return read;
    }
    if (!media::ComputeNv12Layout(static_cast<std::uint32_t>(reference_width),
                                  static_cast<std::uint32_t>(reference_height), &reference_layout)) {
      std::fprintf(stderr, "client: 参考图尺寸非法（%dx%d）\n", reference_width, reference_height);
      return Status::InvalidArgument;
    }
    reference_nv12.resize(reference_layout.size);
    const Status converted = media::BgraToNv12(
        MakeSpan(reference_bgra.data(), reference_bgra.size()),
        static_cast<std::uint32_t>(reference_width) * 4u,
        static_cast<std::uint32_t>(reference_width),
        static_cast<std::uint32_t>(reference_height), reference_nv12.data(), reference_nv12.size());
    if (!IsOk(converted)) {
      std::fprintf(stderr, "client: 参考图转 NV12 失败（%s）\n", StatusName(converted));
      return converted;
    }
  }

  // 媒体接收统一走 PeerSession：按 MediaHeader.stream_id 分流，本端只消费 host_to_client。
  PeerSessionConfig session_config;
  session_config.local_role = protocol::Role::Client;
  session_config.auto_active = true;  // 兼容既有 smoke：不发 hello/start
  PeerSession session(channel, clock, session_config);

  // 主控端播放（schema_rev 29，COL-255）：后端由壳注入（FFI 在实例创建时建一次）。
  // 留空 = 本构建没有播放实现（Linux 桌面），此时 audio_state=Streaming 会翻成
  // CAPABILITY_UNSUPPORTED 交给界面，而不是静默无声。
  AudioClient audio_client(config.audio_playback);
  struct AudioShutdownGuard {
    AudioClient& client;
    ~AudioShutdownGuard() { client.Shutdown(); }
  } audio_guard{audio_client};

  // 对端 audio_list（PR-2 复核 medium 2）：旧宿主只报 Capture（render=0），新主控端
  // 请求 Loopback 时必须拒绝并给明确文案，不能静默听成麦克风。
  bool peer_audio_list_seen = false;
  bool peer_audio_allowed = false;
  std::uint32_t peer_audio_render_count = 0;
  bool loopback_start_pending = config.audio_loopback;
  std::uint64_t loopback_wait_started_ms = 0;
  bool loopback_rejected = false;
  // 拒绝 loopback 时如果正在播 mic：先发 audio_stop 停宿主，再等它的 Stopped 回包；
  // 这条回包不能把界面上的拒绝原因盖回 Stopped（PR-2 复核 medium 3）。
  bool loopback_reject_after_stop = false;
  std::string loopback_reject_code;
  std::string loopback_reject_message;
  const std::string kLoopbackNotAllowed = "被控端没有允许使用音频（--allow-audio）";
  const std::string kLoopbackNoRender =
      "被控端没有可用的扬声器端点（可能没有扬声器，或版本过旧不支持扬声器转发）";
  const std::string kLoopbackOldPeer = "未收到设备列表（版本过旧或链路慢）";

  // session.error（id=10）：可继续的错误只上报，不结束会话（NYCD-87）。致命错误由
  // 会话层先回调、再按 PeerError 结束，两条路径共用这一个上报点。
  session.SetErrorHandler([&event_sink, &config](const protocol::Error& error) {
    ReportPeerError(event_sink, "client", error);
    // 老被控端（rev 28 及以前）不认识 host_audio / privacy_screen，回的是
    // VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED，而不是对应的 ack。按钮只认 ack，
    // 不回包就永远停在「等待被控端…」—— 所以这里把这条通用错误翻成本功能的结论：
    // 被控端这一版没有这个能力，重试无用。只在"确实有一条请求在等回包"时翻，避免把别的
    // 能力缺失记到这两个功能头上。
    const bool unsupported =
        error.code == std::string(protocol::ErrorCodeName(protocol::ErrorCode::VersionUnsupported)) ||
        error.code == std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
    if (!unsupported) {
      return;
    }
    if (config.host_audio_control != nullptr && config.host_audio_control->HasAwaitingReply()) {
      protocol::HostAudioState rejected{};
      rejected.ok = false;
      rejected.muted = false;
      rejected.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::HostAudioUnsupported));
      rejected.message = error.message.empty() ? "被控端这一版不支持外放静音" : error.message;
      config.host_audio_control->OnState(rejected);
      if (config.on_host_audio_state) {
        try {
          config.on_host_audio_state(rejected);
        } catch (...) {
        }
      }
    }
    if (config.privacy_screen_control != nullptr &&
        config.privacy_screen_control->HasAwaitingReply()) {
      protocol::PrivacyScreenAck rejected{};
      const std::string message =
          error.message.empty() ? "被控端这一版不支持隐私屏" : error.message;
      if (config.privacy_screen_control->FailUnsupported(message, &rejected) &&
          config.on_privacy_screen_ack) {
        try {
          config.on_privacy_screen_ack(rejected);
        } catch (...) {
        }
      }
    }
    if (config.lock_screen_control != nullptr &&
        config.lock_screen_control->HasAwaitingReply()) {
      protocol::LockScreenAck rejected{};
      const std::string message =
          error.message.empty() ? "被控端这一版不支持锁屏" : error.message;
      if (config.lock_screen_control->FailUnsupported(message, &rejected) &&
          config.on_lock_screen_ack) {
        try {
          config.on_lock_screen_ack(rejected);
        } catch (...) {
        }
      }
    }
    if (config.unlock_service_control != nullptr &&
        config.unlock_service_control->HasAwaitingReply()) {
      protocol::UnlockServiceState rejected{};
      const std::string message =
          error.message.empty() ? "被控端这一版不支持远程解锁服务" : error.message;
      if (config.unlock_service_control->FailUnsupported(message, &rejected) &&
          config.on_unlock_service_state) {
        try {
          config.on_unlock_service_state(rejected);
        } catch (...) {
        }
      }
    }
    if (config.unlock_control != nullptr && config.unlock_control->HasAwaitingReply()) {
      protocol::UnlockAck rejected{};
      const std::string message =
          error.message.empty() ? "被控端这一版不支持远程解锁" : error.message;
      if (config.unlock_control->FailUnsupported(message, &rejected) &&
          config.on_unlock_ack) {
        try {
          config.on_unlock_ack(rejected);
        } catch (...) {
        }
      }
    }
  });

  // ---- 可视区切换驱动（schema_rev 22 验收）----
  //
  // 一次切换的全部事实都对齐到同一个 seq：发出去的时刻、宿主 ack 的裁剪/输出、
  // 本端第一帧新分辨率的解码时刻、本窗内到达的关键帧颗数。三件事分开记的话，
  // "一次切换两颗 IDR"会被摊到两个窗口里，看起来永远是 1。
  std::uint32_t vp_seq = 0;
  std::uint32_t vp_sent = 0;
  bool vp_open = false;
  bool vp_finished = false;
  std::uint64_t vp_last_sent_ms = 0;
  std::uint32_t vp_last_w = 0;
  std::uint32_t vp_last_h = 0;
  bool vp_has_frame = false;
  ViewportSwitch vp_switch;
  if (config.viewport.enabled) {
    session.SetViewportAckHandler([&vp_switch](const protocol::ViewportAck& ack) {
      if (vp_switch.seq != ack.seq || vp_switch.ack) {
        return;  // 过期 ack（手势期连发时顺序不保证）
      }
      vp_switch.ack = true;
      vp_switch.out_w = ack.out_width;
      vp_switch.out_h = ack.out_height;
      vp_switch.crop_w = ack.crop_w;
      vp_switch.crop_h = ack.crop_h;
      vp_switch.src_w = ack.source_width;
      vp_switch.src_h = ack.source_height;
      vp_switch.reason = std::string(protocol::ViewportReasonName(ack.reason));
    });
  }
  // 文件互传桥（可选）。null 时下面每一处都空跑 —— CLI 与一次性会话逐字节不变。
  // 用作用域守卫收尾：这个函数有一串提前 return，逐个补 Shutdown 迟早漏一处，
  // 而漏掉的那一处会让对端一直等一个不会来的 file_done。
  //
  // CLI 口径：--video/--receive-sec 与 --send-file/--recv-dir 同时给出时，由本函数
  // 自己建桥。老口径把这两个组合判成互斥（RunFileClient 优先），于是"传文件时画面
  // 卡不卡"在 CLI 上根本测不到 —— 而那正是要证明的事。桌面 App 仍然由外部注入
  // config.file_transfer，两条路走的是同一个桥、同一段产品代码。
  std::shared_ptr<FileTransferBridge> cli_bridge;
  if (config.file_transfer == nullptr &&
      (!config.send_file.empty() || !config.recv_dir.empty())) {
    cli_bridge = std::make_shared<FileTransferBridge>("host");
    const std::string cli_recv_dir = config.recv_dir;
    cli_bridge->set_event_sink([&cli_bridge, cli_recv_dir](const FileTransferBridge::Event& event) {
      switch (event.kind) {
        case FileTransferBridge::EventKind::kIncoming:
          HandleIncomingFileOffer(*cli_bridge, event, cli_recv_dir);
          break;
        case FileTransferBridge::EventKind::kProgress:
          std::printf("file_progress id=%u dir=%s bytes=%llu/%llu\n", event.id,
                      event.outgoing ? "send" : "recv",
                      static_cast<unsigned long long>(event.transferred),
                      static_cast<unsigned long long>(event.total));
          break;
        case FileTransferBridge::EventKind::kResult:
          PrintFileTransferResultLine(event);
          break;
      }
      std::fflush(stdout);
    });
  }
  struct FileBridgeGuard {
    std::shared_ptr<FileTransferBridge> bridge;
    ~FileBridgeGuard() {
      if (bridge != nullptr) {
        bridge->Shutdown("session closed");
      }
    }
  } file_bridge_guard{config.file_transfer != nullptr ? config.file_transfer : cli_bridge};
  const std::shared_ptr<FileTransferBridge> bridge = file_bridge_guard.bridge;
  if (config.file_manager != nullptr) {
    config.file_manager->Attach(session);
  }
  // 剪贴板（schema_rev 34）：桥自己持有 ClipboardChannel，这里只把会话与时钟接上。
  if (config.clipboard != nullptr) {
    config.clipboard->Attach(session, clock);
  }
  if (bridge != nullptr) {
    // 独立文件通道（schema_rev 33）：工厂在这里给出宿主地址与 TLS 身份 —— 桥不该自己
    // 拼一份身份配置（pin 填错的表现是"文件通道连不上"，而会话本身是好的）。
    AttachFileTransferBridge(bridge, session, channel, clock, config);
    if (!config.send_file.empty()) {
      (void)RequestSendFileAndLog(*bridge, config.send_file);
    }
  }
  // 注入统计转给上层（Q1）。不挂载时整条分支空跑，CLI/一次性会话行为不变。
  if (config.on_input_stats) {
    session.SetInputStatsHandler([&config](const protocol::InputStats& stats) {
      try {
        config.on_input_stats(stats);
      } catch (...) {
      }
    });
  }
  // 输入往返延迟（schema_rev 7 / Q2）：自己记录发送时刻，ack 回来做差。
  // 为什么不用 ack 里的 host_recv_us：两端单调时钟不同源，相减得到的是「时钟差 + 延迟」。
  // 128 条足够覆盖 16:1 采样下最坏的分片乱序，超出就从最旧的开始丢。
  std::map<std::uint32_t, std::uint64_t> input_sent_at;
  // 最近一次往返延迟估计（0 = 未知）。视频反馈里要带上它：被控端将来可以据此判"排队"
  // 而不是"带宽不够"，但那要真机数据，现在只如实上报。
  std::uint16_t observed_rtt_ms = 0;
  if (config.on_input_rtt_ms) {
    session.SetInputAckHandler([&config, &clock, &input_sent_at, &observed_rtt_ms](const protocol::InputAck& ack) {
      const auto it = input_sent_at.find(ack.seq);
      if (it == input_sent_at.end()) {
        return;  // 已被裁剪，或不是本端发的 seq（老对端/回显）
      }
      const std::uint64_t now_us = clock.NowUs();
      const std::uint64_t rtt_us = now_us > it->second ? now_us - it->second : 0;
      // 四舍五入到毫秒：截断会让 0.9ms 显示成 0，看起来像「没有延迟」。
      const std::uint32_t rtt_ms = static_cast<std::uint32_t>((rtt_us + 500u) / 1000u);
      observed_rtt_ms = static_cast<std::uint16_t>(rtt_ms > 65535u ? 65535u : rtt_ms);
      try {
        config.on_input_rtt_ms(rtt_ms);
      } catch (...) {
      }
    });
  }
  // 对端 START：cursor_baked（schema_rev 7 / M6，桌面壳据此决定锁定态藏不藏本地光标）
  // 与屏表（schema_rev 10，直连路径取屏表的唯一入口）都在这里落地。
  //
  // 屏表到货必须打一行：不打印的话，联调脚本没有任何办法区分「被控端只有一块屏」与
  // 「START 根本没到」——这两种情况在主控端看起来完全一样（都是没有选择入口）。
  // 只在有表时打，单屏/老被控端线上与日志都逐字节不变。
  session.SetStartHandler([&config](const protocol::Start& start) {
    // 光标通道（schema_rev 26）：被控端报的 cursor_baked 决定本端画不画本地合成光标。
    // 没收到 START 的老被控端保持 true（"画面里有指针"）—— 不画最安全。
    if (config.cursor_client != nullptr) {
      config.cursor_client->SetCursorBaked(start.cursor_baked);
    }
    if (!start.displays.empty()) {
      std::printf("session_start displays=%u\n", static_cast<unsigned>(start.displays.size()));
      std::fflush(stdout);
    }
    if (config.on_session_start) {
      try {
        config.on_session_start(start);
      } catch (...) {
      }
    }
  });
  // 光标通道（schema_rev 26）：位置/形状。两条都在会话线程上回调，只更新状态；
  // 画不画、画在哪由 UI 侧（CFI/Android）按 [cursor_client] 的快照决定。
  session.SetCursorHandler([&config](const protocol::Cursor& cursor) {
    if (config.cursor_client != nullptr) {
      config.cursor_client->OnCursor(cursor);
    }
  });
  session.SetCursorShapeHandler([&config](const protocol::CursorShape& shape) {
    if (config.cursor_client != nullptr) {
      config.cursor_client->OnShape(shape);
    }
  });

  // 协商状态在 fallback 处理器里也要读写（回退之后要重新声明），所以声明在这里，
  // 不是下面那批"每秒读数"的局部变量里。
  bool cursor_announced = false;
  // 音频这一路当前那台设备（从 audio_state 里学来）：停流必须带它 —— audio_stop 的
  // audio_id 是必填，客户端只有从对端状态里才拿得到实际设备 id。
  std::string audio_active_id;
  // 回退之后的重新声明时刻（见下面的 SetCursorFallbackHandler）；0 = 立刻可以声明。
  std::uint64_t cursor_announce_at_ms = 0;

  // 运行期回退（schema_rev 27，COL-228）：被控端把指针切回烘焙。两件事——收起本地
  // 合成光标（否则就是两个指针），并把这一刻写进日志（`cursor_fallback reason=…`）。
  session.SetCursorFallbackHandler([&config, &clock, &cursor_announced,
                                    &cursor_announce_at_ms](const protocol::CursorFallback& fallback) {
    if (config.cursor_client != nullptr) {
      config.cursor_client->OnFallback(fallback);
    }
    // 恢复：被控端回退时把自己的通道置成未激活，本端重新声明一次支持就能再激活
    // （§3.7 第 2 条：一次回退不许把通道锁死）。1 秒后重发，避开"断流→立刻重试→再断流"。
    cursor_announced = false;
    cursor_announce_at_ms = NowMs(clock) + 1000u;
    const CursorClientStats stats =
        config.cursor_client != nullptr ? config.cursor_client->stats() : CursorClientStats{};
    std::printf("cursor_fallback reason=%s baked=%d last_seq=%u timestamp_us=%llu enabled=%d\n",
                std::string(protocol::CursorFallbackReasonName(fallback.reason)).c_str(),
                fallback.baked ? 1 : 0, static_cast<unsigned>(fallback.last_seq),
                static_cast<unsigned long long>(fallback.timestamp_us), stats.enabled ? 1 : 0);
    std::fflush(stdout);
  });

  // 摄像头（schema_rev 21）：设备表与状态。状态行必须**无条件**打印 ——
  // denied 是最需要被看见的一条，而它恰恰是最容易被"只处理成功"的代码吞掉的。
  session.SetCameraListHandler([&config](const protocol::CameraList& list) {
    PrintCameraListLine(list);
    for (const protocol::CameraDevice& device : list.cameras) {
      std::printf("camera_device id=%s name=%s formats=%u\n", device.camera_id.c_str(),
                  device.name.c_str(), static_cast<unsigned>(device.formats.size()));
    }
    std::fflush(stdout);
    if (config.on_camera_list) {
      try {
        config.on_camera_list(list);
      } catch (...) {
      }
    }
  });
  session.SetCameraStateHandler([&config, &clock, &camera_last_state, &camera_streaming](const protocol::CameraState& state) {
    const bool was_streaming = camera_streaming;
    camera_last_state = state;
    camera_streaming = state.state == protocol::CameraStreamState::Streaming;
    // Starting 是「正在开」不是「已停止」：等关键帧期间不能把刚按下的录制取消掉；
    // Stopped/Denied/Error 或从 Streaming 离开才算画面断了。
    const bool picture_stopped =
        was_streaming || state.state == protocol::CameraStreamState::Stopped ||
        state.state == protocol::CameraStreamState::Denied ||
        state.state == protocol::CameraStreamState::Error;
    if (config.recording_control != nullptr && picture_stopped) {
      // 摄像头停止/出错：正在录的那一段保留已录部分并停（与 Android 关摄像头同口径）。
      config.recording_control->camera()->OnStreamStopped(clock.NowUs());
    }
    PrintCameraStateLine(state);
    if (config.on_camera_state) {
      try {
        config.on_camera_state(state);
      } catch (...) {
      }
    }
  });
  // 音频（schema_rev 29，COL-255）。状态行无条件打印：denied / no_device 正是最需要被
  // 看见的两条，而它们恰恰最容易被"只处理成功"的代码吞掉。
  session.SetAudioStateHandler([&config, &audio_client, &audio_active_id,
                                &loopback_reject_after_stop, &loopback_reject_code,
                                &loopback_reject_message](const protocol::AudioState& state) {
    PrintAudioStateLine(state);
    if (state.state == protocol::AudioStreamState::Stopped) {
      audio_active_id.clear();
    } else if (!state.audio_id.empty()) {
      audio_active_id = state.audio_id;
    }
    audio_client.OnState(state);
    if (config.audio_control != nullptr) {
      bool handled = false;
      if (loopback_reject_after_stop) {
        loopback_reject_after_stop = false;
        if (state.state == protocol::AudioStreamState::Stopped) {
          config.audio_control->SetStatus(protocol::AudioStreamState::Error,
                                          loopback_reject_code, loopback_reject_message);
          handled = true;
        }
      }
      if (!handled) {
        if (!audio_client.last_error_code().empty()) {
          // 本机播放设备打不开（AUDIO_NO_DEVICE / AUDIO_BUSY）：这是本端的事实，必须盖过
          // 对端的 streaming —— 否则界面显示"正在播放"，而用户什么也听不到。
          config.audio_control->SetStatus(protocol::AudioStreamState::Error,
                                          audio_client.last_error_code(),
                                          audio_client.last_error_message());
        } else {
          config.audio_control->SetStatus(state.state, state.error_code, state.message);
        }
      }
    }
    if (config.on_audio_state) {
      try {
        config.on_audio_state(state);
      } catch (...) {
      }
    }
  });
  session.SetAudioListHandler([&](const protocol::AudioList& list) {
    peer_audio_list_seen = true;
    peer_audio_allowed = list.allowed;
    peer_audio_render_count = 0;
    for (const protocol::AudioDevice& device : list.devices) {
      if (device.endpoint == protocol::AudioEndpoint::Render) {
        ++peer_audio_render_count;
      }
    }
    std::printf("audio_list_rx allowed=%d devices=%u render=%u\n", list.allowed ? 1 : 0,
                static_cast<unsigned>(list.devices.size()),
                static_cast<unsigned>(peer_audio_render_count));
    std::fflush(stdout);
  });
  const auto reject_loopback = [&](const char* reason, protocol::ErrorCode code,
                                   const std::string& message) -> bool {
    std::printf("audio_loopback_rejected reason=%s allowed=%d render=%u message=%s\n", reason,
                peer_audio_allowed ? 1 : 0, static_cast<unsigned>(peer_audio_render_count),
                message.c_str());
    std::fflush(stdout);
    if (!audio_active_id.empty()) {
      protocol::AudioStop stop{};
      stop.audio_id = audio_active_id;
      stop.detail = "loopback_rejected";
      if (!IsOk(session.SendAudioStop(stop))) {
        // 停流没发出去：保留 audio_active_id 下一拍重试，不能清 id/置 flag，否则宿主
        // 继续推 mic，残留的 Stopped 还会被旧拒绝文案覆盖。
        return false;
      }
      std::printf("audio_stop_sent audio_id=%s\n", stop.audio_id.c_str());
      std::fflush(stdout);
      loopback_reject_after_stop = true;
      loopback_reject_code = std::string(protocol::ErrorCodeName(code));
      loopback_reject_message = message;
      audio_active_id.clear();
    }
    if (audio_client.playing()) {
      protocol::AudioState stopped{};
      stopped.state = protocol::AudioStreamState::Stopped;
      audio_client.OnState(stopped);
    }
    if (config.audio_control != nullptr) {
      config.audio_control->SetStatus(protocol::AudioStreamState::Error,
                                      std::string(protocol::ErrorCodeName(code)), message);
      if (config.on_audio_state) {
        try {
          config.on_audio_state(protocol::AudioState{});
        } catch (...) {
        }
      }
    }
    return true;
  };
  // 被控端外放静音的真值（host_audio_state）。按钮只跟它走，不跟"我点过什么"走。
  session.SetHostAudioStateHandler([&config](const protocol::HostAudioState& state) {
    PrintHostMuteLine(state, 0);
    if (config.host_audio_control != nullptr) {
      config.host_audio_control->OnState(state);
    }
    if (config.on_host_audio_state) {
      try {
        config.on_host_audio_state(state);
      } catch (...) {
      }
    }
  });
  // 隐私屏的实际状态（privacy_screen_ack，schema_rev 12 / v1.32）。与 host_audio_state
  // 同一条纪律：ack 是唯一真相，界面不做乐观置位；降级位 capture_excluded 必须原样交出。
  session.SetPrivacyScreenAckHandler([&config](const protocol::PrivacyScreenAck& ack) {
    std::printf("privacy_screen_ack seq=%u ok=%d enabled=%d capture_excluded=%d input_blocked=%d error_code=%s\n",
                static_cast<unsigned>(ack.seq), ack.ok ? 1 : 0, ack.enabled ? 1 : 0,
                ack.capture_excluded ? 1 : 0, ack.input_blocked ? 1 : 0, ack.error_code.c_str());
    std::fflush(stdout);
    if (config.privacy_screen_control != nullptr) {
      config.privacy_screen_control->OnAck(ack);
    }
    if (config.on_privacy_screen_ack) {
      try {
        config.on_privacy_screen_ack(ack);
      } catch (...) {
      }
    }
  });
  // 锁屏远端（lock_screen_ack / lock_state / lock_share_state，v1.33）。日志只打
  // 结论与错误码：这几条消息里没有口令或凭据（unlock 才有），可安全落盘。
  session.SetLockScreenAckHandler([&config](const protocol::LockScreenAck& ack) {
    std::printf("lock_screen_ack seq=%u ok=%d lock_error=%u error_code=%s\n",
                static_cast<unsigned>(ack.seq), ack.ok ? 1 : 0,
                static_cast<unsigned>(ack.lock_error), ack.error_code.c_str());
    std::fflush(stdout);
    if (config.lock_screen_control != nullptr) {
      config.lock_screen_control->OnAck(ack);
    }
    if (config.on_lock_screen_ack) {
      try {
        config.on_lock_screen_ack(ack);
      } catch (...) {
      }
    }
  });
  session.SetLockStateHandler([&config](const protocol::LockState& state) {
    std::printf("lock_state state=%s seq=%u\n",
                std::string(protocol::SessionLockStateName(state.state)).c_str(),
                static_cast<unsigned>(state.seq));
    std::fflush(stdout);
    if (config.lock_screen_control != nullptr) {
      config.lock_screen_control->OnLockState(state);
    }
    if (config.on_lock_state) {
      try {
        config.on_lock_state(state);
      } catch (...) {
      }
    }
  });
  session.SetLockShareStateHandler([&config](const protocol::LockShareState& state) {
    std::printf("lock_share_state state=%s reason=%s seq=%u\n",
                std::string(protocol::LockSharePhaseName(state.state)).c_str(),
                std::string(protocol::LockShareReasonName(state.reason)).c_str(),
                static_cast<unsigned>(state.seq));
    std::fflush(stdout);
    if (config.lock_screen_control != nullptr) {
      config.lock_screen_control->OnLockShareState(state);
    }
    if (config.on_lock_share_state) {
      try {
        config.on_lock_share_state(state);
      } catch (...) {
      }
    }
  });
  // 解锁服务（unlock_service_state，schema_rev 14 / v1.35）：get 与 set 的统一回包，
  // running / available 是宿主实查 SCM 的真值，reason 按协议契约绝不含口令/密钥/管道名。
  session.SetUnlockServiceStateHandler([&config](const protocol::UnlockServiceState& state) {
    std::printf("unlock_service_state seq=%u running=%d available=%d reason=%s\n",
                static_cast<unsigned>(state.seq), state.running ? 1 : 0,
                state.available ? 1 : 0, state.reason.c_str());
    std::fflush(stdout);
    if (config.unlock_service_control != nullptr) {
      config.unlock_service_control->OnState(state);
    }
    if (config.on_unlock_service_state) {
      try {
        config.on_unlock_service_state(state);
      } catch (...) {
      }
    }
  });
  // 远程解锁（unlock_ack，schema_rev 14 / v1.36）：日志只打 seq/ok/error_code ——
  // message 来自对端，口令只在请求方向；日志里不出现任何口令标识符或整串 message。
  session.SetUnlockAckHandler([&config](const protocol::UnlockAck& ack) {
    std::printf("unlock_ack seq=%u ok=%d error_code=%s\n", static_cast<unsigned>(ack.seq),
                ack.ok ? 1 : 0, ack.error_code.c_str());
    std::fflush(stdout);
    if (config.unlock_control != nullptr) {
      config.unlock_control->OnAck(ack);
    }
    if (config.on_unlock_ack) {
      try {
        config.on_unlock_ack(ack);
      } catch (...) {
      }
    }
  });
  // 被控端的自适应目标（schema_rev 18）：没有这条就只剩"画面变糊了"这一个观感。
  session.SetStatsHandler([](const protocol::Stats& stats) {
    std::printf("video_target kbps=%u fps=%u width=%u height=%u\n",
                static_cast<unsigned>(stats.target_kbps), static_cast<unsigned>(stats.target_fps),
                static_cast<unsigned>(stats.target_width),
                static_cast<unsigned>(stats.target_height));
    // schema_rev 21：编码侧内容判定的指标。单独一行，老脚本按 video_target 前缀解析，
    // 往那一行里塞字段会让既有解析器在字段数对不上时静默丢整行。
    std::printf(
        "video_content dirty_block_count=%u dirty_area_ratio=%.4f dirty_bbox_area_ratio=%.4f "
        "dirty_regions_count=%u dirty_motion_score=%.3f content_skip=%u bytes_saved=%llu\n",
        static_cast<unsigned>(stats.dirty_block_count), static_cast<double>(stats.dirty_area_ratio),
        static_cast<double>(stats.dirty_bbox_area_ratio),
        static_cast<unsigned>(stats.dirty_regions_count),
        static_cast<double>(stats.dirty_motion_score), static_cast<unsigned>(stats.content_skip),
        static_cast<unsigned long long>(stats.bytes_saved));
    std::fflush(stdout);
  });

  std::vector<std::uint8_t> incoming;  // 仅用于退出前的 Bye drain
  // 全量：各路之和（含未归属），只用于展示 —— 自适应看的是桌面单路。
  const auto rx_stats = [&session]() -> media::VideoRecvStats {
    return session.MediaStats(kDirectionHostToClient).value_or(media::VideoRecvStats{});
  };
  // 单路流的接收计数（kDesktopStreamId = 桌面，kCameraStreamId = 摄像头）。码率反馈和
  // video_rx 行只认桌面这一路：用全量会把摄像头流量算成「桌面实收带宽」，被控端的自适应
  // 据此判断——开个摄像头就等于凭空告诉它链路变宽了，该降档时反而不降。
  // 丢帧（lost）也在这里：`video_rx lost=` 与 feedback.lost_frames 读的是同一格账本，
  // 所以「丢帧恒 0」只要有人读全量、有人写单路就会发生（2026-12-13 B2 的根因）。
  const auto stream_rx_stats = [&session](std::uint8_t stream_id) -> media::VideoRecvStats {
    return session.MediaStats(kDirectionHostToClient, stream_id)
        .value_or(media::VideoRecvStats{});
  };
  media::YPlaneQuality quality;
  std::vector<std::uint8_t> last_frame;
  std::uint32_t last_stride = 0;
  std::uint16_t last_width = 0;
  std::uint16_t last_height = 0;
  PixelFmt last_format{PixelFmt::NV12};
  std::uint64_t frames_done = 0;
  std::uint64_t decode_errors = 0;
  // 解码出的音频帧计数（--audio-loopback 判据用）：只在这一路排空时累加。
  std::uint64_t audio_rx_frames = 0;
  // 真实帧到帧间隔（毫秒），采样点是"解码完成、这一帧被取出"的那一刻。
  // 为什么不用 fps 反算：fps 是窗口平均值，一段 200 ms 的停顿会被平均掉，
  // 而那正是用户能看见的卡顿。上限 10 万条（30 fps 约 55 分钟）防止长稳跑爆内存。
  std::vector<std::uint32_t> frame_gaps_ms;
  std::uint64_t last_frame_taken_us = 0;
  bool size_mismatch = false;
  bool quality_unsupported = false;
  bool save_error = false;
  bool first_saved = false;

  const auto write_frame = [&](const media::DecodedFrame& frame, const std::string& path) -> Status {
    std::vector<std::uint8_t> bgra;
    const Status converted = FrameToBgra(frame, &bgra);
    if (!IsOk(converted)) {
      return converted;
    }
    return media::WriteBmpBgra32(path, bgra, static_cast<int>(frame.width),
                                 static_cast<int>(frame.height));
  };

  // frames > 0 时按帧数收满即停；只有 receive_sec > 0 时按时长收（E6 长稳）。
  const bool has_frame_target = config.frames > 0;

  // 每解码出一帧就喂一次可视区样本。keyframe 是该帧所在包的关键帧标志：客户端拿它
  // 数「这次切换到底来了几颗 IDR」，与宿主 stdout 的 `keyframe_force reason=Viewport`
  // 两个独立来源对账（只看一侧会把"编码器没听"和"客户端没收到"混成同一件事）。
  const auto note_viewport_frame = [&](std::uint32_t frame_width, std::uint32_t frame_height,
                                       bool keyframe) {
    vp_last_w = frame_width;
    vp_last_h = frame_height;
    vp_has_frame = true;
    if (!vp_open) {
      return;
    }
    ++vp_switch.frames;
    if (vp_switch.ack && frame_width == vp_switch.out_w && frame_height == vp_switch.out_h) {
      ++vp_switch.out_frames;
    }
    if (vp_switch.first_after_us == 0) {
      vp_switch.first_after_us = clock.NowUs();
    }
    if (keyframe) {
      ++vp_switch.keyframes;
    }
    if (vp_switch.first_us == 0 &&
        (frame_width != vp_switch.pre_w || frame_height != vp_switch.pre_h)) {
      vp_switch.first_us = clock.NowUs();
      vp_switch.first_w = frame_width;
      vp_switch.first_h = frame_height;
    }
  };

  const auto drain_decoded = [&](bool keyframe) {
    for (;;) {
      media::DecodedFrame frame{};
      const Status taken = decoder.TakeFrame(&frame);
      if (taken == Status::NotFound) {
        break;
      }
      if (!IsOk(taken)) {
        ++decode_errors;
        break;
      }
      if (config.viewport.enabled) {
        note_viewport_frame(frame.width, frame.height, keyframe);
      }
      // 光标时间对齐（§3.5）：这一帧就是屏上现在的那一帧，此后 pts <= 它的光标才落地。
      if (config.cursor_client != nullptr) {
        config.cursor_client->OnFramePresented(frame.pts_us);
      }
      // 可选帧落地回调：在落盘/质量比较之前把这一帧交给上层（如 FFI 共享纹理）。
      // 回调异常不得穿透会话线程；未设置时零开销（只有一个 std::function 判空）。
      if (config.on_decoded_frame) {
        try {
          config.on_decoded_frame(frame);
        } catch (...) {
        }
      }
      {
        const std::uint64_t taken_us = clock.NowUs();
        if (last_frame_taken_us != 0 && frame_gaps_ms.size() < 100000u) {
          frame_gaps_ms.push_back(
              static_cast<std::uint32_t>((taken_us - last_frame_taken_us) / 1000ull));
        }
        last_frame_taken_us = taken_us;
      }
      if (has_frame_target && frames_done >= config.frames) {
        continue;  // 已够目标帧数：只排空解码器，不再落盘/比较
      }
      if (!config.reference_bmp.empty()) {
        if (frame.format != PixelFmt::NV12) {
          std::fprintf(stderr, "client: 解码帧格式不是 NV12，无法比较质量\n");
          quality_unsupported = true;
          break;
        }
        if (frame.width != reference_layout.width || frame.height != reference_layout.height) {
          std::fprintf(stderr, "client: 参考图 %dx%d 与解码帧 %ux%u 尺寸不一致\n", reference_width,
                       reference_height, static_cast<unsigned>(frame.width),
                       static_cast<unsigned>(frame.height));
          size_mismatch = true;
          break;
        }
        media::AccumulateYPlane(frame.data, frame.stride, reference_nv12.data(),
                                reference_layout.y_stride, frame.width, frame.height, &quality);
      }
      if (!config.save_frame.empty() && !config.save_frame_last && !first_saved) {
        const Status written = write_frame(frame, config.save_frame);
        if (!IsOk(written)) {
          std::fprintf(stderr, "client: 写 BMP %s 失败（%s）\n", config.save_frame.c_str(),
                       StatusName(written));
          save_error = true;
        }
        first_saved = true;
      }
      if (!config.save_frame.empty() && config.save_frame_last) {
        last_frame.assign(frame.data, frame.data + frame.size);
        last_stride = frame.stride;
        last_width = frame.width;
        last_height = frame.height;
        last_format = frame.format;
      }
      ++frames_done;
    }
  };

  // 摄像头帧的排空：与桌面 drain 分开，因为两者的「目标帧数 / 落盘 / 质量比较」语义不同
  // （摄像头没有参考图与质量指标，也不该占桌面的 frames 计数）。
  const auto drain_camera_decoded = [&]() {
    if (camera_decoder_owner.decoder == nullptr) {
      return;
    }
    for (;;) {
      media::DecodedFrame frame{};
      const Status taken = camera_decoder_owner.decoder->TakeFrame(&frame);
      if (taken == Status::NotFound) {
        break;
      }
      if (!IsOk(taken)) {
        ++camera_decode_errors;
        break;
      }
      if (camera_first_frame_ms == 0 && camera_start_sent_ms != 0) {
        // 「camera_start 到首帧」是验收里唯一能被时钟量出来的延迟：起点是本端发请求，
        // 终点是本端**解出**第一帧像素（不是收到第一个分片）。
        const std::uint64_t now = NowMs(clock);
        camera_first_frame_ms = now >= camera_start_sent_ms ? now - camera_start_sent_ms : 0;
      }
      ++camera_frames_done;
      ++camera_fps_window_frames;
      if (config.on_camera_frame) {
        try {
          config.on_camera_frame(frame);
        } catch (...) {
        }
      }
      if (!config.save_camera_frame.empty() && !camera_first_saved) {
        const Status written = write_frame(frame, config.save_camera_frame);
        if (!IsOk(written)) {
          std::fprintf(stderr, "client: 写摄像头 BMP %s 失败（%s）\n",
                       config.save_camera_frame.c_str(), StatusName(written));
        }
        camera_first_saved = true;
      }
    }
  };

  const std::uint64_t run_budget_ms =
      config.receive_sec == kUnlimitedReceiveSec
          ? 0ull
          : (config.receive_sec > 0 ? static_cast<std::uint64_t>(config.receive_sec) * 1000ull
                                    : static_cast<std::uint64_t>(config.timeout_ms));
  const std::uint64_t interval_ms =
      config.stats_interval_sec > 0 ? static_cast<std::uint64_t>(config.stats_interval_sec) * 1000ull : 0ull;
  std::uint64_t last_report_ms = 0;
  std::uint64_t last_report_frames = 0;

  const std::uint64_t start_ms = NowMs(clock);
  // 视频反馈（schema_rev 18）：每秒一次「我实际收到多少」。不发反馈的对端（旧版被控端）
  // 完全不受影响；而认它的被控端据此做自适应 —— 这条上行是拥塞控制的唯一输入。
  std::uint64_t last_feedback_ms = 0;
  std::uint64_t feedback_samples_sent = 0;
  media::VideoRecvStats last_feedback_stats{};
  // 空闲计时（2026-11-30 P0 根因之一）：`lost_frames` 以前报的是组帧器四类丢弃之和，
  // 空闲期一次组帧静默超时就被当成"链路丢了帧"，于是静止桌面被降档。
  // 这里如实记两件事：本区间**一帧整帧都没收到**的累计时长（idle），以及真·残帧数。
  // 判据放在主循环里累计而不是区间末尾相减：区间末尾只能看到"最后有没有帧"，
  // 看不到窗口中间那 800ms 的静默。
  std::uint64_t last_complete_frame_us = clock.NowUs();
  std::uint64_t idle_accum_us = 0;
  std::uint64_t last_feedback_idle_us = 0;
  std::uint64_t idle_seen_frames = 0;
  // --audio-loopback 的发送推迟到主循环收到对端 audio_list 之后（见 loopback_start_pending）：
  // 旧宿主 audio_list 全为 Capture（render=0），先发 audio_start 会让它把 Loopback 当麦克风起流。
  if (config.request_camera && camera_decoder_owner.decoder != nullptr) {
    protocol::CameraStart request{};
    request.camera_id = config.camera_id;
    request.width = config.camera_width;
    request.height = config.camera_height;
    request.fps = config.camera_fps;
    request.kbps = config.camera_kbps;
    if (IsOk(session.SendCameraStart(request))) {
      camera_start_sent_ms = NowMs(clock);
      LogCameraStartSent(request);
    } else {
      std::fprintf(stderr, "client: camera_start 发送失败\n");
    }
  }

  // ---- 可视区切换的节拍与逐窗收口（schema_rev 22）----
  //
  // 先 close 再 send：一个窗口的定义是「从上一次发出 viewport 到下一次发出」，
  // 这样"一次切换几颗 IDR"里的"一次"不会有歧义。最后一窗在 repeat 条发完之后再
  // 观察满一个 interval 才收口，否则最后一条永远没有测量结果。
  const auto close_viewport_window = [&]() {
    if (!vp_open) {
      return;
    }
    const std::uint64_t latency_us =
        vp_switch.first_us == 0 || vp_switch.first_us < vp_switch.sent_us
            ? 0
            : vp_switch.first_us - vp_switch.sent_us;
    std::printf(
        "viewport_switch seq=%u rect=%u sent_us=%llu pre=%ux%u ack=%d out=%ux%u crop=%ux%u "
        "src=%ux%u reason=%s latency_ms=%llu first=%ux%u first_after_ms=%llu frames=%u "
        "out_frames=%u keyframes=%u\n",
        static_cast<unsigned>(vp_switch.seq), static_cast<unsigned>(vp_switch.rect_index),
        static_cast<unsigned long long>(vp_switch.sent_us),
        static_cast<unsigned>(vp_switch.pre_w), static_cast<unsigned>(vp_switch.pre_h),
        vp_switch.ack ? 1 : 0, static_cast<unsigned>(vp_switch.out_w),
        static_cast<unsigned>(vp_switch.out_h), static_cast<unsigned>(vp_switch.crop_w),
        static_cast<unsigned>(vp_switch.crop_h), static_cast<unsigned>(vp_switch.src_w),
        static_cast<unsigned>(vp_switch.src_h),
        vp_switch.reason.empty() ? "none" : vp_switch.reason.c_str(),
        static_cast<unsigned long long>(latency_us / 1000ull),
        static_cast<unsigned>(vp_switch.first_w), static_cast<unsigned>(vp_switch.first_h),
        static_cast<unsigned long long>(vp_switch.first_after_us == 0 ||
                                                vp_switch.first_after_us < vp_switch.sent_us
                                            ? 0
                                            : (vp_switch.first_after_us - vp_switch.sent_us) / 1000ull),
        static_cast<unsigned>(vp_switch.frames), static_cast<unsigned>(vp_switch.out_frames),
        static_cast<unsigned>(vp_switch.keyframes));
    std::fflush(stdout);
    vp_open = false;
  };

  // 发一条 viewport：矩形按 repeat 轮循环取，seq 单调递增（宿主用它丢过期 ack）。
  // 归一化用 Q16 定点、四舍五入，与宿主还原像素的舍入同向 —— 差半像素会被宿主的
  // 偶数对齐吃掉一列，1:1 就不再是 1:1。
  const auto send_viewport = [&]() -> Status {
    if (config.viewport.rects.empty()) {
      return Status::InvalidArgument;
    }
    const std::size_t index = static_cast<std::size_t>(vp_sent) % config.viewport.rects.size();
    const ViewportProbe::Rect& rect = config.viewport.rects[index];
    protocol::Viewport viewport{};
    viewport.seq = ++vp_seq;
    viewport.left = ToQ16(rect.x, config.viewport.source_width);
    viewport.top = ToQ16(rect.y, config.viewport.source_height);
    viewport.width = ToQ16(rect.width, config.viewport.source_width);
    viewport.height = ToQ16(rect.height, config.viewport.source_height);
    // device_px_* 缺省时按 scale 推算：1.0 = 1:1（可视区多少像素就编多少像素），
    // 2.0 = 每个源像素铺成 2x2 设备像素。它是「要多少像素」的唯一来源，
    // 归一化矩形只说"哪一块"，两者同时给才能表达"同一块区域、不同清晰度档"。
    viewport.device_px_width = static_cast<std::uint16_t>(
        config.viewport.device_px_width != 0
            ? config.viewport.device_px_width
            : static_cast<std::uint32_t>(static_cast<double>(rect.width) * config.viewport.scale));
    viewport.device_px_height = static_cast<std::uint16_t>(
        config.viewport.device_px_height != 0
            ? config.viewport.device_px_height
            : static_cast<std::uint32_t>(static_cast<double>(rect.height) * config.viewport.scale));
    viewport.scale = static_cast<float>(config.viewport.scale);

    vp_switch = ViewportSwitch{};
    vp_switch.seq = viewport.seq;
    vp_switch.rect_index = static_cast<std::uint32_t>(index);
    vp_switch.sent_us = clock.NowUs();
    vp_switch.pre_w = vp_has_frame ? vp_last_w : 0;
    vp_switch.pre_h = vp_has_frame ? vp_last_h : 0;
    vp_switch.reason.clear();

    const Status sent = session.SendViewport(viewport);
    if (!IsOk(sent)) {
      std::fprintf(stderr, "client: session.viewport 发送失败（%s）\n", StatusName(sent));
      return sent;
    }
    vp_open = true;
    ++vp_sent;
    vp_last_sent_ms = NowMs(clock);
    std::printf("viewport_sent seq=%u rect=%u q16=%u,%u,%u,%u device=%ux%u scale=%.2f\n",
                static_cast<unsigned>(viewport.seq), static_cast<unsigned>(index),
                static_cast<unsigned>(viewport.left), static_cast<unsigned>(viewport.top),
                static_cast<unsigned>(viewport.width), static_cast<unsigned>(viewport.height),
                static_cast<unsigned>(viewport.device_px_width),
                static_cast<unsigned>(viewport.device_px_height), config.viewport.scale);
    std::fflush(stdout);
    return Status::Ok;
  };

  if (config.viewport.enabled) {
    std::printf(
        "viewport_probe source=%ux%u rects=%u scale=%.2f repeat=%u interval_ms=%u settle_ms=%u "
        "device=%ux%u kbps=%u fps=%u\n",
        static_cast<unsigned>(config.viewport.source_width),
        static_cast<unsigned>(config.viewport.source_height),
        static_cast<unsigned>(config.viewport.rects.size()), config.viewport.scale,
        static_cast<unsigned>(config.viewport.repeat),
        static_cast<unsigned>(config.viewport.interval_ms),
        static_cast<unsigned>(config.viewport.settle_ms),
        static_cast<unsigned>(config.viewport.device_px_width),
        static_cast<unsigned>(config.viewport.device_px_height),
        static_cast<unsigned>(config.viewport.bitrate_kbps),
        static_cast<unsigned>(config.viewport.fps));
    std::fflush(stdout);
  }

  std::uint64_t cursor_report_ms = 0;
  std::uint64_t cursor_rows_seen = 0;
  std::uint64_t cursor_rows_base = 0;
  std::uint64_t cursor_report_base_ms = NowMs(clock);
  while (!camera_finished && (!has_frame_target || frames_done < config.frames) &&
         (!config.viewport.enabled || !vp_finished)) {
    if (config.cancel != nullptr && config.cancel->load()) {
      std::fprintf(stderr, "client: 收到取消请求，结束会话（已收 %llu 帧）\n",
                   static_cast<unsigned long long>(frames_done));
      break;
    }
    const std::uint64_t now_ms = NowMs(clock);
    if (loopback_start_pending) {
      if (peer_audio_list_seen) {
        loopback_start_pending = false;
        if (!peer_audio_allowed) {
          if (reject_loopback("not_allowed", protocol::ErrorCode::AudioDenied,
                              kLoopbackNotAllowed)) {
            loopback_rejected = true;
          } else {
            loopback_start_pending = true;
          }
        } else if (peer_audio_render_count == 0) {
          if (reject_loopback("no_render", protocol::ErrorCode::CapabilityUnsupported,
                              kLoopbackNoRender)) {
            loopback_rejected = true;
          } else {
            loopback_start_pending = true;
          }
        } else {
          protocol::AudioStart start{};
          start.source = protocol::AudioSource::Loopback;
          if (IsOk(session.SendAudioStart(start))) {
            std::printf("audio_start_sent source=Loopback\n");
            std::fflush(stdout);
          } else {
            std::fprintf(stderr, "client: audio_start(source=Loopback) 发送失败\n");
          }
        }
      } else if (loopback_wait_started_ms == 0) {
        loopback_wait_started_ms = now_ms;
      } else if (now_ms - loopback_wait_started_ms >= 3000) {
        loopback_start_pending = false;
        if (reject_loopback("no_audio_list", protocol::ErrorCode::CapabilityUnsupported,
                            kLoopbackOldPeer)) {
          loopback_rejected = true;
        } else {
          loopback_start_pending = true;
        }
      }
    }
    if (loopback_rejected) {
      break;
    }
    {
      // 空闲累计：相邻两帧之间超过 100ms 的那部分算空闲。100ms 远大于任何正常帧间隔
      // （30fps=33ms、10fps=100ms 的下限），所以它只在"我们没在收帧"时才涨。
      const std::uint64_t loop_us = clock.NowUs();
      const std::uint64_t frames_received = rx_stats().frames;
      if (frames_received != idle_seen_frames) {
        idle_seen_frames = frames_received;
        last_complete_frame_us = loop_us;
      } else if (loop_us > last_complete_frame_us + 100000ull) {
        idle_accum_us += loop_us - last_complete_frame_us;
        last_complete_frame_us = loop_us;
      }
    }
    if (run_budget_ms != 0ull && now_ms - start_ms > run_budget_ms) {
      std::fprintf(stderr, "client: 到达接收时长上限（已收 %llu 帧）\n",
                   static_cast<unsigned long long>(frames_done));
      break;
    }
    if (interval_ms > 0 && now_ms - start_ms >= last_report_ms + interval_ms) {
      // 长稳进度行：区间帧率与累计错误一次给全，harness 不需要自己估。
      const std::uint64_t elapsed_ms = now_ms - start_ms;
      const std::uint64_t interval_elapsed_ms = elapsed_ms - last_report_ms;
      const std::uint64_t interval_frames = frames_done - last_report_frames;
      const double interval_fps =
          interval_elapsed_ms > 0 ? static_cast<double>(interval_frames) * 1000.0 /
                                        static_cast<double>(interval_elapsed_ms)
                                  : 0.0;
      const media::VideoRecvStats live = rx_stats();
      const transport::ChannelStats live_channel = channel.stats();
      // 帧间隔 p50/p95/max：采样点是「解码完成、这一帧被取出」的那一刻，
      // 覆盖"从上一帧解出来到这一帧解出来"的真实间隔（不含上屏合成）。
      std::printf(
          "video_progress elapsed_s=%.1f interval_frames=%llu interval_fps=%.1f frames_total=%llu "
          "frame_gap_p50_ms=%u frame_gap_p95_ms=%u frame_gap_max_ms=%u frame_gap_samples=%llu "
          "dropped=%llu drop_overflow=%llu drop_timeout=%llu drop_mismatch=%llu drop_stream=%llu "
          "decode_errors=%llu assemble_errors=%llu reconnects=%llu\n",
          static_cast<double>(elapsed_ms) / 1000.0,
          static_cast<unsigned long long>(interval_frames), interval_fps,
          static_cast<unsigned long long>(frames_done),
          PercentileMs(frame_gaps_ms, 50.0), PercentileMs(frame_gaps_ms, 95.0),
          frame_gaps_ms.empty() ? 0u : *std::max_element(frame_gaps_ms.begin(), frame_gaps_ms.end()),
          static_cast<unsigned long long>(frame_gaps_ms.size()),
          static_cast<unsigned long long>(live.dropped),
          static_cast<unsigned long long>(live.dropped_overflow),
          static_cast<unsigned long long>(live.dropped_timeout),
          static_cast<unsigned long long>(live.dropped_mismatch),
          static_cast<unsigned long long>(live.dropped_stream),
          static_cast<unsigned long long>(decode_errors),
          static_cast<unsigned long long>(live.assemble_errors),
          static_cast<unsigned long long>(live_channel.reconnects));
      std::fflush(stdout);
      if (config.audio_loopback) {
        std::printf("audio_rx frames=%llu\n",
                    static_cast<unsigned long long>(audio_rx_frames));
        std::fflush(stdout);
      }
      log::Event progress("video.progress");
      progress.Role("client")
          .Number("elapsed_s", static_cast<double>(elapsed_ms) / 1000.0)
          .Count("interval_frames", interval_frames)
          .Number("interval_fps", interval_fps)
          .Count("frames_total", frames_done)
          .Count("dropped", live.dropped)
          .Count("drop_overflow", live.dropped_overflow)
          .Count("drop_timeout", live.dropped_timeout)
          .Count("drop_mismatch", live.dropped_mismatch)
          .Count("drop_stream", live.dropped_stream)
          .Count("decode_errors", decode_errors)
          .Count("assemble_errors", live.assemble_errors)
          .Count("reconnects", live_channel.reconnects)
          .Count("receive_errors", live_channel.receive_errors)
          .Count("send_rejected", live_channel.send_rejected)
          .Count("send_queue_bytes", live_channel.send_queue_bytes)
          .Count("send_queue_messages", live_channel.send_queue_messages)
          .Count("rx_queue_messages", live_channel.rx_queue_messages);
      event_sink.Write(progress);
      last_report_ms = elapsed_ms;
      last_report_frames = frames_done;
    }
    // ---- 拥塞自适应（schema_rev 18）----
    // 1) 每秒把「实收」报给被控端。区间用真实时长，不用固定 1000：主循环会被解码/落盘
    //    拖慢，写死 1000 会把"慢"算成"带宽低"，于是被控端降得比实际更低。
    if (config.video_feedback && now_ms - start_ms >= last_feedback_ms + 1000ull) {
      const media::VideoRecvStats live = stream_rx_stats(kDesktopStreamId);
      protocol::VideoFeedback feedback{};
      feedback.recv_bytes = live.bytes >= last_feedback_stats.bytes
                                ? live.bytes - last_feedback_stats.bytes
                                : 0;
      feedback.recv_frames = static_cast<std::uint32_t>(
          live.frames >= last_feedback_stats.frames ? live.frames - last_feedback_stats.frames : 0);
      // 只有"已经开始、没收完"的帧算丢帧：组帧静默超时 + 分片错配。
      // 排除的两类各有原因：
      //   * dropped_stream（未知流）：那是别的流的数据，我们本来就不该收 —— 报成丢包
      //     会让被控端为一个不存在的拥塞降码率；
      //   * dropped_overflow（在飞预算溢出）：那是本端主动丢的残帧（解码跟不上/内存保护），
      //     归 partial_frame_drops，让面板上能分清"链路丢的"和"我们丢的"。
      // 五类口径（2026-12-01）：只有 lost（序号跳空）参与自适应。
      feedback.lost_frames = static_cast<std::uint32_t>(
          live.lost >= last_feedback_stats.lost ? live.lost - last_feedback_stats.lost : 0);
      feedback.late_dropped = static_cast<std::uint32_t>(
          live.late_dropped >= last_feedback_stats.late_dropped
              ? live.late_dropped - last_feedback_stats.late_dropped
              : 0);
      feedback.superseded = static_cast<std::uint32_t>(
          live.superseded >= last_feedback_stats.superseded
              ? live.superseded - last_feedback_stats.superseded
              : 0);
      feedback.partial_frame_drops = feedback.superseded;
      feedback.idle_ms = static_cast<std::uint32_t>((idle_accum_us - last_feedback_idle_us) / 1000ull);
      last_feedback_idle_us = idle_accum_us;
      feedback.interval_ms =
          static_cast<std::uint32_t>(now_ms - start_ms - last_feedback_ms);
      feedback.rtt_ms = observed_rtt_ms;
      last_feedback_stats = live;
      last_feedback_ms = now_ms - start_ms;
      const Status fb_sent = session.SendVideoFeedback(feedback);
      // 反馈样本的**发出时刻**（墙钟，跨进程可比）：三列时刻表的第一列，见
      // reports/NYCD-129.md §1。只认实测：没有这一行就无法回答"是没发出去、还是没到"。
      const transport::ChannelStats fb_channel = channel.stats();
      std::printf(
          "fb_tx wall_us=%llu n=%llu status=%s recv_bytes=%llu recv_frames=%u lost=%u idle_ms=%u "
          "txbuf=%llu txq=%llu tx_blocked_us=%llu flush_max_us=%llu\n",
          static_cast<unsigned long long>(WallUs()),
          static_cast<unsigned long long>(feedback_samples_sent),
          StatusName(fb_sent),
          static_cast<unsigned long long>(feedback.recv_bytes),
          static_cast<unsigned>(feedback.recv_frames),
          static_cast<unsigned>(feedback.lost_frames),
          static_cast<unsigned>(feedback.idle_ms),
          static_cast<unsigned long long>(fb_channel.send_queue_bytes),
          static_cast<unsigned long long>(fb_channel.send_queue_messages),
          static_cast<unsigned long long>(fb_channel.tx_blocked_us),
          static_cast<unsigned long long>(fb_channel.tx_blocked_max_us));
      std::fflush(stdout);
      ++feedback_samples_sent;
    }


    // ---- 可视区切换（schema_rev 22）----
    if (config.viewport.enabled && !vp_finished) {
      const std::uint32_t repeat = config.viewport.repeat == 0 ? 1u : config.viewport.repeat;
      const std::uint32_t interval =
          config.viewport.interval_ms == 0 ? 1000u : config.viewport.interval_ms;
      // 预热判据是「已经真的解出 3 帧」而不是「等够了时间」：旧分辨率不是猜出来的，
      // 是前一帧的实测尺寸；没有基线帧时任何一帧都会被误判成"新分辨率"。
      const bool warmed = frames_done >= 3 &&
                          now_ms >= start_ms + static_cast<std::uint64_t>(config.viewport.settle_ms);
      if (warmed && vp_sent < repeat) {
        const std::uint64_t due_ms =
            start_ms + static_cast<std::uint64_t>(config.viewport.settle_ms) +
            static_cast<std::uint64_t>(vp_sent) * interval;
        if (now_ms >= due_ms) {
          close_viewport_window();
          const Status sent = send_viewport();
          if (!IsOk(sent)) {
            // 通道坏了：收工。不要在发送失败里继续排下一拍 —— 那会把"链路断了"
            // 表现成"每次切换都没测到"，报告里分不清是产品问题还是本端没发出去。
            vp_finished = true;
          }
        }
      } else if (warmed && vp_sent >= repeat && vp_open && vp_last_sent_ms != 0 &&
                 now_ms >= vp_last_sent_ms + interval) {
        // 最后一条发完之后再观察满一个 interval：每窗观测长度一致，否则最后一条的
        // IDR 计数窗口被截短，p95 会系统性偏好。
        close_viewport_window();
        vp_finished = true;
      }
    }

    // 0) 光标通道（schema_rev 26）：会话一建立就声明支持（shape_id = 0 = 协商信号）。
    //    被控端收到后才停止把指针烘进视频，并回一条 session.start{cursor_baked=false}。
    //    只发一次：它是"本端有这个能力"的声明，不是周期心跳。
    if (config.cursor_client != nullptr && !cursor_announced &&
        session.phase() == SessionPhase::Active && now_ms >= cursor_announce_at_ms) {
      if (IsOk(session.SendCursorShapeRequest(protocol::CursorShapeRequest{}))) {
        cursor_announced = true;
      }
    }

    (void)session.Pump();

    // 0.5) 形状缓存缺片：按被控端给的 shape_id 要一次（LRU 淘汰后再遇到）。
    if (config.cursor_client != nullptr) {
      const std::uint32_t wanted = config.cursor_client->TakeShapeRequest();
      if (wanted != 0u) {
        protocol::CursorShapeRequest request{};
        request.shape_id = wanted;
        (void)session.SendCursorShapeRequest(request);
      }
      // 每秒一行读数：验收要证明"视频 3 fps 时光标仍按 60 Hz 量级在动"。
      if (now_ms - cursor_report_ms >= 1000u) {
        cursor_report_ms = now_ms;
        const CursorClientStats cursor = config.cursor_client->stats();
        if (cursor.rows_received != cursor_rows_seen) {
          cursor_rows_seen = cursor.rows_received;
          const double hz = static_cast<double>(cursor.rows_received - cursor_rows_base) *
                            1000.0 / static_cast<double>(now_ms - cursor_report_base_ms);
          cursor_rows_base = cursor.rows_received;
          cursor_report_base_ms = now_ms;
          std::printf("cursor_rx rows/s=%.1f rows=%llu applied=%llu stale=%llu shapes=%llu "
                      "invalid=%llu cached_req=%llu x=%u y=%u shape_id=%u baked=%d enabled=%d\n",
                      hz,
                      static_cast<unsigned long long>(cursor.rows_received),
                      static_cast<unsigned long long>(cursor.rows_applied),
                      static_cast<unsigned long long>(cursor.rows_stale),
                      static_cast<unsigned long long>(cursor.shapes_received),
                      static_cast<unsigned long long>(cursor.shapes_invalid),
                      static_cast<unsigned long long>(cursor.shape_requests),
                      static_cast<unsigned>(cursor.last_x_norm),
                      static_cast<unsigned>(cursor.last_y_norm),
                      static_cast<unsigned>(cursor.last_shape_id),
                      cursor.cursor_baked ? 1 : 0,
                      cursor.enabled ? 1 : 0);
          std::fflush(stdout);
        }
      }
    }

    // 1.5) 文件互传：每拍给 2 ms 上限。放在 session.Pump 之后、喂帧之前，
    //      这样文件块只会推迟视频一拍，而不会与解码抢同一拍的时间。
    if (bridge != nullptr) {
      bridge->Pump(FileTransferBridge::kPumpBudgetUs);
      if (config.file_manager != nullptr) {
        config.file_manager->Pump();
      }
      // 剪贴板：推本端变化 + 执行 UI 排队的动作。放在文件桥之后，理由同文件：
      // 它只会推迟视频一拍，不会与解码抢同一拍的时间。
      if (config.clipboard != nullptr) {
        config.clipboard->Pump();
      }
    }

    // 2) 弱网复现（--max-recv-kbps）：按欠账睡眠，把**平均**接收速率压到预算附近。
    //    语义要说清：它压的是"本端读取速度"，不是真正的 TCP 窗口整形 —— 每次 Pump 会把
    //    内核缓冲里已到的数据一次读完，所以瞬时吞吐仍可能高于预算，长期平均才收敛。
    //    它不是丢包模拟，也不伪造任何数字：反馈上报的永远是真的收到了多少。
    if (config.max_recv_kbps > 0) {
      const std::uint64_t elapsed_ms = now_ms - start_ms;
      const std::uint64_t consumed = rx_stats().bytes;
      const std::uint64_t allowed_bytes =
          static_cast<std::uint64_t>(config.max_recv_kbps) * 1000ull / 8ull * elapsed_ms / 1000ull;
      if (consumed > allowed_bytes) {
        const std::uint64_t over_bytes = consumed - allowed_bytes;
        const std::uint64_t sleep_ms =
            over_bytes * 8ull / static_cast<std::uint64_t>(config.max_recv_kbps);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(sleep_ms > 100ull ? 100ull : sleep_ms));
      }
    }


    // 多屏：切屏请求走 session.start（协议里 display_id 的既定承载），被控端据此
    // 重建采集。先于输入泵出——用户切屏后第一批点击必须落在已切换的那块屏上。
    if (config.display_target != nullptr) {
      std::uint32_t display_request = 0;
      if (config.display_target->TakePending(&display_request)) {
        protocol::Start switch_start{};
        switch_start.session_id = config.session_id.empty() ? "nycdesk-client" : config.session_id;
        switch_start.role = protocol::Role::Client;
        switch_start.profile = protocol::ProfileId::Office;
        switch_start.display_id = display_request;
        const std::string body = protocol::EncodeStart(switch_start);
        const ByteSpan span = MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        if (!IsOk(channel.SendMessage(span))) {
          config.display_target->MarkPending();  // 忙/终态：下一拍再试，值取最新
        }
      }
    }
    // 主控端音频（schema_rev 29，COL-255）：按钮请求 → 会话线程发 audio_start / audio_stop。
    // 与摄像头同一条纪律：发不出去就挂回去，下一拍重发最新值，不在这里死等。
    if (config.audio_control != nullptr) {
      AudioRequest audio_request;
      if (config.audio_control->TakePending(&audio_request)) {
        Status audio_sent = Status::InvalidArgument;
        if (audio_request.start) {
          const bool loopback = audio_request.source != 0;
          if (loopback && !peer_audio_list_seen) {
            if (loopback_wait_started_ms == 0) {
              loopback_wait_started_ms = now_ms;
            }
            if (now_ms - loopback_wait_started_ms < 3000) {
              config.audio_control->MarkPending();
              audio_sent = Status::Ok;
            } else {
              if (reject_loopback("no_audio_list", protocol::ErrorCode::CapabilityUnsupported,
                                  kLoopbackOldPeer)) {
                loopback_wait_started_ms = 0;
                audio_sent = Status::Ok;
              } else {
                audio_sent = Status::Busy;
              }
            }
          } else if (loopback && !peer_audio_allowed) {
            audio_sent = reject_loopback("not_allowed", protocol::ErrorCode::AudioDenied,
                                         kLoopbackNotAllowed)
                             ? Status::Ok
                             : Status::Busy;
          } else if (loopback && peer_audio_render_count == 0) {
            audio_sent = reject_loopback("no_render", protocol::ErrorCode::CapabilityUnsupported,
                                         kLoopbackNoRender)
                             ? Status::Ok
                             : Status::Busy;
          } else {
            protocol::AudioStart start{};
            start.audio_id = audio_request.audio_id;
            start.kbps = audio_request.kbps;
            // source（PR-2，NYCD-433）：UI 传 0/1（与 wire 值一致），非 0 一律按 Loopback。
            start.source =
                loopback ? protocol::AudioSource::Loopback : protocol::AudioSource::Mic;
            audio_sent = session.SendAudioStart(start);
            if (IsOk(audio_sent)) {
              loopback_wait_started_ms = 0;
              std::printf("audio_start_sent audio_id=%s kbps=%u source=%s\n",
                          start.audio_id.c_str(), static_cast<unsigned>(start.kbps),
                          protocol::AudioSourceName(start.source).data());
              std::fflush(stdout);
            }
          }
        } else if (!audio_active_id.empty()) {
          loopback_wait_started_ms = 0;
          protocol::AudioStop stop{};
          stop.audio_id = audio_active_id;
          audio_sent = session.SendAudioStop(stop);
          if (IsOk(audio_sent)) {
            std::printf("audio_stop_sent audio_id=%s\n", stop.audio_id.c_str());
            std::fflush(stdout);
          }
        } else {
          // 没有起过流：没有可停的设备。本地直接回到 Stopped，**不**发一条带空 id 的 stop
          // （那会被对端判别成 start 或直接被拒，线上多一条永远解释不清的消息）。
          loopback_wait_started_ms = 0;
          config.audio_control->SetStatus(protocol::AudioStreamState::Stopped, {}, {});
          audio_sent = Status::Ok;
        }
        if (!IsOk(audio_sent)) {
          config.audio_control->MarkPending();
        }
      }
    }
    // 被控端外放静音（schema_rev 29）：UI 线程登记、会话线程发出。
    if (config.host_audio_control != nullptr) {
      protocol::HostAudio mute_request{};
      if (config.host_audio_control->TakePending(&mute_request)) {
        if (!IsOk(session.SendHostAudio(mute_request))) {
          config.host_audio_control->MarkPending();
        } else {
          std::printf("host_audio_sent action=%s seq=%u\n",
                      std::string(protocol::HostAudioActionName(mute_request.action)).c_str(),
                      static_cast<unsigned>(mute_request.seq));
          std::fflush(stdout);
        }
      }
    }
    // 隐私屏（schema_rev 12，v1.32）：UI 线程登记、会话线程发出；发不出去挂回去下一拍重发。
    if (config.privacy_screen_control != nullptr) {
      protocol::PrivacyScreen privacy_request{};
      if (config.privacy_screen_control->TakePending(&privacy_request)) {
        if (!IsOk(session.SendPrivacyScreen(privacy_request))) {
          config.privacy_screen_control->MarkPending();
        } else {
          std::printf("privacy_screen_sent seq=%u enabled=%d block_input=%d\n",
                      static_cast<unsigned>(privacy_request.seq),
                      privacy_request.enabled ? 1 : 0,
                      privacy_request.block_input ? 1 : 0);
          std::fflush(stdout);
        }
      }
    }
    // 锁屏远端（schema_rev 12，v1.33）：单程动作，发一条 lock_screen；发不出去挂回去
    // 下一拍重发（同一条请求，不产生新的锁屏意图）。
    if (config.lock_screen_control != nullptr) {
      protocol::LockScreen lock_request{};
      if (config.lock_screen_control->TakePending(&lock_request)) {
        if (!IsOk(session.SendLockScreen(lock_request))) {
          config.lock_screen_control->MarkPending();
        } else {
          std::printf("lock_screen_sent seq=%u\n",
                      static_cast<unsigned>(lock_request.seq));
          std::fflush(stdout);
        }
      }
    }
    // 解锁服务（schema_rev 14，v1.35）：查 SCM 真值 / 启停被控端 SYSTEM 服务；UI 线程
    // 登记、会话线程发出；发不出去挂回去下一拍重发（同一意图，不产生新 seq）。
    if (config.unlock_service_control != nullptr) {
      protocol::UnlockServiceGet get_request{};
      protocol::UnlockServiceSet set_request{};
      bool is_set = false;
      if (config.unlock_service_control->TakePending(&get_request, &set_request, &is_set)) {
        const Status sent = is_set ? session.SendUnlockServiceSet(set_request)
                                   : session.SendUnlockServiceGet(get_request);
        if (!IsOk(sent)) {
          config.unlock_service_control->MarkPending();
        } else {
          const std::uint32_t seq = is_set ? set_request.seq : get_request.seq;
          std::printf("unlock_service_sent action=%s seq=%u enabled=%d\n",
                      is_set ? "set" : "get", static_cast<unsigned>(seq),
                      is_set && set_request.enabled ? 1 : 0);
          std::fflush(stdout);
        }
      }
    }
    // 远程解锁（schema_rev 14，v1.36）：每拍先清 35s 超时，再取待发请求；发送失败挂回去
    // 下一拍重发（同一 seq 与口令），发送成功立刻擦掉本拍局部副本里的口令（wire body 已在
    // SendUnlock 内部擦掉）。
    if (config.unlock_control != nullptr) {
      config.unlock_control->ExpirePending(now_ms);
      protocol::Unlock unlock_request{};
      if (config.unlock_control->TakePending(&unlock_request, now_ms)) {
        if (!IsOk(session.SendUnlock(unlock_request))) {
          config.unlock_control->MarkPending(std::move(unlock_request));
        } else {
          std::printf("unlock_sent seq=%u\n", static_cast<unsigned>(unlock_request.seq));
          std::fflush(stdout);
          SecureZeroString(&unlock_request.password);
        }
      }
    }
    // 画面开关（schema_rev 36，NYCD-433 任务 B）：会话页 lane 驱动，UI 线程登记、
    // 会话线程发出；忙就挂回去下一拍重发最新值。video_enable 没有应答消息 ——
    // 「对端收到了吗」由这条连接自己保证（发了 = 走了会话通道）。
    if (config.video_enable_control != nullptr) {
      bool enable_request = true;
      std::string enable_detail;
      if (config.video_enable_control->TakePending(&enable_request, &enable_detail)) {
        protocol::VideoEnable message{};
        message.enabled = enable_request;
        message.detail = enable_detail;
        if (IsOk(session.SendVideoEnable(message))) {
          std::printf("video_enable_sent enabled=%d\n", enable_request ? 1 : 0);
          std::fflush(stdout);
        } else {
          config.video_enable_control->MarkPending();
        }
      }
    }
    if (config.camera_control != nullptr) {
    // 摄像头由 UI 按钮驱动：这里只把请求送出去。发不出去（通道忙）就挂回去，
    // 下一拍重发最新值 —— 与切屏同一条纪律，不在这里死等。
    CameraRequest camera_request;
    if (config.camera_control->TakePending(&camera_request)) {
      Status camera_sent = Status::Ok;
      if (camera_request.start) {
        if (camera_decoder_owner.decoder == nullptr) {
          // 建不起来也要回一条状态，否则界面停在「正在启动」等超时。
          media::VideoDecoder* raw_camera_decoder = nullptr;
          const Status created_camera_decoder =
              media::CreateVideoDecoder(decoder_config, &raw_camera_decoder);
          if (!IsOk(created_camera_decoder) || raw_camera_decoder == nullptr) {
            std::printf("camera_decoder ok=0 reason=%s\n", StatusName(created_camera_decoder));
            std::fflush(stdout);
          } else {
            camera_decoder_owner.decoder = raw_camera_decoder;
          }
        }
        protocol::CameraStart request{};
        request.camera_id = camera_request.camera_id;
        request.width = camera_request.width;
        request.height = camera_request.height;
        request.fps = camera_request.fps;
        request.kbps = camera_request.kbps;
        camera_requested_id = request.camera_id;
        camera_sent = session.SendCameraStart(request);
        if (IsOk(camera_sent)) {
          camera_start_sent_ms = NowMs(clock);
          LogCameraStartSent(request);
        }
      } else {
        const protocol::CameraStop stop = MakeCameraStop(camera_last_state, camera_requested_id);
        if (stop.camera_id.empty()) {
          // 还没收到过 camera_state、起流也没带 id：没有可用的判别键，发出去只会被对端
          // 解码器丢掉（空 camera_id 不成立）。本地按已停处理，不留一条永远重试的请求。
          std::printf("camera_stop_skipped reason=no_camera_id\n");
          std::fflush(stdout);
          camera_sent = Status::Ok;
        } else {
          camera_sent = session.SendCameraStop(stop);
          if (IsOk(camera_sent)) {
            std::printf("camera_stop_sent camera_id=%s\n", stop.camera_id.c_str());
            std::fflush(stdout);
          }
        }
      }
      if (!IsOk(camera_sent)) {
        config.camera_control->MarkPending();
      }
    }
  }
  // 运行时输入注入：会话存活期间把 UI 线程入队的输入以裸 JSON session.input 发给 host。
    // 未挂载 injector（CLI / 一次性会话）时整段空跑，既有行为完全不变。
    if (config.injector != nullptr) {
      bool drained = true;
      protocol::Input pending{};
      while (config.injector->Peek(&pending)) {
        const std::string body = protocol::EncodeInput(pending);
        const ByteSpan span =
            MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        const Status sent = channel.SendMessage(span);
        if (sent == Status::Busy) {
          drained = false;
          break;  // 队列满：保留队首（seq 不变），下一拍再试。
        }
        if (!IsOk(sent)) {
          drained = false;
          break;  // 通道关闭等终态：不在会话线程里死等。
        }
        config.injector->Pop();
        // 记下发出去的那一条：ack 回来时用它算往返（seq 由 InputInjector 分配，这里才知道时刻）。
        input_sent_at[pending.seq] = clock.NowUs();
        if (input_sent_at.size() > 128u) {
          input_sent_at.erase(input_sent_at.begin());
        }
      }
      // 兜底复位：队列排空后补发一条 ReleaseAll（详见 InputInjector::DropOldestSafe 段3）。
      // drained 只是快速路径；Take 内部在锁内再要求队列为空，避免「判定排空」与「取
      // ReleaseAll」之间被 UI 线程插入更小 seq 的事件，导致 host 判 stale。未排空则留到下一拍。
      if (drained) {
        protocol::Input release{};
        if (config.injector->TakeReleaseAllIfPending(&release)) {
          const std::string body = protocol::EncodeInput(release);
          const ByteSpan span =
              MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
          if (!IsOk(channel.SendMessage(span))) {
            config.injector->MarkReleaseAllPending();  // 通道忙：放回请求，下一拍重试。
          }
        }
      }
  // 文本通道：与输入队列**各自独立**地驱动（文本不参与输入的丢弃/ReleaseAll 语义）。
  // 同样保留队首不弹出，等下一拍重试——文本丢一次就是永久缺字。
  //
  // 但不能越过仍在队列里的按键帧：两条通道的投递粒度不同，越过的结果是「先上屏、后落键」，
  // 被控端看到的就是两个字符（上屏一份 + 按键一份）。输入队列排空才允许发文本，
  // 这一条是**顺序**约束，不是时间约束。
  protocol::Text pending_text{};
  while (config.injector->TextMayProceed() && config.injector->PeekText(&pending_text)) {
        const std::string body = protocol::EncodeText(pending_text);
        const ByteSpan span =
            MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        if (!IsOk(channel.SendMessage(span))) {
          break;  // 忙或终态：保留队首，下一拍再试。
        }
        config.injector->PopText();
      }
    }
    // 桌面端录像（NYCD-499）：等首个 IDR 时按节拍重发 keyframe_request(Recovery)。
    // Recovery 免 host 侧 500ms 合并窗退避（idr_gate），周期 GOP 不够保证秒级起录。
    if (config.recording_control != nullptr) {
      for (int32_t kind = 0; kind < 2; ++kind) {
        const std::shared_ptr<media::H264Recorder> recorder =
            config.recording_control->recorder(kind);
        if (recorder == nullptr) {
          continue;
        }
        bool send_request = false;
        if (recorder->PollKeyframeRequest(now_ms, &send_request) && send_request) {
          const std::uint8_t stream_id = kind == 0 ? kDesktopStreamId : kCameraStreamId;
          (void)session.SendKeyframeRequest(protocol::KeyframeReason::Recovery, 0, stream_id);
        }
      }
    }
    std::vector<std::uint8_t> assembled;
    protocol::MediaHeader header{};
    while (session.TakeFrame(kDirectionHostToClient, &assembled, &header)) {
      const ByteSpan annexb = MakeSpan(assembled.data(), assembled.size());
      const std::uint64_t pts_us = static_cast<std::uint64_t>(header.timestamp_ms) * 1000ull;
      const int trace_keyframe =
          (header.flags & static_cast<std::uint16_t>(
                             1u << static_cast<unsigned>(protocol::MediaFlags::Keyframe))) != 0
              ? 1
              : 0;
      // 桌面端录像：**解码前**旁路（完整 Annex-B + keyframe 位 + stream_id 都在手上，
      // 不重编码、不依赖本路解码器是否存在）。放在 stream 1 分支之前：摄像头未建解码器
      // 时也要能录。
      if (config.recording_control != nullptr) {
        const std::shared_ptr<media::H264Recorder> recorder =
            config.recording_control->ForStream(header.stream_id);
        if (recorder != nullptr) {
          recorder->OfferFrame(assembled.data(), assembled.size(), trace_keyframe != 0,
                               clock.NowUs());
        }
      }
      if (header.stream_id == 1) {
        // 第二路流（摄像头）：独立解码器，独立计数。没有摄像头解码器（未请求）时直接丢，
        // 绝不能送进桌面解码器 —— 那会把桌面参考链打断，表现是「开了摄像头桌面就花屏」。
        if (camera_decoder_owner.decoder == nullptr) {
          continue;
        }
        Status camera_status = camera_decoder_owner.decoder->Decode(annexb, pts_us);
        for (int retry = 0; camera_status == Status::Busy && retry < 100; ++retry) {
          drain_camera_decoded();
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          camera_status = camera_decoder_owner.decoder->Decode(annexb, pts_us);
        }
        if (!IsOk(camera_status)) {
          ++camera_decode_errors;
          continue;
        }
        camera_bytes += annexb.size;
        drain_camera_decoded();
        if (config.camera_frames > 0 && camera_frames_done >= config.camera_frames) {
          camera_finished = true;
          break;
        }
        continue;
      }
      Status decoded_status = decoder.Decode(annexb, pts_us);
      for (int retry = 0; decoded_status == Status::Busy && retry < 100; ++retry) {
        drain_decoded(trace_keyframe != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        decoded_status = decoder.Decode(annexb, pts_us);
      }
      if (!IsOk(decoded_status)) {
        if (decode_errors == 0) {
          std::fprintf(stderr, "client: 首次解码失败（%s），frame_id=%u size=%zu\n",
                       StatusName(decoded_status), header.frame_id, annexb.size);
        }
        ++decode_errors;
        continue;
      }
      drain_decoded(trace_keyframe != 0);
      if ((has_frame_target && frames_done >= config.frames) || size_mismatch ||
          quality_unsupported) {
        break;
      }
    }
    // 第三路流（麦克风，schema_rev 24 / 播放 schema_rev 29）：**单独一路**排空。
    // 它的包头 stream_id 恒为 3（session.kAudioStreamId），所以只能从 kDirectionHostAudio
    // 取 —— 从 host_to_client 取永远拿不到一帧，而症状恰恰是「界面说正在播放，什么也听不到」。
    while (session.TakeFrame(kDirectionHostAudio, &assembled, &header)) {
      audio_client.OnFrame(header.frame_id, assembled.data(), assembled.size(),
                           header.duration_ms);
      if (config.audio_loopback) {
        // CLI 判据（PR-2，NYCD-433）：--audio-loopback 时统计收到的解码音频帧，
        // 「synthetic loopback → wire → 解码」的端到端证据（没有播放后端也计数）。
        ++audio_rx_frames;
      }
    }
    // 播放设备在播的中途被拔掉/切走：渲染线程已经停了，但会话层只有这一拍能知道。
    // 不查这一步的表现是「界面一直显示正在播放」，而且再点一次也起不来（playing_ 还是 true）。
    if (audio_client.Poll() && config.audio_control != nullptr) {
      config.audio_control->SetStatus(protocol::AudioStreamState::Error,
                                      audio_client.last_error_code(),
                                      audio_client.last_error_message());
    }
    if (size_mismatch || quality_unsupported) {
      break;
    }
    if (channel.state() == transport::ChannelState::Closed && !has_frame_target) {
      // 计时模式下对端主动结束会话（例如 host 崩溃/被杀）没有继续等下去的意义。
      std::fprintf(stderr, "client: 通道已关闭（已收 %llu 帧）\n",
                   static_cast<unsigned long long>(frames_done));
      break;
    }
    if (channel.state() == transport::ChannelState::Closed && frames_done < config.frames) {
      std::fprintf(stderr, "client: 通道在收满前已关闭（已收 %llu/%u 帧）\n",
                   static_cast<unsigned long long>(frames_done), config.frames);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  // 循环退出时若还有未收口的切换窗（例如被 --receive-sec 预算截断），
  // 仍然打印它 —— 一条"没测到首帧"的样本要留在报告里，不能被静默丢掉。
  close_viewport_window();

  // 桌面端录像（NYCD-499）：会话结束/取消/断链时把两路录制器收尾（取消等待中的录制，
  // 或封装已录部分），有界等待写线程完成，避免 .part 残留或半写文件。
  if (config.recording_control != nullptr) {
    const std::uint64_t shutdown_us = clock.NowUs();
    for (int32_t kind = 0; kind < 2; ++kind) {
      const std::shared_ptr<media::H264Recorder> recorder =
          config.recording_control->recorder(kind);
      if (recorder != nullptr) {
        recorder->Shutdown(shutdown_us, 5000);
      }
    }
  }

  // 主动关摄像头：被控端的设备是独占资源，客户端退出必须让它立刻释放。
  if (camera_streaming && !camera_last_state.camera_id.empty()) {
    // 只在真的在推流且知道具体设备时发 stop：camera_id 必填（判别键），
    // 空 id 会让这条消息在线上根本不成立。设备释放还有被控端会话结束这条兜底。
    protocol::CameraStop stop{};
    stop.camera_id = camera_last_state.camera_id;
    stop.detail = "client closing";
    (void)session.SendCameraStop(stop);
    camera_streaming = false;
  }
  if (camera_decoder_owner.decoder != nullptr) {
    (void)camera_decoder_owner.decoder->Flush();
    drain_camera_decoded();
    std::printf(
        "camera_rx frames=%llu bytes=%llu first_frame_ms=%llu decode_errors=%llu state=%.*s "
        "width=%u height=%u fps=%u kbps=%u\n",
        static_cast<unsigned long long>(camera_frames_done),
        static_cast<unsigned long long>(camera_bytes),
        static_cast<unsigned long long>(camera_first_frame_ms),
        static_cast<unsigned long long>(camera_decode_errors),
        static_cast<int>(protocol::CameraStreamStateName(camera_last_state.state).size()),
        protocol::CameraStreamStateName(camera_last_state.state).data(),
        static_cast<unsigned>(camera_last_state.width),
        static_cast<unsigned>(camera_last_state.height),
        static_cast<unsigned>(camera_last_state.fps),
        static_cast<unsigned>(camera_last_state.kbps));
    std::fflush(stdout);
  }

  // Flush 可能再吐出一帧（MF 的 1 帧延迟），别把它丢掉。
  if (IsOk(decoder.Flush())) {
    drain_decoded(false);
  }

  const std::uint64_t elapsed_ms = NowMs(clock) - start_ms;
  const double fps = elapsed_ms > 0 ? static_cast<double>(frames_done) * 1000.0 /
                                          static_cast<double>(elapsed_ms)
                                    : 0.0;
  const media::VideoRecvStats rx = stream_rx_stats(kDesktopStreamId);
  const transport::ChannelStats rx_channel = channel.stats();
  std::printf(
      "video_rx frames=%llu bytes=%llu fps=%.1f keyframes=%llu dropped=%llu drop_overflow=%llu "
      "drop_timeout=%llu drop_mismatch=%llu drop_stream=%llu lost=%llu late_dropped=%llu "
      "superseded=%llu decode_errors=%llu assemble_errors=%llu reconnects=%llu "
      "frame_gap_p50_ms=%u frame_gap_p95_ms=%u frame_gap_max_ms=%u frame_gap_samples=%llu\n",
      static_cast<unsigned long long>(frames_done), static_cast<unsigned long long>(rx.bytes), fps,
      static_cast<unsigned long long>(rx.keyframes), static_cast<unsigned long long>(rx.dropped),
      static_cast<unsigned long long>(rx.dropped_overflow),
      static_cast<unsigned long long>(rx.dropped_timeout),
      static_cast<unsigned long long>(rx.dropped_mismatch),
      static_cast<unsigned long long>(rx.dropped_stream),
      static_cast<unsigned long long>(rx.lost),
      static_cast<unsigned long long>(rx.late_dropped),
      static_cast<unsigned long long>(rx.superseded),
      static_cast<unsigned long long>(decode_errors),
      static_cast<unsigned long long>(rx.assemble_errors),
      static_cast<unsigned long long>(rx_channel.reconnects),
      PercentileMs(frame_gaps_ms, 50.0), PercentileMs(frame_gaps_ms, 95.0),
      frame_gaps_ms.empty() ? 0u : *std::max_element(frame_gaps_ms.begin(), frame_gaps_ms.end()),
      static_cast<unsigned long long>(frame_gaps_ms.size()));
  std::fflush(stdout);
  log::Event rx_event("video.rx");
  rx_event.Role("client")
      .Transport(config.tls.enabled ? "tls" : "tcp")
      .Number("elapsed_s", static_cast<double>(elapsed_ms) / 1000.0)
      .Count("frames", frames_done)
      .Count("bytes", rx.bytes)
      .Number("fps", fps)
      .Count("keyframes", rx.keyframes)
      .Count("dropped", rx.dropped)
      .Count("drop_overflow", rx.dropped_overflow)
      .Count("drop_timeout", rx.dropped_timeout)
      .Count("drop_mismatch", rx.dropped_mismatch)
      .Count("drop_stream", rx.dropped_stream)
      .Count("decode_errors", decode_errors)
      .Count("assemble_errors", rx.assemble_errors)
      .Count("reconnects", rx_channel.reconnects)
      .Count("receive_errors", rx_channel.receive_errors)
      .Count("send_rejected", rx_channel.send_rejected)
      .Count("timeouts", rx_channel.timeouts);
  event_sink.Write(rx_event);

  if (!config.reference_bmp.empty() && frames_done > 0 && !size_mismatch &&
      !quality_unsupported) {
    std::printf("video_quality psnr_y_db=%.2f ssim_y=%.4f non_black_ratio=%.4f\n",
                media::PsnrY(quality), media::SsimY(quality), media::NonBlackRatioY(quality));
    std::fflush(stdout);
  }

  if (!config.save_frame.empty() && config.save_frame_last && !last_frame.empty()) {
    media::DecodedFrame frame{};
    frame.data = last_frame.data();
    frame.size = last_frame.size();
    frame.stride = last_stride;
    frame.width = last_width;
    frame.height = last_height;
    frame.format = last_format;
    const Status written = write_frame(frame, config.save_frame);
    if (!IsOk(written)) {
      std::fprintf(stderr, "client: 写最后一帧 BMP %s 失败（%s）\n", config.save_frame.c_str(),
                   StatusName(written));
      save_error = true;
    }
  }

  protocol::Bye bye;
  bye.code = "video_done";
  const std::string encoded = protocol::EncodeBye(bye);
  const ByteSpan bye_span =
      MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size());
  Status sent = channel.SendMessage(bye_span);
  for (int retry = 0; sent == Status::Busy && retry < 50; ++retry) {
    (void)channel.Tick(NowMs(clock));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    sent = channel.SendMessage(bye_span);
  }
  // Bye 发出后先排空接收侧再关：TCP 在「接收缓冲还有未读数据时 close」会发 RST，
  // 连同在途的 Bye 一起丢掉，host 侧会记成 IoError（长稳里表现为 host 非 0 退出）。
  // 视频模式下接收缓冲里必然还有在途帧，所以这里不能只 Tick 一次。
  const std::uint64_t bye_ms = NowMs(clock);
  while (NowMs(clock) - bye_ms < 300) {
    (void)channel.Tick(NowMs(clock));
    while (channel.PollMessage(&incoming) == Status::Ok) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  channel.Close();
  const char* done_code = nullptr;
  if (size_mismatch) {
    done_code = "SIZE_MISMATCH";
  } else if (quality_unsupported) {
    done_code = "QUALITY_UNSUPPORTED";
  } else if (save_error) {
    done_code = "SAVE_FRAME_FAILED";
  } else if (has_frame_target && frames_done < config.frames) {
    done_code = "FRAME_SHORTFALL";
  } else if (frames_done == 0 && decode_errors > 0) {
    done_code = "DECODE_FAILED";
  }
  log::Event done("session.done");
  done.Role("client")
      .Transport(config.tls.enabled ? "tls" : "tcp")
      .SessionId(config.session_id)
      .Count("frames", frames_done)
      .Count("decode_errors", decode_errors);
  if (done_code != nullptr) {
    done.ErrorCode(done_code);
  }
  event_sink.Write(done);

  if (size_mismatch) {
    return Status::InvalidArgument;
  }
  if (quality_unsupported) {
    return Status::NotSupported;
  }
  if (save_error) {
    return Status::IoError;
  }
  if (has_frame_target && frames_done < config.frames) {
    return Status::Timeout;
  }
  if (frames_done == 0 && decode_errors > 0) {
    return Status::Internal;
  }
  if (loopback_rejected) {
    return Status::NotSupported;
  }
  return Status::Ok;
}

}  // namespace

Status WaitForSessionOpen(transport::Channel& channel, Clock& clock, std::uint32_t timeout_ms) {
  const std::uint64_t start_ms = NowMs(clock);
  while (channel.state() != transport::ChannelState::Open) {
    const Status ticked = channel.Tick(NowMs(clock));
    if (ticked == Status::PinMismatch || ticked == Status::ChainIncomplete) {
      // 身份类错误是**终态**：退避重连只会把它洗成"连接超时"（NYCD-34 的教训）。
      std::fprintf(stderr, "client: 对端身份校验失败（%s），停止重连\n", StatusName(ticked));
      return ticked;
    }
    if (channel.state() == transport::ChannelState::Closed) {
      std::fprintf(stderr, "client: 通道已关闭，无法开始会话\n");
      return Status::IoError;
    }
    if (NowMs(clock) - start_ms > timeout_ms) {
      std::fprintf(stderr, "client: 等待连接超时\n");
      return Status::Timeout;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return Status::Ok;
}

Status RunClient(const ClientConfig& config) {
  SteadyClock clock;
  log::EventSink event_sink(std::cout);
  // 配置错在拨号前就拦下：TLS 开着却没有 pin 等于"加密但不验身份"，
  // 那不是能靠重试变好的问题，也不该悄悄退回明文。
  // 会话 pin 自方案 §P1 起可选：配了码就是"另一头"认证，两头都不空才放行；
  // 两头都空仍然在这里被拒（加密但不验身份比明文更危险）。
  transport::SessionTlsConfig tls = config.tls;
  if (SrpRequired(config.srp_code)) {
    // 码在手上 = 这一次真的会拿它去 SRP。这一位只能在"确实会跑配对"时置起：
    // 按界面上有没有输入框来置，会让"没码的空会话"看起来是安全的。
    tls.srp_authenticates = true;
  }
  const std::string_view tls_error = transport::SessionTlsConfigError(tls);
  if (!tls_error.empty()) {
    std::fprintf(stderr, "client: %.*s\n", static_cast<int>(tls_error.size()), tls_error.data());
    return Status::InvalidArgument;
  }
  const transport::Endpoint endpoint = config.endpoint;
  const std::uint32_t connect_timeout_ms = config.channel.connect_timeout_ms;
  const auto on_peer_pin = config.on_peer_pin;
  const transport::RelayEndpoint relay = config.relay;
  // 直连与中继在"谁先说话"上不同：中继要先过票据前导，配上了才轮到 TLS。
  // 但两边的结果都是"一条已验身份的加密流"，所以后面一行代码都不用改。
  std::unique_ptr<Channel> channel;
  LinkKind link = LinkKind::kDirect;
  LinkFacts linked;
  // 打洞优先（NYCD-158）：成功就省掉中继那一整跳，失败不影响下面任何一条路。
  // 失败原因由回调自己打了 `p2p_path=udp_failed …`，这里只留一行归属清楚的记录。
  bool punched = false;
  if (config.udp_punch) {
    std::unique_ptr<transport::Socket> punched_stream;
    std::string punch_reason;
    LinkFacts punch_facts;
    const Status punch_status =
        config.udp_punch(nullptr, &punched_stream, &punch_reason, &punch_facts);
    if (IsOk(punch_status) && punched_stream != nullptr) {
      transport::Socket* raw = nullptr;
      transport::SessionTlsInfo punched_info;
      // 窗口是 first_byte_ms 而不是 handshake_ms：本端打通的那一刻，对端可能还在它自己的
      // 打洞预算里（CI 实测差 9 秒）。用一次"自工作量"的握手窗口去等一个还在打洞的对端，
      // 结果必然是超时 —— 错 pin 就是这样被洗成 Timeout 的（NYCD-250）。
      const Status punched_tls = DialSessionOverPunchedUdp(
          std::move(punched_stream), tls, config.budget.first_byte_ms, &raw, &punched_info);
      if (on_peer_pin && !punched_info.peer_pin.empty()) {
        on_peer_pin(punched_info.peer_pin);
      }
      if (IsOk(punched_tls) && raw != nullptr) {
        // 两端用同一组键（见 link_info.hpp）：复核时可以直接拿这行与宿主
        // `session_link=udp local=… remote=…` 对地址，不必再猜"打洞成功"是相对谁而言。
        std::printf("%s session=%s\n", FormatPunchPath(punch_facts).c_str(),
                    config.session_id.c_str());
        std::fflush(stdout);
        channel = transport::MakeConnectedChannel(std::unique_ptr<transport::Socket>(raw),
                                                  config.channel, clock);
        punched = true;
        link = LinkKind::kUdp;
        linked = std::move(punch_facts);
      } else {
        // 身份类失败不许换下一级（COL-38/COL-40，NYCD-34 的老病）。直连/中继会用同一份
        // pin 配置再失败一次，用户最终看到的是超时——安全错误被重试洗掉了。
        if (punched_tls == Status::PinMismatch || punched_tls == Status::ChainIncomplete ||
            punched_tls == Status::NotSupported || punched_tls == Status::InvalidArgument) {
          return punched_tls;
        }
        std::fprintf(stderr, "client: 打洞通道上的会话 TLS 握手失败（%s），改走下一级\n",
                     StatusName(punched_tls));
      }
    } else if (punch_status != Status::Timeout && punch_status != Status::NotFound &&
               punch_status != Status::Busy) {
      // Busy = 信令链路重连中，这一刻问不到：不是打洞失败，不写成回落原因。
      std::printf("path=udp_fallback reason=%s\n",
                  punch_reason.empty() ? StatusName(punch_status) : punch_reason.c_str());
      std::fflush(stdout);
    }
  }
  // punched 时 channel 已经是一条已验身份的加密流，下面两条拨号分支都不该再跑。
  if (!punched && relay.configured()) {
    // 中继模式不走 channel 自己的重拨：那张票已经用掉了，重拨只会被中继按 replay
    // 拒掉，把"授权过期"伪装成"网络抖动"。这里建链一次就交给 Connected 通道，
    // 断链即 Closed 返回调用方换票重来（见 ClientConfig::relay_refresh 的注释）。
    auto live = std::make_shared<transport::RelayEndpoint>(relay);
    transport::Socket* raw = nullptr;
    transport::SessionTlsInfo relayed_info;
    const Status relayed = transport::DialSessionWithRefresh(endpoint, live.get(), config.relay_refresh,
                                                             config.relay_retry, tls, connect_timeout_ms, &raw,
                                                             &relayed_info);
    if (on_peer_pin && !relayed_info.peer_pin.empty()) {
      on_peer_pin(relayed_info.peer_pin);
    }
    if (!IsOk(relayed) || raw == nullptr) {
      std::fprintf(stderr, "client: 中继建链失败（%s）\n", StatusName(relayed));
      return IsOk(relayed) ? Status::IoError : relayed;
    }
    channel = transport::MakeConnectedChannel(std::unique_ptr<transport::Socket>(raw), config.channel, clock);
  } else if (!punched) {
    auto dial = [endpoint, connect_timeout_ms, tls, relay, on_peer_pin](transport::Socket** out) -> Status {
      transport::SessionTlsInfo info;
      const Status status = transport::DialSessionOrRelay(endpoint, relay, tls, connect_timeout_ms, out, &info);
      // 成功与失败都报：失败时它是"对方实际出示的是谁"，那正是错 pin 唯一的出路（NYCD-118）。
      if (on_peer_pin && !info.peer_pin.empty()) {
        on_peer_pin(info.peer_pin);
      }
      return status;
    };
    channel = transport::MakeMessageChannel(dial, config.channel, clock);
  }

  // 与宿主同一份格式（link_info.hpp）：主控端日志也必须能独立回答"这次是不是 UDP"。
  // 直连/中继的 remote 就是拨号目标；本端地址这一层拿不到（平台 Socket 不暴露），
  // 所以留空写 unknown —— 不拿回环或 0.0.0.0 冒充。
  if (!punched) {
    link = relay.configured() ? LinkKind::kRelay : LinkKind::kDirect;
    if (relay.configured()) {
      linked.remote = std::string(relay.host) + ":" + std::to_string(static_cast<unsigned>(relay.port));
    } else if (endpoint.host[0] != 0) {
      linked.remote = std::string(endpoint.host) + ":" + std::to_string(static_cast<unsigned>(endpoint.port));
    }
  }
  std::printf("%s\n", FormatSessionLink(link, linked).c_str());
  std::fflush(stdout);
  // 同一份结论也交给壳（NYCD-178）：桌面「详情」要写"这次走的是直连/打洞/中继"，
  // 而只有这一层知道真相（申请了中继但服务器没给票时，壳按配置猜会写错）。
  if (config.on_link) {
    config.on_link(link, linked);
  }

  if (config.oversize_probe) {
    // 反证：超过上限的载荷必须被**本地**拒收（不是发出去让对端崩）。
    const std::size_t size = static_cast<std::size_t>(config.channel.max_message_bytes) + 1u;
    std::vector<std::uint8_t> oversize(size, 0x5A);
    // 先等链路建起来，否则 SendMessage 会因为在 Connecting 而入队/被拒，测不出真实路径。
    for (int round = 0; round < 200 && channel->state() != transport::ChannelState::Open; ++round) {
      (void)channel->Tick(NowMs(clock));
    }
    const Status sent = channel->SendMessage(MakeSpan(oversize.data(), oversize.size()));
    if (sent != Status::InvalidArgument) {
      std::fprintf(stderr, "oversize: 期望 InvalidArgument，实际 %s\n", StatusName(sent));
      return Status::Internal;
    }
    std::printf("{\"oversize\":\"rejected\",\"limit\":%u,\"probe\":%zu}\n",
                static_cast<unsigned>(config.channel.max_message_bytes), size);
    std::fflush(stdout);
    channel->Close();
    return Status::Ok;
  }

  // E2：配对先于一切业务消息（含视频与 Input）。只有验过 M2 才打印 srp_ok，
  // 否则直接退出，避免「以为连上了」的脚本把未认证会话当成成功。
  if (SrpRequired(config.srp_code)) {
    // 码在**本端**先规范化并判格式：否则一个手滑的码会走成"SRP 协议错误"，
    // 而真正的解释是"你给的不是码"。两侧用同一套规范化（nycdesk/common/pair_code.hpp）。
    const std::string code = NormalizePairCode(config.srp_code);
    if (code.empty()) {
      std::fprintf(stderr, "client: --code 不是合法的配对码（8 位字母数字，或 6 位数字）\n");
      return Status::InvalidArgument;
    }
    const SrpOutcome outcome = RunClientHandshake(*channel, clock, code, config.budget.auth_ms);
    if (outcome == SrpOutcome::PinMismatch) {
      // 先于 srp_failed 返回：语义是"身份不对"，不是"配对超时/配对码错"。
      return Status::PinMismatch;
    }
    if (outcome == SrpOutcome::ChainIncomplete) {
      return Status::ChainIncomplete;
    }
    // 有码却没拿到 challenge（AuthDowngrade）走 FailHandshake：它打 srp_failed
    // code=AUTH_FAILED reason=SRP_DOWNGRADE、写 auth.failed 事件并**关掉通道**。
    // 以前这里对这种顺序放行（srp=not_required），那等于让一次未认证的会话继续跑（R-12）。
    if (outcome != SrpOutcome::Ok) {
      return FailHandshake(*channel, outcome, "client", config.tls.enabled ? "tls" : "tcp",
                           event_sink);
    }
    std::printf("srp_ok method=%s group=%s role=client\n", kSrpMethod, kSrpGroup);
    std::fflush(stdout);
    log::Event started("session.start");
    started.Role("client").Transport(config.tls.enabled ? "tls" : "tcp").SessionId(config.session_id);
    event_sink.Write(started);
  }

  // 文件互传模式（schema_rev 21）：--send-file / --recv-dir 是显式请求。
  // 与视频接收同时给出时**不再互斥**：那条组合走 RunVideoClient，文件通道由它内部
  // 建的桥挂在同一条会话上 —— 互斥的老口径只能测"纯传文件"，测不到"传文件时画面
  // 卡不卡"。纯文件（不带视频参数）仍然走一次性模式，行为与以前逐字节相同。
  const bool wants_file = !config.send_file.empty() || !config.recv_dir.empty();
  const bool wants_video = config.frames > 0 || config.receive_sec > 0;
  if (wants_file && !wants_video) {
    return RunFileClient(config, *channel, clock);
  }

  // P1-5 会话端到端：收帧模式与 Input 回声模式互斥（--frames / --receive-sec 明确要求视频接收）。
  if (config.frames > 0 || config.receive_sec > 0 ||
      (config.request_camera && config.camera_frames > 0)) {
    return RunVideoClient(config, *channel, clock);
  }

  const std::uint64_t start_ms = NowMs(clock);
  SessionReadySignal ready(config.on_session_ready);
  std::vector<std::uint64_t> sent_us(config.count, 0);
  RttSamples rtt;
  std::uint32_t next_to_send = 0;
  std::uint32_t received = 0;
  std::uint32_t expected_seq = 0;
  bool ordered = true;
  // 会话通道上"不是本探针回包"的流量（NYCD-150）。三类分开记：
  // media = 视频/摄像头分片；known_push = 今天已知的 JSON 推送；unknown = 没人认领的。
  std::uint32_t skipped_media = 0;
  std::uint32_t skipped_known_push = 0;
  std::uint32_t skipped_unknown = 0;
  constexpr std::uint32_t kMaxUnknownSkipsLogged = 3;

  while (received < config.count) {
    const std::uint64_t now_ms = NowMs(clock);
    if (now_ms - start_ms > config.timeout_ms) {
      // 超时时把"跳过了多少条"一起说：一条都没跳过却超时，是回包没来；跳过了很多条，
      // 是对端在推别的东西（或回包被淹掉了）。两种情况的下一步动作完全不同。
      std::fprintf(stderr, "client: 超时（已收 %u/%u，跳过 media=%u known=%u unknown=%u）\n",
                   received, config.count, skipped_media, skipped_known_push, skipped_unknown);
      return Status::Timeout;
    }
    const Status ticked = channel->Tick(now_ms);
    if (ticked == Status::PinMismatch || ticked == Status::ChainIncomplete) {
      // 身份类错误是**终态**，不是链路抖动：channel 的退避重连会一直重试到整体超时，
      // 用户最后只会看到"连接超时"，把"证书不匹配/链不完整"这个真实原因彻底埋掉。
      std::fprintf(stderr, "client: 对端身份校验失败（%s），停止重连\n", StatusName(ticked));
      return ticked;
    }
    if (!IsOk(ticked) && ticked != Status::Timeout) {
      // Tick 的 IoError 在重连场景里是正常中间态（channel 会自己重试），只有终态才致命。
      if (channel->state() == transport::ChannelState::Closed) {
        std::fprintf(stderr, "client: 通道已关闭（%s）\n", StatusName(ticked));
        return ticked;
      }
    }

    // 补足在途窗口。
    // 回声路径也要报「已建立」：`nycdesk_connect_tls` 这类非常驻会话走的就是这里
    // （见 ffi 的 config.receive_sec 分支），不报的话壳永远等不到握手结果。
    if (channel->state() == transport::ChannelState::Open) {
      ready.Fire();
    }

    while (next_to_send < config.count && next_to_send - received < kMaxInFlight) {
      // 探针**不许是输入**（CREW.md 硬规则）：这里原来发的是真实 `Key A` 的输入消息，
      // 宿主一旦带着真实注入后端起来，这个探针就会往用户当前的焦点窗口里打一个 a
      // （2026-11-30「幽灵 a」事故的一条路径）。改成查「远程解锁服务真值」：
      // 客户端发 UNLOCK_SERVICE_GET(22)、宿主回 UNLOCK_SERVICE_STATE(24) 并回显 seq，
      // 一次问答照样证明控制通道双向可用，而且**不产生任何注入**。
      protocol::UnlockServiceGet message{};
      message.action = protocol::ControlAction::UnlockServiceGet;
      message.seq = next_to_send;
      const std::string encoded = protocol::EncodeUnlockServiceGet(message);
      const Status sent = channel->SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
      if (sent == Status::Busy) {
        break;  // 队列满：下一拍再试（Busy 的正常反应，不是错误）
      }
      if (!IsOk(sent)) {
        std::fprintf(stderr, "client: 发送失败（%s）\n", StatusName(sent));
        return sent;
      }
      sent_us[next_to_send] = clock.NowUs();
      ++next_to_send;
    }

    std::vector<std::uint8_t> incoming;
    while (true) {
      const Status polled = channel->PollMessage(&incoming);
      if (polled == Status::NotFound) {
        break;
      }
      if (!IsOk(polled)) {
        std::fprintf(stderr, "client: 接收失败（%s）\n", StatusName(polled));
        return polled;
      }
      const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());
      protocol::UnlockServiceState reply{};
      if (!protocol::DecodeUnlockServiceState(body, &reply)) {
        // 会话通道是**共用**的：媒体分片（视频/摄像头）与各种 JSON 推送都会混进同一个 rx
        // 队列。它们不是本探针的回包，**跳过并计数**即可。
        //
        // 为什么这条判据必须是"未知就跳过"而不是白名单（NYCD-150，2026-12-05 现场）：
        // 白名单只认得"今天存在的那几种推送"。宿主一建立会话就无条件发首帧
        // （`video_tx_frames == 0`），那条 1220 字节的关键帧分片（20 字节包头 + 1200 载荷）
        // 只要比回包先到，整轮就被判成 `Internal` —— 现场表现为 CLI 退出、
        // 桌面壳停在"握手/心跳/IO 未在约定时间完成"。协议新增任何一条推送都会重演一遍，
        // 而失败点与真正的原因（"这条不是给我的"）离得很远。未知 = 跳过并计数。
        if (media::LooksLikeMediaPacket(ByteSpan{incoming.data(), incoming.size()})) {
          // 媒体分片单独记一笔：它证明"这一轮确实有视频在共用通道上"，
          // 是排障时把"宿主在推视频"与"别的推送"分开的唯一证据。
          ++skipped_media;
        } else if (protocol::LooksLikeUnlockServiceState(body)) {
          // action 是本探针的回包、字段却解不出来（截断/类型错）：这一条**确实**是给我们
          // 的坏消息，必须当场说清楚，不能被"未知就跳过"洗成一次超时。
          std::fprintf(stderr, "client: 探针回包损坏（%zu 字节，action 对但字段不合法）\n",
                       incoming.size());
          return Status::Internal;
        } else if (protocol::LooksLikeInputStats(body) || protocol::LooksLikeInputAck(body) ||
                   protocol::LooksLikeSessionControl(body) || protocol::LooksLikeLockState(body) ||
                   protocol::LooksLikeViewportAck(body)) {
          // 今天已知的推送：与改前同一口径跳过，但单独计数 —— 它们与"真未知"在排障时
          // 是两件事（前者说明对端在正常工作，后者说明有人加了一条没人认领的推送）。
          ++skipped_known_push;
        } else {
          ++skipped_unknown;
          if (skipped_unknown <= kMaxUnknownSkipsLogged) {
            // 只打前几条：未知推送若是每条都打，长会话的 stderr 会被灌满，
            // 真故障反而被埋掉（与宿主诊断行的节流同一理由）。
            std::fprintf(stderr, "client: 跳过非回包消息（%zu 字节，已跳过 %u 条）\n",
                         incoming.size(), skipped_unknown);
          }
        }
        continue;
      }
      if (reply.seq != expected_seq) {
        ordered = false;
        std::fprintf(stderr, "client: 顺序错乱（期望 seq=%u，实际 %u）\n", expected_seq, reply.seq);
      }
      if (static_cast<std::size_t>(reply.seq) < sent_us.size()) {
        rtt.Add(sent_us[reply.seq], clock.NowUs());
      }
      ++expected_seq;
      ++received;
      if (received == config.count) {
        break;
      }
    }
  }

  const transport::ChannelStats stats = channel->stats();
  if (skipped_media + skipped_known_push + skipped_unknown > 0) {
    // 一行收口：这一轮在共用通道上**绕过**了多少条非回包消息。没有这一行，
    // "跳过了"与"根本没收到"在日志里是同一种静默。
    std::fprintf(stderr, "client: 本轮跳过非回包消息 media=%u known=%u unknown=%u\n",
                 skipped_media, skipped_known_push, skipped_unknown);
  }
  std::printf(
      "{\"client\":\"done\",\"sent\":%u,\"received\":%u,\"ordered\":%s,"
      "\"rtt_us\":{\"p50\":%u,\"p95\":%u,\"max\":%u},\"reconnects\":%llu,\"timeouts\":%llu,"
      "\"skipped_media\":%u,\"skipped_unknown\":%u}\n",
      next_to_send, received, ordered ? "true" : "false", rtt.Percentile(0.50), rtt.Percentile(0.95),
      rtt.Percentile(1.0), static_cast<unsigned long long>(stats.reconnects),
      static_cast<unsigned long long>(stats.timeouts), skipped_media, skipped_unknown);
  std::fflush(stdout);
  log::Event done("session.done");
  done.Role("client")
      .Transport(config.tls.enabled ? "tls" : "tcp")
      .SessionId(config.session_id)
      .Count("sent", next_to_send)
      .Count("received", received)
      .Count("ordered", ordered ? 1u : 0u)
      .Count("rtt_p50_us", rtt.Percentile(0.50))
      .Count("rtt_p95_us", rtt.Percentile(0.95))
      .Count("rtt_max_us", rtt.Percentile(1.0))
      .Count("reconnects", stats.reconnects)
      .Count("timeouts", stats.timeouts)
      .Count("receive_errors", stats.receive_errors)
      .Count("send_rejected", stats.send_rejected)
      .Count("skipped_media", skipped_media)
      .Count("skipped_unknown", skipped_unknown);
  event_sink.Write(done);
  channel->Close();
  if (!ordered) {
    return Status::Internal;
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// FileTransferBridge（声明见 client_runner.hpp）
//
// 一句话：它是"常驻会话里的文件通道"。两个状态机本身与网络无关，差别只在谁泵它们、
// 以及**谁来回答**对端的 offer —— 一次性模式用目录策略，桌面模式必须问用户。
// ---------------------------------------------------------------------------

namespace {

std::string BaseNameOf(const std::string& path) {
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

FileTransferBridge::FileTransferBridge(std::string peer_label) : peer_label_(std::move(peer_label)) {}

FileTransferBridge::~FileTransferBridge() = default;

void FileTransferBridge::set_event_sink(std::function<void(const Event&)> sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  event_sink_ = std::move(sink);
}

void FileTransferBridge::Emit(Event event) {
  std::function<void(const Event&)> sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    sink = event_sink_;
  }
  if (!sink) {
    return;
  }
  try {
    sink(event);
  } catch (...) {
    // 事件出口是调用方的代码：它抛异常不该把会话带走。
  }
}

std::uint32_t FileTransferBridge::IdFor(std::string_view transfer_id, bool create) {
  const std::string key(transfer_id);
  // 空 id 不可寻址：给它分配一个 UI id 会让"暂停/取消"落到一条不存在的任务上，
  // 而失败信息是"没有这条在途任务"—— 看起来像功能坏了，其实是这条任务本来就没有 id。
  if (key.empty()) {
    return kNoTransferId;
  }
  const auto found = transfer_to_id_.find(key);
  if (found != transfer_to_id_.end()) {
    return found->second;
  }
  if (!create) {
    return kNoTransferId;
  }
  const std::uint32_t id = next_id_++;
  transfer_to_id_.emplace(key, id);
  id_to_transfer_[id] = key;
  return id;
}

std::string FileTransferBridge::TransferIdFor(std::uint32_t id) const {
  const auto found = id_to_transfer_.find(id);
  return found == id_to_transfer_.end() ? std::string() : found->second;
}

void FileTransferBridge::WireReceiver() {
  if (!receiver_) {
    return;
  }
  receiver_->set_progress_handler([this](std::uint64_t received, std::uint64_t total) {
    std::uint32_t id = kNoTransferId;
    std::string peer;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      id = active_recv_id_;
      peer = peer_label_;
    }
    Event event;
    event.kind = EventKind::kProgress;
    event.outgoing = false;
    event.id = id;
    event.transferred = received;
    event.total = total;
    event.peer = std::move(peer);
    Emit(std::move(event));
  });
  receiver_->set_result_handler([this](const FileReceiveResult& result) {
    std::uint32_t id = kNoTransferId;
    std::string peer;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      id = active_recv_id_;
      active_recv_id_ = kNoTransferId;
      peer = peer_label_;
    }
    Event event;
    event.kind = EventKind::kResult;
    event.outgoing = false;
    event.id = id;
    event.total = result.size;
    event.transferred = result.size;
    event.name = result.name;
    event.path = result.path;
    event.sha256_hex = result.sha256_hex;
    event.resume_from = result.resume_from;
    event.peer = std::move(peer);
    event.outcome = result.ok ? Outcome::kReceived : Outcome::kFailed;
    if (!result.ok) {
      event.detail = result.error;
    }
    Emit(std::move(event));
  });
}

FileTransferBridge::FileChannelConfigFactory MakeFileChannelFactory(
    transport::Endpoint endpoint, transport::SessionTlsConfig tls) {
  return [endpoint, tls](const protocol::FileChannel& announce, FileChannelClientConfig* out) {
    if (out == nullptr || !announce.available || announce.port == 0 || announce.token.empty()) {
      return false;
    }
    // 独立文件通道的协议握手只有一次性令牌、没有宿主身份证明；空 pin 的 TLS 会接受任意
    // 证书，主动 MITM 可拿 hello 里的令牌连真宿主（与 Android F-03 同一条判据）。
    // 只有会话本身是 TLS 且钉了宿主身份才拨这条通道，否则退回已由 SRP 认证的会话内文件族。
    if (!tls.enabled || tls.peer_spki_pin_sha256_hex.empty()) {
      return false;
    }
    out->host = endpoint.host;
    out->port = announce.port;
    out->tls = tls;
    out->tls.srp_authenticates = false;  // 文件通道没有 SRP，认证只能靠 pin
    out->token = announce.token;
    // 交互式接收：offer 先挂起等用户点（与 rev 21 的桌面语义一致）。
    out->policy.enabled = false;
    out->max_tasks = announce.max_tasks == 0 ? kFileChannelMaxTasks : announce.max_tasks;
    out->max_bytes = announce.max_bytes == 0 ? kFileMaxBytes : announce.max_bytes;
    return true;
  };
}

void FileTransferBridge::Attach(PeerSession& session, transport::Channel& channel, Clock& clock) {
  if (attached_) {
    return;
  }
  attached_ = true;
  session_ = &session;
  channel_ = &channel;
  clock_ = &clock;
  // 公告宽限从**这一刻**算：公告是宿主在会话认证之后立刻发的，而用户/CLI 的第一次
  // 发送可能比它更早（CLI 的 --send-file 就在 Attach 之后一行）。
  {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_ms_ = clock.NowUs() / 1000u;
  }
  // 文件走自己的分级队列：与视频/输入共用一条 Channel，但让路策略由 SendQueue 负责。
  out_ = std::make_unique<transport::SendQueue>(channel, clock, transport::SendQueueConfig{});
  sender_ = std::make_unique<FileTransferSender>(*out_, clock);
  // 默认拒绝：offer 先挂起等用户决定。用"禁用策略的接收端"来表达拒绝，
  // 是因为拒绝的格式与日志都该由那个状态机统一负责，而不是这里手拼一条 file_reject。
  FileReceivePolicy policy;
  policy.enabled = false;
  receiver_ = std::make_unique<FileTransferReceiver>(*out_, clock, policy);
  WireReceiver();

  sender_->set_progress_handler([this](std::uint64_t sent, std::uint64_t total) {
    std::uint32_t id = kNoTransferId;
    std::string name;
    std::string peer;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      id = active_send_id_;
      name = sender_ ? sender_->name() : std::string();
      peer = peer_label_;
    }
    Event event;
    event.kind = EventKind::kProgress;
    event.outgoing = true;
    event.id = id;
    event.name = std::move(name);
    event.transferred = sent;
    event.total = total;
    event.peer = std::move(peer);
    Emit(std::move(event));
  });
  sender_->set_result_handler([this](const FileSendResult& result) {
    std::uint32_t id = kNoTransferId;
    std::string peer;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      id = active_send_id_;
      active_send_id_ = kNoTransferId;
      peer = peer_label_;
    }
    Event event;
    event.kind = EventKind::kResult;
    event.outgoing = true;
    event.id = id;
    event.name = result.name;
    event.total = result.size;
    event.transferred = result.size;
    event.sha256_hex = result.sha256_hex;
    event.peer = std::move(peer);
    event.outcome = result.ok ? Outcome::kSent : Outcome::kFailed;
    if (!result.ok) {
      event.detail = result.error;
    }
    Emit(std::move(event));
  });

  // 六条消息：offer 先经过桥（要问用户），其余直接交给两个状态机。
  session.SetFileOfferHandler([this](const protocol::FileOffer& offer) { HandleOffer(offer); });
  session.SetFileAcceptHandler([this](const protocol::FileAccept& accept) {
    if (sender_) {
      sender_->OnAccept(accept);
    }
  });
  session.SetFileRejectHandler([this](const protocol::FileReject& reject) {
    if (sender_) {
      sender_->OnReject(reject);
    }
  });
  session.SetFileChunkHandler([this](const protocol::FileChunk& chunk) {
    if (receiver_) {
      receiver_->OnChunk(chunk);
    }
  });
  session.SetFileDoneHandler([this](const protocol::FileDone& done) {
    if (receiver_) {
      receiver_->OnDone(done);
    }
  });
  session.SetFileCancelHandler([this](const protocol::FileCancel& cancel) {
    if (sender_) {
      sender_->OnCancel(cancel);
    }
    if (receiver_) {
      receiver_->OnCancel(cancel);
    }
  });
  // file_get 的失败回包（成功时对端发的是 file_offer，不走这里）。
  session.SetFileGetResponseHandler(
      [this](const protocol::FileGet& failure) { HandleGetFailure(failure); });
}

void FileTransferBridge::HandleOffer(const protocol::FileOffer& offer) {
  std::uint32_t id = kNoTransferId;
  bool reject_cancelled_get = false;
  {
    // 文件通道的 offer 来自它自己的工作线程，所以这里必须加锁；Emit 自己会再取一次锁，
    // 因此锁必须在 Emit 之前释放（std::mutex 不可重入）。
    std::lock_guard<std::mutex> lock(mutex_);
    const bool matches_pending_get =
        pending_get_id_ != kNoTransferId && offer.direction == "host_to_client" &&
        offer.name == BaseNameOf(pending_get_path_);
    if (matches_pending_get && pending_get_cancelled_) {
      // 用户在 offer 到达前就取消了：把这条 offer 拒掉，不再弹给界面。
      pending_get_id_ = kNoTransferId;
      pending_get_path_.clear();
      pending_get_deadline_ms_ = 0;
      pending_get_cancelled_ = false;
      reject_cancelled_get = true;
    } else if (matches_pending_get) {
      // 把这条 offer 认领成"我点的那份下载"：id 与 file_get 请求同一个，后续进度/结局
      // 都按它找；调用方 accept 时也用这个 id。
      id = pending_get_id_;
      transfer_to_id_[offer.transfer_id] = id;
      id_to_transfer_[id] = offer.transfer_id;
      pending_get_id_ = kNoTransferId;
      pending_get_path_.clear();
      pending_get_deadline_ms_ = 0;
      pending_offers_.push_back(PendingOffer{id, offer});
    } else {
      id = IdFor(offer.transfer_id, true);
      pending_offers_.push_back(PendingOffer{id, offer});
    }
  }
  if (reject_cancelled_get) {
    if (file_channel_ != nullptr && file_channel_->connected()) {
      (void)file_channel_->RejectOffer(offer.transfer_id);
    } else if (receiver_) {
      receiver_->OnOffer(offer);  // 禁用策略 → 立刻回 file_reject(Denied)
    }
    return;
  }
  Event event;
  event.kind = EventKind::kIncoming;
  event.outgoing = false;
  event.id = id;
  event.name = offer.name;
  event.total = offer.size;
  event.peer = peer_label_;
  Emit(std::move(event));
}

void FileTransferBridge::EmitGetFailure(std::uint32_t id, const std::string& path,
                                        const std::string& detail) {
  Event event;
  event.kind = EventKind::kResult;
  event.outgoing = false;
  event.id = id;
  event.name = BaseNameOf(path);
  event.outcome = Outcome::kFailed;
  event.detail = detail;
  event.peer = peer_label_;
  Emit(std::move(event));
}

void FileTransferBridge::HandleGetFailure(const protocol::FileGet& failure) {
  std::uint32_t id = kNoTransferId;
  std::string path;
  bool cancelled = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_get_id_ == kNoTransferId) {
      return;
    }
    id = pending_get_id_;
    path = pending_get_path_;
    cancelled = pending_get_cancelled_;
    pending_get_id_ = kNoTransferId;
    pending_get_path_.clear();
    pending_get_deadline_ms_ = 0;
    pending_get_cancelled_ = false;
  }
  if (cancelled) {
    return;
  }
  std::string detail = failure.error_code;
  if (!failure.message.empty()) {
    detail += detail.empty() ? failure.message : ": " + failure.message;
  }
  if (detail.empty()) {
    detail = "file_get failed";
  }
  EmitGetFailure(id, path, detail);
}

std::uint32_t FileTransferBridge::RequestSend(std::string path, std::string target_dir,
                                              std::string name_override) {
  if (path.empty()) {
    return kNoTransferId;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = RequestKind::kSend;
  request.id = next_id_++;
  request.text = std::move(path);
  request.target_dir = std::move(target_dir);
  request.name = std::move(name_override);
  const std::uint32_t id = request.id;
  requests_.push_back(std::move(request));
  return id;
}

std::uint32_t FileTransferBridge::RequestGet(std::string path, std::uint64_t offset) {
  if (path.empty()) {
    return kNoTransferId;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = RequestKind::kGet;
  request.id = next_id_++;
  request.text = std::move(path);
  request.offset = offset;
  const std::uint32_t id = request.id;
  requests_.push_back(std::move(request));
  return id;
}

bool FileTransferBridge::RequestAccept(std::uint32_t id, std::string directory) {
  if (id == kNoTransferId || directory.empty()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = RequestKind::kAccept;
  request.id = id;
  request.text = std::move(directory);
  requests_.push_back(std::move(request));
  return true;
}

bool FileTransferBridge::RequestReject(std::uint32_t id) {
  if (id == kNoTransferId) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = RequestKind::kReject;
  request.id = id;
  requests_.push_back(std::move(request));
  return true;
}

bool FileTransferBridge::RequestCancel(std::uint32_t id) {
  if (id == kNoTransferId) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = RequestKind::kCancel;
  request.id = id;
  requests_.push_back(std::move(request));
  return true;
}

bool FileTransferBridge::waiting_for_file_channel() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!announce_grace_done_) {
    return true;  // 公告还在路上
  }
  return file_channel_announced_ && file_channel_ != nullptr && !file_channel_->connected() &&
         !file_channel_->failed();
}

bool FileTransferBridge::busy() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !requests_.empty() || active_send_id_ != kNoTransferId || active_recv_id_ != kNoTransferId ||
         !pending_offers_.empty() ||
         (pending_get_id_ != kNoTransferId && !pending_get_cancelled_);
}

FileTransferBridge::Event FileTransferBridge::MakeResultEvent(Outcome outcome, std::uint32_t id,
                                                              bool outgoing, std::string name,
                                                              std::uint64_t total,
                                                              std::string detail) const {
  Event event;
  event.kind = EventKind::kResult;
  event.outcome = outcome;
  event.id = id;
  event.outgoing = outgoing;
  event.name = std::move(name);
  event.total = total;
  event.detail = std::move(detail);
  event.peer = peer_label_;
  return event;
}

void FileTransferBridge::ApplyRequest(Request request) {
  switch (request.kind) {
    case RequestKind::kSend: {
      // 文件通道已连上：字节走那条连接。UI 的 id 先记下来，状态第一次到达时再绑定
      // （transfer_id 由文件通道的工作线程生成，这里拿不到）。
      if (file_channel_ != nullptr && file_channel_->connected()) {
        std::string name = request.name.empty() ? BaseNameOf(request.text) : request.name;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          pending_send_id_ = request.id;
          pending_send_name_ = name;
        }
        const Status offered =
            file_channel_->Offer(request.text, 0, request.target_dir, request.name);
        if (!IsOk(offered)) {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_send_id_ == request.id) {
              pending_send_id_ = kNoTransferId;
              pending_send_name_.clear();
            }
          }
          Emit(MakeResultEvent(Outcome::kFailed, request.id, true, request.text, 0,
                               std::string("无法发送：") + std::string(StatusName(offered))));
          return;
        }
        Event event;
        event.kind = EventKind::kProgress;
        event.outgoing = true;
        event.id = request.id;
        event.name = std::move(name);
        event.peer = peer_label_;
        Emit(std::move(event));
        return;
      }
      if (!sender_) {
        return;
      }
      if (sender_->active()) {
        Emit(MakeResultEvent(Outcome::kFailed, request.id, true,
                             request.name.empty() ? BaseNameOf(request.text) : request.name, 0,
                             "已有发送在进行"));
        return;
      }
      sender_->Reset();
      const Status offered = sender_->Offer(request.text, FileDirection::ClientToHost, 0,
                                            request.target_dir, request.name);
      if (!IsOk(offered)) {
        // 打不开文件是最常见的一种失败（源文件被移走/权限），必须带着原文回到界面。
        Emit(MakeResultEvent(Outcome::kFailed, request.id, true, request.text, 0,
                             std::string("无法发送：") + std::string(StatusName(offered))));
        return;
      }
      // 把状态机托管的 transfer_id 绑到请求时分配的 id 上：后续 accept/chunk/done 都按它找。
      {
        std::lock_guard<std::mutex> lock(mutex_);
        transfer_to_id_[sender_->transfer_id()] = request.id;
        id_to_transfer_[request.id] = sender_->transfer_id();
        active_send_id_ = request.id;
      }
      Event event;
      event.kind = EventKind::kProgress;
      event.outgoing = true;
      event.id = request.id;
      event.name = sender_->name();
      event.peer = peer_label_;
      Emit(std::move(event));
      return;
    }
    case RequestKind::kGet: {
      if (session_ == nullptr) {
        EmitGetFailure(request.id, request.text, "文件通道未挂载");
        return;
      }
      protocol::FileGet get{};
      get.path = request.text;
      get.offset = request.offset;
      get.reply = false;
      // 先登记再发：回环上对端可能在本线程从 SendFileGet 返回之前就把 offer 送回来，
      // 晚一步登记的话 HandleOffer 认不出这是 file_get 的应答，会当成陌生 offer 弹给界面。
      {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_get_id_ = request.id;
        pending_get_path_ = request.text;
        pending_get_deadline_ms_ =
            clock_ != nullptr ? clock_->NowUs() / 1000u + kFileGetOfferTimeoutMs : 0;
        pending_get_cancelled_ = false;
      }
      const Status sent = session_->SendFileGet(get);
      if (!IsOk(sent)) {
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (pending_get_id_ == request.id) {
            pending_get_id_ = kNoTransferId;
            pending_get_path_.clear();
            pending_get_deadline_ms_ = 0;
            pending_get_cancelled_ = false;
          }
        }
        EmitGetFailure(request.id, request.text,
                       std::string("无法请求下载：") + std::string(StatusName(sent)));
        return;
      }
      Event event;
      event.kind = EventKind::kProgress;
      event.outgoing = false;
      event.id = request.id;
      event.name = BaseNameOf(request.text);
      event.peer = peer_label_;
      Emit(std::move(event));
      return;
    }
    case RequestKind::kAccept: {
      protocol::FileOffer offer{};
      bool found = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = pending_offers_.begin(); it != pending_offers_.end(); ++it) {
          if (it->id != request.id) {
            continue;
          }
          offer = it->offer;
          pending_offers_.erase(it);
          found = true;
          break;
        }
        if (found) {
          active_recv_id_ = request.id;
        }
      }
      if (!found) {
        return;
      }
      if (file_channel_ != nullptr && file_channel_->connected()) {
        if (!file_channel_->AcceptOffer(offer.transfer_id, request.text)) {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (active_recv_id_ == request.id) {
              active_recv_id_ = kNoTransferId;
            }
          }
          Emit(MakeResultEvent(Outcome::kFailed, request.id, false, offer.name, offer.size,
                               "无法接收：文件通道拒绝或已达并行上限"));
        }
        return;
      }
      // 每次接受都用"这次的目标目录"新建接收端：策略是构造时定死的，
      // 而用户选的目录是这一次的事（策略对象上改不了，也不该改）。
      FileReceivePolicy policy;
      policy.enabled = true;
      policy.directory = request.text;
      receiver_ = std::make_unique<FileTransferReceiver>(*out_, *clock_, policy);
      WireReceiver();
      receiver_->OnOffer(offer);
      return;
    }
    case RequestKind::kReject: {
      protocol::FileOffer offer{};
      bool found = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = pending_offers_.begin(); it != pending_offers_.end(); ++it) {
          if (it->id != request.id) {
            continue;
          }
          offer = it->offer;
          pending_offers_.erase(it);
          found = true;
          break;
        }
      }
      if (!found) {
        return;
      }
      if (file_channel_ != nullptr && file_channel_->connected()) {
        (void)file_channel_->RejectOffer(offer.transfer_id);
      } else if (receiver_) {
        receiver_->OnOffer(offer);  // 禁用策略 → 立刻回 file_reject(Denied)
      }
      Emit(MakeResultEvent(Outcome::kDeclined, request.id, false, offer.name, offer.size));
      return;
    }
    case RequestKind::kCancel: {
      std::string transfer_id;
      bool cancel_sender = false;
      bool cancel_receiver = false;
      bool cancel_pending_get = false;
      std::string pending_get_name;
      protocol::FileOffer pending_offer{};
      bool has_pending_offer = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        transfer_id = TransferIdFor(request.id);
        cancel_sender = active_send_id_ == request.id && sender_ != nullptr && sender_->active();
        cancel_receiver = active_recv_id_ == request.id && receiver_ != nullptr;
        if (pending_get_id_ == request.id) {
          // offer 还没到：先记下取消，晚到的 offer 会被直接拒掉（见 HandleOffer）。
          pending_get_cancelled_ = true;
          cancel_pending_get = true;
          pending_get_name = BaseNameOf(pending_get_path_);
        }
        for (auto it = pending_offers_.begin(); it != pending_offers_.end(); ++it) {
          if (it->id == request.id) {
            pending_offer = it->offer;
            pending_offers_.erase(it);
            has_pending_offer = true;
            break;
          }
        }
      }
      if (has_pending_offer) {
        if (file_channel_ != nullptr && file_channel_->connected()) {
          (void)file_channel_->RejectOffer(pending_offer.transfer_id);
        } else if (receiver_) {
          receiver_->OnOffer(pending_offer);  // 禁用策略 → 立刻回 file_reject(Denied)
        }
      }
      if (cancel_pending_get) {
        Event event;
        event.kind = EventKind::kResult;
        event.outcome = Outcome::kCancelled;
        event.id = request.id;
        event.name = pending_get_name;
        event.peer = peer_label_;
        Emit(std::move(event));
        return;
      }
      if (has_pending_offer) {
        Event event;
        event.kind = EventKind::kResult;
        event.outcome = Outcome::kCancelled;
        event.id = request.id;
        event.name = pending_offer.name;
        event.peer = peer_label_;
        Emit(std::move(event));
        return;
      }
      if (file_channel_ != nullptr && file_channel_->connected()) {
        if (!transfer_id.empty()) {
          (void)file_channel_->Cancel(transfer_id);
        }
        Emit(MakeResultEvent(Outcome::kCancelled, request.id, false));
        return;
      }
      if (cancel_sender) {
        sender_->Cancel("user cancelled");
      }
      if (cancel_receiver) {
        receiver_->CancelLocal("user cancelled");
      }
      Emit(MakeResultEvent(Outcome::kCancelled, request.id, false));
      return;
    }
  }
}

void FileTransferBridge::Pump(std::uint64_t budget_us) {
  if (!attached_ || shutting_down_ || clock_ == nullptr) {
    return;
  }
  // 公告到了就起一次文件通道（拨号在它自己的线程上，不占会话线程）。
  {
    bool start = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      start = file_channel_announced_ && !file_channel_started_;
    }
    if (start) {
      StartFileChannel();
    }
  }
  const std::uint64_t start_us = clock_->NowUs();
  // file_get 等 offer 的超时：对端不支持 file_get 时它什么都不回，不在这里收口就会永远转圈。
  {
    std::uint32_t timed_out_id = kNoTransferId;
    std::string timed_out_path;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (pending_get_id_ != kNoTransferId && !pending_get_cancelled_ &&
          pending_get_deadline_ms_ != 0 && start_us / 1000u >= pending_get_deadline_ms_) {
        timed_out_id = pending_get_id_;
        timed_out_path = pending_get_path_;
        pending_get_id_ = kNoTransferId;
        pending_get_path_.clear();
        pending_get_deadline_ms_ = 0;
      }
    }
    if (timed_out_id != kNoTransferId) {
      EmitGetFailure(timed_out_id, timed_out_path, "被控端没有回应 file_get（可能不支持或已断线）");
    }
  }
  // 文件通道已公告但还没连上：**先别把发送请求落到会话通道上**。
  // 为什么必须等：公告与连接之间隔着一次拨号（TLS + hello），而用户点发送往往就在这几十
  // 毫秒里。落到会话通道上的后果是"文件确实传过去了，但走的是画面那条链路" —— 功能看起来
  // 正常，而这条通道存在的理由（不占画面带宽）被悄悄绕过了。
  // 等有上限：拨号失败/被拒时 5 秒后照常退回会话内文件族，不让用户一直等。
  bool wait_for_file_channel = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t now_ms = start_us / 1000u;
    // 第一段：公告还在路上。只对第一次发送生效（见 kFileChannelAnnounceGraceMs）。
    if (!announce_grace_done_) {
      if (file_channel_announced_ || now_ms - attached_ms_ >= kFileChannelAnnounceGraceMs) {
        announce_grace_done_ = true;
      } else {
        wait_for_file_channel = true;
      }
    }
    // 第二段：公告到了、正在拨号。上限 5 秒，拨号失败/被拒就照常退回会话内文件族。
    if (!wait_for_file_channel) {
      if (file_channel_announced_ && file_channel_ != nullptr && !file_channel_->connected() &&
          !file_channel_->failed()) {
        if (file_channel_wait_ms_ == 0) {
          file_channel_wait_ms_ = now_ms;
        }
        wait_for_file_channel = now_ms - file_channel_wait_ms_ < 5000u;
      } else {
        file_channel_wait_ms_ = 0;
      }
    }
  }
  for (;;) {
    Request request;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (requests_.empty()) {
        break;
      }
      if (wait_for_file_channel && (requests_.front().kind == RequestKind::kSend ||
                                    requests_.front().kind == RequestKind::kGet)) {
        break;  // 留在队列里，下一拍再看
      }
      request = std::move(requests_.front());
      requests_.pop_front();
    }
    ApplyRequest(std::move(request));
    if (clock_->NowUs() - start_us >= budget_us) {
      return;
    }
  }
  if (sender_ && sender_->active()) {
    (void)sender_->Pump();
    if (clock_->NowUs() - start_us >= budget_us) {
      return;
    }
  }
  if (out_) {
    (void)out_->Pump();
  }
}

void FileTransferBridge::set_file_channel_factory(FileChannelConfigFactory factory) {
  std::lock_guard<std::mutex> lock(mutex_);
  file_channel_factory_ = std::move(factory);
}

void FileTransferBridge::OnFileChannel(const protocol::FileChannel& announce) {
  std::lock_guard<std::mutex> lock(mutex_);
  file_channel_announce_ = announce;
  // 不可用（端口绑不上/令牌生成失败）时**不**起连接：退回会话内文件族。
  file_channel_announced_ = announce.available && announce.port != 0 && !announce.token.empty();
}

bool FileTransferBridge::file_channel_active() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return file_channel_ != nullptr && file_channel_->connected();
}

void FileTransferBridge::set_rate_limit(std::uint64_t bytes_per_second) {
  std::lock_guard<std::mutex> lock(mutex_);
  rate_limit_bps_ = bytes_per_second;
  if (file_channel_ != nullptr) {
    file_channel_->set_rate_limit(bytes_per_second);
  }
}

bool FileTransferBridge::RequestPause(std::uint32_t id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_channel_ == nullptr || id == kNoTransferId) {
    return false;
  }
  const auto found = id_to_transfer_.find(id);
  if (found == id_to_transfer_.end()) {
    return false;
  }
  return file_channel_->Pause(found->second);
}

bool FileTransferBridge::RequestResume(std::uint32_t id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_channel_ == nullptr || id == kNoTransferId) {
    return false;
  }
  const auto found = id_to_transfer_.find(id);
  if (found == id_to_transfer_.end()) {
    return false;
  }
  return file_channel_->Resume(found->second);
}

std::vector<FileTask> FileTransferBridge::Tasks() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return file_channel_ != nullptr ? file_channel_->Tasks() : std::vector<FileTask>{};
}

void FileTransferBridge::StartFileChannel() {
  FileChannelConfigFactory factory;
  protocol::FileChannel announce;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    file_channel_started_ = true;
    factory = file_channel_factory_;
    announce = file_channel_announce_;
  }
  FileChannelClientConfig config;
  if (!factory || !factory(announce, &config)) {
    return;
  }
  auto client = std::make_unique<FileChannelClient>();
  client->set_status_sink([this](const FileTask& task) { OnFileTask(task); });
  client->set_receive_result_sink([this](const FileReceiveResult& result) {
    OnFileChannelResult(false, result.name, result.path, result.error, result.ok,
                        result.sha256_hex, result.resume_from);
  });
  client->set_send_result_sink([this](const FileSendResult& result) {
    OnFileChannelResult(true, result.name, std::string(), result.error, result.ok,
                        result.sha256_hex, 0);
  });
  client->set_offer_sink([this](const protocol::FileOffer& offer) { HandleOffer(offer); });
  if (!IsOk(client->Start(config))) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  // 限速在 Start 之后下发：Start 之前 session 还没建，设了也会被构造时清掉。
  client->set_rate_limit(rate_limit_bps_);
  file_channel_ = std::move(client);
}

void FileTransferBridge::OnFileTask(const FileTask& task) {
  if (task.transfer_id.empty()) {
    return;
  }
  // 终态由结果回调负责（它带落盘路径与失败原文）；这里只推"还在动"的那几段。
  if (task.state == protocol::FileTaskState::Done ||
      task.state == protocol::FileTaskState::Failed ||
      task.state == protocol::FileTaskState::Cancelled) {
    return;
  }
  std::uint32_t id = kNoTransferId;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // file_get 的下载任务：文件通道的工作线程可能先报任务状态、后交 offer，这里就把它
    // 绑到 pending get 的 id 上；否则界面会先看到一条 id 不同的进度，offer 到了又换一个 id。
    if (!task.sending && pending_get_id_ != kNoTransferId && !pending_get_cancelled_ &&
        task.name == BaseNameOf(pending_get_path_)) {
      transfer_to_id_[task.transfer_id] = pending_get_id_;
      id_to_transfer_[pending_get_id_] = task.transfer_id;
      id = pending_get_id_;
    } else {
      id = IdFor(task.transfer_id, true);
    }
    // 刚点发送的那一条：状态第一次到达时把 UI 的 id 绑到 transfer_id 上。
    if (task.sending && pending_send_id_ != kNoTransferId && task.name == pending_send_name_) {
      transfer_to_id_[task.transfer_id] = pending_send_id_;
      id_to_transfer_[pending_send_id_] = task.transfer_id;
      id = pending_send_id_;
      pending_send_id_ = kNoTransferId;
      pending_send_name_.clear();
    }
    if (task.sending) {
      active_send_id_ = id;
    } else {
      active_recv_id_ = id;
    }
  }
  Event event;
  event.kind = EventKind::kProgress;
  event.outgoing = task.sending;
  event.id = id;
  event.name = task.name;
  event.transferred = task.transferred;
  event.total = task.total;
  event.rate_bps = task.rate_bps;
  event.paused = task.state == protocol::FileTaskState::Paused;
  event.via_file_channel = true;
  event.peer = peer_label_;
  Emit(std::move(event));
}

void FileTransferBridge::OnFileChannelResult(bool outgoing, const std::string& name,
                                             const std::string& path, const std::string& detail,
                                             bool ok, const std::string& sha256_hex,
                                             std::uint64_t resume_from) {
  std::uint32_t id = kNoTransferId;
  std::uint64_t total = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    id = outgoing ? active_send_id_ : active_recv_id_;
    // 结局事件也要带字节数：界面在"完成"那一行显示的是最终大小，而不是 0/0。
    for (const auto& entry : transfer_to_id_) {
      if (entry.second != id) {
        continue;
      }
      for (const FileTask& task : file_channel_ != nullptr ? file_channel_->Tasks()
                                                           : std::vector<FileTask>{}) {
        if (task.transfer_id == entry.first) {
          total = task.total;
          break;
        }
      }
      break;
    }
    if (outgoing) {
      active_send_id_ = kNoTransferId;
    } else {
      active_recv_id_ = kNoTransferId;
    }
  }
  Event event;
  event.kind = EventKind::kResult;
  event.outgoing = outgoing;
  event.id = id;
  event.name = name;
  event.path = path;
  event.total = total;
  event.transferred = total;
  event.outcome = ok ? (outgoing ? Outcome::kSent : Outcome::kReceived) : Outcome::kFailed;
  event.via_file_channel = true;
  event.sha256_hex = sha256_hex;
  event.resume_from = resume_from;
  if (!ok) {
    event.detail = detail;
  }
  event.peer = peer_label_;
  Emit(std::move(event));
}

void FileTransferBridge::Shutdown(std::string_view reason) {
  if (shutting_down_) {
    return;
  }
  shutting_down_ = true;
  {
    std::uint32_t pending_id = kNoTransferId;
    std::string pending_path;
    bool cancelled = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_id = pending_get_id_;
      pending_path = pending_get_path_;
      cancelled = pending_get_cancelled_;
      pending_get_id_ = kNoTransferId;
      pending_get_path_.clear();
      pending_get_deadline_ms_ = 0;
      pending_get_cancelled_ = false;
    }
    if (pending_id != kNoTransferId && !cancelled) {
      EmitGetFailure(pending_id, pending_path, std::string("会话已结束：") + std::string(reason));
    }
  }
  if (sender_ && sender_->active()) {
    sender_->Cancel(std::string(reason));
  }
  std::uint32_t recv_id = kNoTransferId;
  std::string recv_transfer_id;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    recv_id = active_recv_id_;
    if (recv_id != kNoTransferId) {
      recv_transfer_id = TransferIdFor(recv_id);
    }
  }
  if (receiver_ && recv_id != kNoTransferId) {
    protocol::FileCancel cancel;
    cancel.transfer_id = recv_transfer_id;
    cancel.reason = std::string(reason);
    receiver_->OnCancel(cancel);
  }
  if (file_channel_ != nullptr) {
    // 不能持 bridge 锁 join：worker 线程此刻可能正为回调等这把锁。
    file_channel_->Stop();
  }
  if (session_ != nullptr) {
    // 会话结束：把六条消息的接线摘掉，避免会话对象之后（若有）再回调到这里。
    session_->SetFileOfferHandler(nullptr);
    session_->SetFileAcceptHandler(nullptr);
    session_->SetFileRejectHandler(nullptr);
    session_->SetFileChunkHandler(nullptr);
    session_->SetFileDoneHandler(nullptr);
    session_->SetFileCancelHandler(nullptr);
    session_->SetFileGetResponseHandler(nullptr);
  }
  if (out_) {
    (void)out_->Pump();
  }
}

}  // namespace session
}  // namespace nycdesk
