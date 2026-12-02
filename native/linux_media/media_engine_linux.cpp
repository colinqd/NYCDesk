// Linux 媒体引擎实现。装配关系与「谁决定什么」见 media_engine_linux.hpp 的文件头。
//
// 平台层的边界（tools/ci/boundary_check.py 规则②）：本文件**不直接 include**
// black_frame.hpp / capture_ladder.hpp —— 那两个头经 media/interfaces.hpp 传递进来
// （CaptureRequest/MediaStats 就定义在它里面）。规则要的是「不许把判据下沉/复制」，
// 所以本文件对它们只做**调用**：判黑用 BlackFrameDetector，阈值用 LadderPolicy 的字段，
// 没有一行属于自己的阈值、防抖窗口或连黑计数。

#include "media_engine_linux.hpp"

#include <array>
#include <cstdio>
#include <memory>
#include <new>
#include <vector>

#include "encoder_openh264.hpp"
#include "frame_scaler_cpu.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/media/encoder.hpp"
#include "platform_caps.hpp"
#include "input_xtest.hpp"
#include "x11_capture.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

constexpr std::uint64_t kRateWindowUs = 1'000'000;
constexpr std::size_t kRateRingSize = 120;  // 120 帧 > 1s@60fps，够覆盖统计窗口

}  // namespace

struct LinuxMediaEngine::Impl {
  Impl() : ladder_policy() {}

  // 缩放后端：X11 没有「拷一块矩形并重采样」的等价调用，所以这里自己做（见头文件）。
  media::CpuFrameScaler scaler;

  X11CaptureBackend capture;
  // 注入后端与捕获各自持一条 X 连接：Xlib 的连接不是线程安全的，两条连接让
  // 「抓帧线程」与「注入线程」互不阻塞（宿主目前同线程，但这条边界不该由调用顺序决定）。
  XTestInputBackend input;
  SteadyClock clock;
  BlackFrameDetector detector;  // 默认配置；判据全在 common
  LadderPolicy ladder_policy;   // 只取 black_frames_to_fallback 这一条阈值
  std::unique_ptr<media::VideoEncoder> encoder;
  media::EncoderConfig encoder_config;
  media::MediaConfig config;
  std::uint32_t display_id{0};

  bool initialized{false};
  bool running{false};

  std::uint64_t frames_captured{0};
  std::uint64_t frames_encoded{0};
  std::uint64_t dropped_frames{0};
  std::uint64_t black_frames{0};
  std::uint32_t black_streak{0};
  bool black_exhausted{false};
  media::KeyframeReason last_keyframe_reason{media::KeyframeReason::Start};

  // fps：最近 1 秒内成功取帧的时刻。环形缓冲而不是 deque —— Stats() 每帧都会被调。
  std::array<std::uint64_t, kRateRingSize> frame_marks{};
  std::size_t frame_mark_count{0};
  std::size_t frame_mark_head{0};

  // 码率：最近 1 秒内出包的字节数。
  std::array<std::uint64_t, kRateRingSize> packet_marks{};
  std::array<std::uint32_t, kRateRingSize> packet_bytes{};
  std::size_t packet_mark_count{0};
  std::size_t packet_mark_head{0};

  void NoteFrame();
  void NotePacket(std::size_t bytes);
  std::uint32_t CurrentFps() const;
  std::uint32_t CurrentBitrateKbps() const;
};

void LinuxMediaEngine::Impl::NoteFrame() {
  frame_marks[frame_mark_head] = MonotonicUs();
  frame_mark_head = (frame_mark_head + 1) % kRateRingSize;
  if (frame_mark_count < kRateRingSize) {
    ++frame_mark_count;
  }
}

void LinuxMediaEngine::Impl::NotePacket(std::size_t bytes) {
  packet_marks[packet_mark_head] = MonotonicUs();
  packet_bytes[packet_mark_head] = static_cast<std::uint32_t>(bytes);
  packet_mark_head = (packet_mark_head + 1) % kRateRingSize;
  if (packet_mark_count < kRateRingSize) {
    ++packet_mark_count;
  }
}

std::uint32_t LinuxMediaEngine::Impl::CurrentFps() const {
  if (frame_mark_count == 0) {
    return 0;
  }
  const std::uint64_t now = MonotonicUs();
  std::uint32_t count = 0;
  for (std::size_t index = 0; index < frame_mark_count; ++index) {
    const std::uint64_t mark = frame_marks[index];
    if (mark != 0 && now >= mark && (now - mark) <= kRateWindowUs) {
      ++count;
    }
  }
  return count;
}

std::uint32_t LinuxMediaEngine::Impl::CurrentBitrateKbps() const {
  if (packet_mark_count == 0) {
    return 0;
  }
  const std::uint64_t now = MonotonicUs();
  std::uint64_t bytes = 0;
  for (std::size_t index = 0; index < packet_mark_count; ++index) {
    const std::uint64_t mark = packet_marks[index];
    if (mark != 0 && now >= mark && (now - mark) <= kRateWindowUs) {
      bytes += packet_bytes[index];
    }
  }
  // 窗口是 1s，所以 bytes*8/1000 就是 kbps 的整数估算；窗口没填满时这个值偏高，
  // 但 MediaStats 的语义是「最近一秒的瞬时速率」，偏高是它的正常表现（不是累积平均）。
  return static_cast<std::uint32_t>((bytes * 8u) / 1000u);
}

LinuxMediaEngine::LinuxMediaEngine() : impl_(new (std::nothrow) Impl()) {}

LinuxMediaEngine::~LinuxMediaEngine() {
  if (impl_ != nullptr) {
    Shutdown();
    delete impl_;
    impl_ = nullptr;
  }
}

// ---------------------------------------------------------------------------
// MediaEngine
// ---------------------------------------------------------------------------
Status LinuxMediaEngine::Init(const media::MediaConfig& config) {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  Impl& state = *impl_;
  if (config.max_width == 0 || config.max_height == 0 || config.max_fps == 0) {
    return Status::InvalidArgument;
  }
  // MediaConfig 的宽高本身就是 uint16，这里没有「超出 uint16」可判；
  // 真正的上界在抓帧那一跳（X11 的 GetImage 请求是 INT16）由 x11_capture.cpp 拒绝。
  if (config.max_fps > 240) {
    return Status::InvalidArgument;
  }

  // 码率口径与 host_runner 一致：target = MediaConfig 的码率上限，max = target*3/2。
  // prefer_hardware 不在这里分流：本交付只有软件编码器，VAAPI 探测通过也不代表
  // 有 VAAPI 编码实现（见 platform_caps.hpp 与 reports/NYCD-46.md 的 Needs），
  // 所以如实走软件路径，并在 QueryCaps 里报 hardware=false。
  media::EncoderConfig encoder_config;
  encoder_config.width = config.max_width;
  encoder_config.height = config.max_height;
  encoder_config.fps = config.max_fps;
  encoder_config.target_bitrate_kbps = config.max_bitrate_kbps == 0 ? 4000 : config.max_bitrate_kbps;
  encoder_config.max_bitrate_kbps = encoder_config.target_bitrate_kbps * 3u / 2u;
  encoder_config.keyframe_interval = 60;
  encoder_config.prefer_hardware = false;

  state.encoder.reset();
  media::VideoEncoder* raw = nullptr;
  const Status created = media::CreateVideoEncoder(encoder_config, &raw);
  if (!IsOk(created) || raw == nullptr) {
    return IsOk(created) ? Status::Internal : created;
  }
  state.encoder.reset(raw);
  state.encoder_config = encoder_config;
  state.config = config;
  // 注入后端的建连结果**不**让 Init 失败：抓不到屏是致命，注入不可用只是「这台机器
  // 只能看不能操作」，而引擎的 QueryCaps/捕获仍应可用。失败原因留在 input().detail()
  // 里，宿主启动时据此在日志里说明「本次会话只传画面」。
  (void)state.input.Init();
  state.initialized = true;
  state.running = false;
  return Status::Ok;
}

Status LinuxMediaEngine::Start() {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  if (!impl_->initialized) {
    return Status::InvalidArgument;
  }
  // 与 Windows 侧同语义：捕获是在 capture().Init(request) 里起的，Start 只翻转运行标志。
  impl_->running = true;
  return Status::Ok;
}

Status LinuxMediaEngine::Stop() {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  Impl& state = *impl_;
  state.running = false;
  state.capture.Shutdown();
  state.black_streak = 0;
  state.black_exhausted = false;
  // Stop 之后必须保证「本地没有残留按键」：ReleaseAll 抬起本后端按下的所有键与按钮，
  // 没按下过时返回 Ok（事实，不是吞错误）。
  return state.input.ReleaseAll();
}

media::CaptureBackend& LinuxMediaEngine::capture() { return *this; }

media::InputBackend& LinuxMediaEngine::input() {
  // impl_ 在构造失败（new 失败）时为 nullptr；input() 的契约不能返回空引用，
  // 用一个静态实例兜底，它同样是诚实的 NotSupported。
  static XTestInputBackend fallback;
  return impl_ != nullptr ? static_cast<media::InputBackend&>(impl_->input) : fallback;
}

media::EncoderCaps LinuxMediaEngine::QueryCaps() const {
  // 报的是**本机软件编码器的实测能力**：探针会真的建一次编码器并试分辨率阶梯。
  // hardware 恒 false —— 本交付没有 VAAPI 编码实现，报 true 会让上层把 profile 指到
  // 一条不存在的路径上（然后在建编码器那一跳才失败，离原因很远）。
  media::EncoderCaps caps = ProbeOpenH264Caps();
  caps.hardware = false;
  return caps;
}

Status LinuxMediaEngine::RequestKeyframe(media::KeyframeReason reason) {
  if (impl_ == nullptr || impl_->encoder == nullptr) {
    return Status::NotSupported;
  }
  impl_->last_keyframe_reason = reason;
  // 返回编码器的真实结果：不支持就报 NotSupported，不假 Ok ——
  // 「花屏 → 请求关键帧」的逻辑靠这个返回值判断要不要重试。
  return impl_->encoder->RequestKeyframe();
}

media::MediaStats LinuxMediaEngine::Stats() const {
  media::MediaStats stats;
  if (impl_ == nullptr) {
    return stats;
  }
  const Impl& state = *impl_;
  stats.level = state.capture.level();
  stats.fps = state.CurrentFps();
  stats.bitrate_kbps = state.CurrentBitrateKbps();
  stats.frames_captured = state.frames_captured;
  stats.frames_encoded = state.frames_encoded;
  stats.dropped_frames = static_cast<std::uint32_t>(state.dropped_frames);
  // rtt_ms 需要传输层数据，本层拿不到 —— 保持 0 而不是估一个数。
  stats.rtt_ms = 0;
  return stats;
}

// ---------------------------------------------------------------------------
// CaptureBackend（转发 + 记账）
// ---------------------------------------------------------------------------
CaptureLevel LinuxMediaEngine::level() const {
  return impl_ != nullptr ? impl_->capture.level() : CaptureLevel::X11Shm;
}

Status LinuxMediaEngine::Init(const media::CaptureRequest& request) {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  Impl& state = *impl_;
  // 只接受本平台真正有的级别。WGC/DXGI 这几个值出现在 Linux 请求里时如实拒绝，
  // 而不是「反正都是读屏，就当它是 X11」——那样 capture_level 会开始撒两种谎：
  // 报出一个不存在的级别，或者把请求级别当成实际级别回给上层。
  // GdiDesktop 作为历史别名保留（W3.3 的实现此前对外报的就是它），仍按 X11 执行。
  if (request.preferred != CaptureLevel::X11Shm && request.preferred != CaptureLevel::GdiDesktop) {
    return Status::NotSupported;
  }
  const Status initialized = state.capture.Init(request);
  if (!IsOk(initialized)) {
    return initialized;
  }
  state.display_id = request.display_id;
  // 换屏后黑帧计数从头开始：上一块屏的黑不说明这一块的状态。
  state.black_streak = 0;
  state.black_exhausted = false;
  state.detector.Reset();
  return Status::Ok;
}

Status LinuxMediaEngine::Acquire(media::FrameBuffer* out) {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  const Status status = impl_->capture.Acquire(out);
  if (IsOk(status)) {
    ++impl_->frames_captured;
    impl_->NoteFrame();
  } else if (status != Status::Timeout) {
    // Timeout 是「这一段没有新帧」，不算丢帧；其余都是真的丢了一帧。
    ++impl_->dropped_frames;
  }
  return status;
}

void LinuxMediaEngine::Release(media::FrameBuffer* frame) {
  if (impl_ != nullptr) {
    impl_->capture.Release(frame);
  }
}

std::vector<DisplayInfo> LinuxMediaEngine::EnumerateDisplays() const {
  if (impl_ == nullptr) {
    return {};
  }
  return impl_->capture.EnumerateDisplays();
}

void LinuxMediaEngine::Shutdown() {
  if (impl_ == nullptr) {
    return;
  }
  Impl& state = *impl_;
  state.running = false;
  state.initialized = false;
  state.capture.Shutdown();
  if (state.encoder != nullptr) {
    state.encoder->Shutdown();
    state.encoder.reset();
  }
}

bool LinuxMediaEngine::cursor_baked() const {
  return impl_ != nullptr && impl_->capture.cursor_baked();
}

// ---------------------------------------------------------------------------
// 一键推进
// ---------------------------------------------------------------------------
Status LinuxMediaEngine::PumpFrame(PumpOutput* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = PumpOutput{};
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  Impl& state = *impl_;
  if (!state.initialized || state.encoder == nullptr) {
    return Status::InvalidArgument;
  }
  if (!state.running) {
    return Status::InvalidArgument;  // Stop 之后不许再推进（buffer 已随 Shutdown 释放）
  }

  media::FrameBuffer frame;
  const Status acquired = Acquire(&frame);
  if (!IsOk(acquired)) {
    // 捕获这一跳失败：这是阶梯要看的 NoFrame（收不到帧比黑帧更严重）。
    ++state.black_streak;
    if (state.black_streak >= state.ladder_policy.black_frames_to_fallback) {
      state.black_exhausted = true;
    }
    return acquired;
  }
  if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
    state.capture.Release(&frame);
    ++state.black_streak;
    if (state.black_streak >= state.ladder_policy.black_frames_to_fallback) {
      state.black_exhausted = true;
    }
    return Status::NotFound;
  }

  // 判黑（判据全部来自 common）。用 BGRA8：X11 的 ZPixmap 在 little-endian 上就是 B,G,R,X。
  const FrameVerdict verdict = state.detector.Inspect(
      ByteSpan{frame.data, frame.size}, frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  out->black = verdict == FrameVerdict::UniformBlack;
  if (out->black) {
    ++state.black_frames;
    ++state.black_streak;
    // 阈值取 common 的 LadderPolicy；本平台没有更低级别可退，所以到达阈值时的结论是
    // 「降级链用尽」而不是「切到下一级」（理由见头文件）。
    if (state.black_streak >= state.ladder_policy.black_frames_to_fallback) {
      state.black_exhausted = true;
    }
  } else if (verdict == FrameVerdict::Content) {
    // 画面回来了：计数清零、解除用尽标记（恢复路径必须能自愈，与 CaptureLadder 同规则）。
    state.black_streak = 0;
    state.black_exhausted = false;
  }

  out->frame = frame;
  out->has_frame = true;

  // 首帧尺寸与建编码器时假设的尺寸不同：按实际帧重配（Configure 幂等，与 host_runner 同做法）。
  if (frame.width != state.encoder_config.width || frame.height != state.encoder_config.height) {
    media::EncoderConfig adjusted = state.encoder_config;
    adjusted.width = frame.width;
    adjusted.height = frame.height;
    const Status configured = state.encoder->Configure(adjusted);
    if (!IsOk(configured)) {
      state.capture.Release(&frame);
      out->has_frame = false;  // 帧已归还后端，调用方不许再读像素
      return configured;
    }
    state.encoder_config = adjusted;
  }

  const std::size_t bytes = static_cast<std::size_t>(frame.stride) * frame.height;
  const Status encoded = state.encoder->Encode(ByteSpan{frame.data, bytes}, frame.stride, frame.timestamp_us);
  // 编码器在 Encode 内是同步拷贝像素的（openh264 单线程），所以这里可以立刻归还。
  state.capture.Release(&frame);
  out->frame.size = 0;  // Release 之后 size 归零：字段还在，但明示「内容已失效」
  if (!IsOk(encoded)) {
    return encoded;
  }

  media::EncodedPacket packet;
  const Status taken = state.encoder->TakePacket(&packet);
  if (IsOk(taken)) {
    out->packet = packet;
    out->has_packet = true;
    ++state.frames_encoded;
    state.NotePacket(packet.size);
    return Status::Ok;
  }
  if (taken == Status::NotFound) {
    return Status::Ok;  // 本帧没有产出包（编码器内部排队）：不是错误
  }
  return taken;
}

Status LinuxMediaEngine::SetTargetBitrate(std::uint32_t kbps) {
  if (impl_ == nullptr) {
    return Status::Internal;
  }
  Impl& state = *impl_;
  if (!state.initialized || state.encoder == nullptr) {
    return Status::InvalidArgument;
  }
  if (kbps == 0) {
    return Status::InvalidArgument;
  }
  const Status changed = state.encoder->SetTargetBitrate(kbps);
  if (IsOk(changed)) {
    state.encoder_config.target_bitrate_kbps = kbps;
    // 上限跟着目标一起走：只调目标不调上限会让 VBV 仍按旧上限放行大帧。
    state.encoder_config.max_bitrate_kbps = kbps * 3u / 2u;
  }
  return changed;
}

media::FrameScaler* LinuxMediaEngine::scaler() {
  return impl_ == nullptr ? nullptr : &impl_->scaler;
}

media::VideoEncoder* LinuxMediaEngine::encoder() const noexcept {
  return impl_ != nullptr ? impl_->encoder.get() : nullptr;
}

const char* LinuxMediaEngine::encoder_name() const noexcept {
  // 名字从编码器自己报的 kind 拼出来（common 的 EncoderKindName），本层不再自带一份
  // 字面量：平台层一旦自己写名字，换实现时它就会静默变成旧名字。
  return media::EncoderKindName(encoder() != nullptr ? encoder()->kind() : media::EncoderKind::None);
}

std::uint64_t LinuxMediaEngine::black_frames() const noexcept {
  return impl_ != nullptr ? impl_->black_frames : 0;
}

bool LinuxMediaEngine::black_exhausted() const noexcept {
  return impl_ != nullptr && impl_->black_exhausted;
}

}  // namespace linux_media
}  // namespace nycdesk

namespace nycdesk {
namespace media {

// 冻结契约声明的唯一导出符号。必须定义在 nycdesk::media 里（**不在** linux_media 里）：
// 放错命名空间链接期会报「undefined reference to nycdesk::media::CreateMediaEngine」，
// 而库本身链接成功 —— 看起来像忘了把 .cpp 加进目标（Windows 侧踩过同一个坑）。
Status CreateMediaEngine(MediaEngine** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto* engine = new (std::nothrow) linux_media::LinuxMediaEngine();
  if (engine == nullptr) {
    return Status::Internal;
  }
  *out = engine;
  return Status::Ok;
}

// 编码器候选清单（Linux 侧）。这里只有 OpenH264 一条：本平台没有"枚举编码器"这回事，
// 库在就是能用、不在就是编不出来。所以这一行不是探测结果，而是**把本平台的事实写下来**——
// 让 `encoder_cap` 在两个平台上是同一份日志格式，A/B 报告可以直接横向比。
// 硬编（VAAPI）在本交付里没有接：探测通过不等于能用，负优化不如不做（P1 决策）。
void LogEncoderCandidates() {
  std::printf("encoder_cap name=openh264 hardware=0 usable=1 kind=openh264 gop_ctl=0"
              " low_latency=1 bframes_ctl=0\n");
  std::fflush(stdout);
}

}  // namespace media
}  // namespace nycdesk
