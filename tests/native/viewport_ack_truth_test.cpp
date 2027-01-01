#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "fake_audio_encoder.hpp"
#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/camera.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_scaler.hpp"

#include "nycdesk/input/keymap.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/viewport_crop.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"
#include "tls_stub.hpp"
#include "viewport_ack_truth_platform.hpp"
#include "delivering_capture_backend.hpp"
// recording_input_backend.hpp 会拉进 <windows.h>，而 Windows 的 <windows.h> 把
// `SendMessage` 宏成 `SendMessageA` —— 放在 nycdesk 头文件之后，免得整棵 Channel 被改名。
#include "recording_input_backend.hpp"
// <windows.h> 把 `SendMessage` 宏成 `SendMessageA`；本文件要调 Channel::SendMessage，
// 所以只在这一个 TU 里撤掉这个宏（Windows 的窗口消息在这里一个都用不到）。
#ifdef SendMessage
#undef SendMessage
#endif

// `viewport_ack_truth` 用例的平台出口替身：编码器换成一个**只记录不编码**的 sink，
// 缩放换成一个真能裁切的 CPU 实现；TLS 复用 tests/support/tls_stub.hpp 的空壳。
//
// 为什么这些必须成对出现：
//   * RunHost 引用 TLS 与编码器这两个平台出口（common 不认识 Schannel/MF），MinGW 那套
//     工程里没有它们 —— 与 host_parent_gone_child_stubs.cpp 同一先例；
//   * 被测命题是「ack 的 out_* 必须等于**真正送进编码器**的宽高」。要拿到后者只能把编码器
//     换成自己看得见的实现：产品 MF 编码器只回答"编成功了吗"，不回答"你喂了多大"；
//   * 第二个命题是「有缩放后端时仍然真裁」。用一个自己能核对裁剪矩形的 CPU 缩放器，
//     "裁剪窗口确实生效"才是可断言的事实，而不是靠日志自证（它只做 1:1 拷贝，
//     非 1:1 如实 NotSupported —— 那条退化路径由第一个命题覆盖）。
//
// 这不是产品代码，只编进 viewport_ack_truth 那个测试可执行文件。




namespace nycdesk {
namespace test {
namespace {

std::atomic<std::uint32_t> g_width{0};
std::atomic<std::uint32_t> g_height{0};
std::atomic<std::uint32_t> g_stride{0};
std::atomic<std::uint64_t> g_encodes{0};
std::atomic<std::uint64_t> g_configures{0};
std::atomic<std::uint64_t> g_creates{0};
std::atomic<std::uint64_t> g_live_reconfigures{0};

std::atomic<bool> g_recording_encoder_available{true};
std::atomic<bool> g_fail_encode{false};
std::atomic<std::uint32_t> g_packet_mode{0};
std::atomic<std::uint64_t> g_ignore_requests{0};
std::atomic<std::uint64_t> g_packets{0};
std::atomic<std::uint64_t> g_keyframes{0};
std::atomic<std::uint64_t> g_request_calls{0};
std::atomic<std::uint64_t> g_ignored_requests{0};

// 按输入几何分开的 RequestKeyframe 账（NYCD-256）：槽位是"这一场里出现过几颗编码器"，
// 不预设数量上限之外的语义；满了就只记总数（判据会因此变红，而不是静默变成"没有请求"）。
struct RequestTally {
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint64_t calls{0};
};
constexpr std::size_t kRequestTallySlots = 6;
RequestTally g_request_tallies[kRequestTallySlots]{};
std::size_t g_request_tally_count{0};
std::mutex g_request_tally_mutex;

void RecordKeyframeRequested(std::uint16_t width, std::uint16_t height) {
  std::lock_guard<std::mutex> lock(g_request_tally_mutex);
  for (std::size_t index = 0; index < g_request_tally_count; ++index) {
    if (g_request_tallies[index].width == width && g_request_tallies[index].height == height) {
      ++g_request_tallies[index].calls;
      return;
    }
  }
  if (g_request_tally_count < kRequestTallySlots) {
    g_request_tallies[g_request_tally_count++] = RequestTally{width, height, 1};
  }
}

std::atomic<std::uint32_t> g_crop_x{0};
std::atomic<std::uint32_t> g_crop_y{0};
std::atomic<std::uint32_t> g_crop_w{0};
std::atomic<std::uint32_t> g_crop_h{0};
std::atomic<std::uint32_t> g_out_w{0};
std::atomic<std::uint32_t> g_out_h{0};
std::atomic<std::uint64_t> g_scales{0};

}  // namespace

void ResetEncodedInput() {
  g_width.store(0);
  g_height.store(0);
  g_stride.store(0);
  g_encodes.store(0);
  g_configures.store(0);
  g_creates.store(0);
  g_live_reconfigures.store(0);
}

EncoderLifecycle ReadEncoderLifecycle() {
  EncoderLifecycle out;
  out.creates = g_creates.load();
  out.live_reconfigures = g_live_reconfigures.load();
  return out;
}

void RecordEncoderCreated() { g_creates.fetch_add(1); }
void RecordLiveReconfigure() { g_live_reconfigures.fetch_add(1); }

EncodedInput ReadEncodedInput() {
  EncodedInput out;
  out.width = g_width.load();
  out.height = g_height.load();
  out.stride = g_stride.load();
  out.encodes = g_encodes.load();
  out.configures = g_configures.load();
  return out;
}

void ResetScaledRegion() {
  g_crop_x.store(0);
  g_crop_y.store(0);
  g_crop_w.store(0);
  g_crop_h.store(0);
  g_out_w.store(0);
  g_out_h.store(0);
  g_scales.store(0);
}

ScaledRegion ReadScaledRegion() {
  ScaledRegion out;
  out.crop_x = g_crop_x.load();
  out.crop_y = g_crop_y.load();
  out.crop_w = g_crop_w.load();
  out.crop_h = g_crop_h.load();
  out.out_w = g_out_w.load();
  out.out_h = g_out_h.load();
  out.calls = g_scales.load();
  return out;
}

void SetEncoderPacketMode(EncoderPacketMode mode) {
  g_packet_mode.store(static_cast<std::uint32_t>(mode));
}

void SetRecordingEncoderAvailable(bool available) {
  g_recording_encoder_available.store(available);
}

void SetRecordingEncoderFailEncode(bool fail) { g_fail_encode.store(fail); }

bool RecordingEncoderAvailable() { return g_recording_encoder_available.load(); }

void SetEncoderIgnoredRequests(std::uint64_t count) { g_ignore_requests.store(count); }

void ResetEncoderPacketRecord() {
  g_packets.store(0);
  g_keyframes.store(0);
  g_request_calls.store(0);
  g_ignored_requests.store(0);
}

std::uint64_t RequestKeyframeCallsFor(std::uint16_t width, std::uint16_t height) {
  std::lock_guard<std::mutex> lock(g_request_tally_mutex);
  for (std::size_t index = 0; index < g_request_tally_count; ++index) {
    if (g_request_tallies[index].width == width && g_request_tallies[index].height == height) {
      return g_request_tallies[index].calls;
    }
  }
  return 0;
}

std::uint64_t RequestKeyframeCallsTotal() {
  std::lock_guard<std::mutex> lock(g_request_tally_mutex);
  std::uint64_t total = 0;
  for (std::size_t index = 0; index < g_request_tally_count; ++index) {
    total += g_request_tallies[index].calls;
  }
  return total;
}

void ResetRequestKeyframeTallies() {
  std::lock_guard<std::mutex> lock(g_request_tally_mutex);
  g_request_tally_count = 0;
  for (RequestTally& tally : g_request_tallies) {
    tally = RequestTally{};
  }
}

EncoderPacketRecord ReadEncoderPacketRecord() {
  EncoderPacketRecord out;
  out.packets = g_packets.load();
  out.keyframes = g_keyframes.load();
  out.request_calls = g_request_calls.load();
  out.ignored_requests = g_ignored_requests.load();
  return out;
}

void RecordEncoderConfigured() { g_configures.fetch_add(1); }

void RecordEncodedInput(std::uint32_t width, std::uint32_t height, std::uint32_t stride) {
  g_width.store(width);
  g_height.store(height);
  g_stride.store(stride);
  g_encodes.fetch_add(1);
}

void RecordScaledRegion(std::uint32_t crop_x, std::uint32_t crop_y, std::uint32_t crop_w,
                        std::uint32_t crop_h, std::uint32_t out_w, std::uint32_t out_h) {
  g_crop_x.store(crop_x);
  g_crop_y.store(crop_y);
  g_crop_w.store(crop_w);
  g_crop_h.store(crop_h);
  g_out_w.store(out_w);
  g_out_h.store(out_h);
  g_scales.fetch_add(1);
}

}  // namespace test

namespace media {
namespace {

// 只记录不产出：TakePacket 恒 NotFound，于是这条会话一个媒体帧也发不出去。
// **够用**是刻意的 —— 本用例断言的是 ack 与编码器输入的关系，不是"帧能解码"。
// 若哪天有人拿这个 sink 去验画面，NotFound 会让他立刻发现"这里根本没有码流"。
class RecordingEncoder final : public VideoEncoder {
 public:
  Status Configure(const EncoderConfig& config) override {
    const Status valid = ValidateEncoderConfig(config);
    if (!IsOk(valid)) {
      return valid;
    }
    // 契约：奇数边长向下取偶（与 color_convert 同规则）—— 记录的是"实现真的会收到多大"，
    // 不是"调用方想给多大"。记录必须走同一条规则，否则断言在奇数尺寸上会假绿。
    const std::uint16_t new_width = static_cast<std::uint16_t>(config.width & ~1u);
    const std::uint16_t new_height = static_cast<std::uint16_t>(config.height & ~1u);
    if (streamed_ && (new_width != width_ || new_height != height_)) {
      // 产品契约（2026-12-12）：活动编码器**不允许**改媒体类型。真实硬件 MFT 在这条路上
      // 会在自己的 RTWorkQ 线程里崩（nvEncMFTH264x.dll），所以这里如实拒绝并把自己标记成
      // 不可用 —— 让"会话仍然拿活动编码器去 Configure"这条回归立刻在用例里红。
      nycdesk::test::RecordLiveReconfigure();
      poisoned_ = true;
      return Status::Internal;
    }
    width_ = new_width;
    height_ = new_height;
    nycdesk::test::RecordEncoderConfigured();
    return Status::Ok;
  }

  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) override {
    if (poisoned_) {
      return Status::Internal;
    }
    if (width_ == 0 || height_ == 0 || stride < static_cast<std::uint32_t>(width_) * 4u) {
      return Status::InvalidArgument;
    }
    if (bgra.size < static_cast<std::size_t>(stride) * height_) {
      return Status::InvalidArgument;
    }
    nycdesk::test::RecordEncodedInput(width_, height_, stride);
    if (nycdesk::test::g_fail_encode.load()) {
      return Status::Internal;
    }
    streamed_ = true;
    const auto mode =
        static_cast<nycdesk::test::EncoderPacketMode>(nycdesk::test::g_packet_mode.load());
    if (mode == nycdesk::test::EncoderPacketMode::kNone) {
      return Status::Ok;
    }
    // 出包：被认可的 keyframe_request 让**下一包**成为 IDR（与真实编码器一致 —— 请求
    // 不改变当前这一帧，只改变下一帧）；会话的第一包也必须是 IDR，否则对端从参考断裂处
    // 一路花屏，而那正是产品要修的症状。
    pending_packet_ = true;
    packet_keyframe_ = pending_request_ || !emitted_;
    if (packet_keyframe_) {
      pending_request_ = false;
    }
    packet_pts_us_ = pts_us;
    if (mode == nycdesk::test::EncoderPacketMode::kEmitEmptyPackets) {
      payload_.clear();
    } else if (payload_.empty()) {
      payload_.assign(900u, 0x42u);
    }
    return Status::Ok;
  }

  Status TakePacket(EncodedPacket* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    *out = EncodedPacket{};
    if (!pending_packet_) {
      return Status::NotFound;  // 「现在没有」
    }
    pending_packet_ = false;
    if (!payload_.empty()) {
      out->data = payload_.data();
      out->size = payload_.size();
    }
    // kEmitEmptyPackets：data=nullptr/size=0 —— 宿主侧 SendEncodedFrame 会返回
    // InvalidArgument，正是"链路把这一帧吃了"那条路径。
    out->keyframe = packet_keyframe_;
    out->pts_us = packet_pts_us_;
    out->frame_id = next_frame_id_++;
    out->nals = 1;
    out->has_sps_pps = packet_keyframe_;
    emitted_ = true;
    nycdesk::test::g_packets.fetch_add(1);
    if (packet_keyframe_) {
      nycdesk::test::g_keyframes.fetch_add(1);
    }
    return Status::Ok;
  }

  Status SetTargetBitrate(std::uint32_t /*kbps*/) override { return Status::Ok; }

  Status RequestKeyframe() override {
    nycdesk::test::g_request_calls.fetch_add(1);
    // 按几何分开记一格：判据「这一颗 IDR 该发给哪一路」只能靠它分辨（NYCD-256）。
    nycdesk::test::RecordKeyframeRequested(width_, height_);
    std::uint64_t ignore = nycdesk::test::g_ignore_requests.load();
    while (ignore > 0) {
      if (nycdesk::test::g_ignore_requests.compare_exchange_weak(ignore, ignore - 1)) {
        nycdesk::test::g_ignored_requests.fetch_add(1);  // 假装没收到：不置 pending
        return Status::Ok;
      }
    }
    pending_request_ = true;
    return Status::Ok;
  }

  EncoderCaps caps() const override {
    EncoderCaps caps{};
    caps.h264 = true;
    caps.max_width = 4096;
    caps.max_height = 4096;
    return caps;
  }

  void Shutdown() override {}

 private:
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::vector<std::uint8_t> payload_;
  bool pending_packet_{false};
  bool packet_keyframe_{false};
  std::uint64_t packet_pts_us_{0};
  bool pending_request_{false};
  bool emitted_{false};
  bool streamed_{false};
  bool poisoned_{false};
  std::uint32_t next_frame_id_{0};
};

// 真的裁切：**默认只实现 1:1**（输出 == 裁剪窗口时逐像素拷贝）。
//
// 本用例要证明的是"裁剪真的发生了、ack 报的就是这一块"，不是"重采样质量如何"；
// 非 1:1 的请求默认如实返回 NotSupported —— 宿主于是退化成整帧并如实回 Geometry，
// 那条路径正是第一个用例覆盖的形状。`resample_` 打开后走最近邻，只用于 NYCD-506 的
// 「放大态整帧 + 自适应带宽上限」：验证帧真的被缩到目标尺寸再送编码器。
class RecordingScaler final : public FrameScalerBase {
 protected:
  Status Render(const ScaleJob& job) override {
    if (emit_black_) {
      // NYCD-150 的故障注入：重采样**成功**、尺寸正确、内容全 0。
      // 现场那一类缩放器的失效形态（未初始化的目标 buffer / HALFTONE 目标 DC 没配好 /
      // GPU 读回失败后填零）在宿主看来与"缩了一张黑图"完全一样：不报错、尺寸对。
      const std::uint32_t black_stride = job.out_width * 4u;
      buffer_.assign(static_cast<std::size_t>(black_stride) * job.out_height, 0);
      job.out->data = buffer_.data();
      job.out->capacity = buffer_.size();
      job.out->size = buffer_.size();
      job.out->width = static_cast<std::uint16_t>(job.out_width);
      job.out->height = static_cast<std::uint16_t>(job.out_height);
      job.out->stride = black_stride;
      job.out->format = PixelFmt::BGRA8;
      return Status::Ok;
    }
    const bool same_size =
        job.out_width == job.region.width && job.out_height == job.region.height;
    if (!same_size && !resample_) {
      return Status::NotSupported;
    }
    const std::uint32_t out_stride = job.out_width * 4u;
    const std::size_t bytes = static_cast<std::size_t>(out_stride) * job.out_height;
    buffer_.resize(bytes);
    if (same_size) {
      for (std::uint32_t y = 0; y < job.out_height; ++y) {
        std::memcpy(buffer_.data() + static_cast<std::size_t>(y) * out_stride,
                    job.src + static_cast<std::size_t>(job.region.y + y) * job.src_stride +
                        static_cast<std::size_t>(job.region.x) * 4u,
                    out_stride);
      }
    } else {
      for (std::uint32_t y = 0; y < job.out_height; ++y) {
        const std::uint32_t src_y =
            job.region.y + (y * job.region.height) / job.out_height;
        for (std::uint32_t x = 0; x < job.out_width; ++x) {
          const std::uint32_t src_x = job.region.x + (x * job.region.width) / job.out_width;
          std::memcpy(buffer_.data() + static_cast<std::size_t>(y) * out_stride +
                          static_cast<std::size_t>(x) * 4u,
                      job.src + static_cast<std::size_t>(src_y) * job.src_stride +
                          static_cast<std::size_t>(src_x) * 4u,
                      4u);
        }
      }
    }
    nycdesk::test::RecordScaledRegion(job.region.x, job.region.y, job.region.width,
                                      job.region.height, job.out_width, job.out_height);
    job.out->data = buffer_.data();
    job.out->capacity = buffer_.size();
    job.out->size = bytes;
    job.out->width = static_cast<std::uint16_t>(job.out_width);
    job.out->height = static_cast<std::uint16_t>(job.out_height);
    job.out->stride = out_stride;
    job.out->format = PixelFmt::BGRA8;
    return Status::Ok;
  }

 public:
  void Shutdown() override {}

 public:
  // NYCD-150：让这个替身交出"尺寸对、内容全 0"的帧（故障注入，默认关）。
  void SetEmitsBlack(bool on) { emit_black_ = on; }
  // NYCD-506：允许非 1:1 最近邻重采样（默认关，保持既有「非 1:1 = NotSupported」语义）。
  void SetResamples(bool on) { resample_ = on; }

 private:
  std::vector<std::uint8_t> buffer_;
  bool emit_black_{false};
  bool resample_{false};
};

}  // namespace

Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!nycdesk::test::RecordingEncoderAvailable()) {
    return Status::NotSupported;
  }
  auto* encoder = new RecordingEncoder();
  const Status configured = encoder->Configure(config);
  if (!IsOk(configured)) {
    delete encoder;
    return configured;
  }
  *out = encoder;
  nycdesk::test::RecordEncoderCreated();
  return Status::Ok;
}

// 麦克风编码器的替身（schema_rev 24，NYCD-154）：与视频同一个道理 —— 真 MFT 只在 MSVC
// 工程里，而"三条媒体源互不依赖"必须在真 RunHost 里观测。实现在fake_audio_encoder.hpp。
Status CreateAudioEncoder(const AudioEncoderConfig& config, AudioEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto* encoder = new FakeAacEncoder();
  const Status configured = encoder->Configure(config);
  if (!IsOk(configured)) {
    delete encoder;
    return configured;
  }
  *out = encoder;
  return Status::Ok;
}

}  // namespace media

namespace test {
media::FrameScaler* RecordingFrameScaler() {
  static media::RecordingScaler scaler;  // 记录型后端只此一份：RunHost 只按指针持有它。
  return &scaler;
}

// 同一个替身、同一条创建入口：只把"输出什么"打开成故障注入，不另造第二个缩放器
// （两份替身 = 两份语义，正是 dup 门禁与 NYCD-18 都在防的那种事）。
void SetRecordingScalerEmitsBlack(bool on) {
  auto* scaler = static_cast<media::RecordingScaler*>(RecordingFrameScaler());
  scaler->SetEmitsBlack(on);
}

void SetRecordingScalerResamples(bool on) {
  auto* scaler = static_cast<media::RecordingScaler*>(RecordingFrameScaler());
  scaler->SetResamples(on);
}
}  // namespace test
}  // namespace nycdesk

// viewport_ack 的**真话**：ack 里的 out_* 必须等于真正送进编码器的那一帧的宽高（NYCD-105）。
//
// 为什么必须有这条用例：改前 ack 直接抄 `CropPlan`，而真正的裁剪只在 `frame_scaler != nullptr`
// 时才发生。于是「计划裁了」与「真发了什么」可以是两件事，而**没有任何断言盯着这个差**：
// `--stimulus-bmp` 档（不建 MediaEngine，缩放后端恒空）与「平台没有缩放后端」两种情况
// 都会让 ack 谎报一个根本没发生的裁剪。真机上的表现是画面被非等比拉伸
// （2026-12-02：桌面 100px 方块变成 63 宽 × 128 高 = 整帧被塞进 2x 的可视区框）。
//
// 判据的形状（缺一不可）：
//   1. **真的有帧送进编码器**（encodes > 0）——`grep 没出现 X` 也被"什么都没跑"满足；
//   2. ack 的 out_*、crop_*、source_* 与编码器的输入几何逐字节相等（不是"差不多"）；
//   3. 没有缩放后端时，ack 必须如实说"整帧"（crop = 源帧、reason = Geometry），
//      而不是把计划的裁剪窗口报出去；
//   4. 有缩放后端时，裁剪窗口**真的**生效：缩放器收到的源矩形 == ack 的 crop_*，
//      输出尺寸 == ack 的 out_* == 编码器输入，reason = Normal。
//
// 为什么在进程内跑 RunHost（而不是像 host_parent_gone 那样起子进程）：本用例要断言的
// 第一条事实是「宿主 exit 0」的**反面**——它要的是"两边的数字"。ack 从**线上**读
// （独立观测），编码器输入从记录型 sink 读（另一路观测），两者在同一进程里仍然是
// 两条独立通道；而真编码器不回答"你喂了多大"，所以这一跳必须换成 sink（见
// viewport_ack_truth_platform.cpp 的文件头）。
//
// 运行：ctest -R viewport_ack_truth。



namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::SteadyClock;

constexpr const char* kPairCode = "310105";
// 源帧小一点：本用例只关心几何，640x360 足够让"裁剪窗口"与"整帧"在日志/断言里分得清，
// 又不必为一张 1080p 图付出逐帧的拷贝代价（RunHost 每拍都会碰这具缓冲）。
constexpr std::uint32_t kSourceWidth = 640;
constexpr std::uint32_t kSourceHeight = 360;
// 可视区：桌面正中间的一半（0.25..0.75）。scale = 2 让"用户在看细节"这个前提成立。
constexpr std::uint16_t kRectLeftQ16 = 16384;
constexpr std::uint16_t kRectTopQ16 = 16384;
constexpr std::uint16_t kRectWidthQ16 = 32768;
constexpr std::uint16_t kRectHeightQ16 = 32768;
// 1:1 的目标：可视区在设备上就是 320x180 像素 → 计划 out 应等于裁剪窗口 320x180。
constexpr std::uint16_t kDevicePxWidth = 320;
constexpr std::uint16_t kDevicePxHeight = 180;


/** 本用例的宿主配置：激励帧走内存（不落 BMP），静止跳帧关掉，缩放后端按场景给。 */
nycdesk::session::HostConfig MakeConfig(bool with_scaler) {
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = 10;  // 足够一拍一帧，又不至于把 CPU 打满。
  config.video_bitrate_kbps = 2000;
  // 静止跳帧关掉：本用例要的是"每一拍都有一帧进编码器"，内容静止不静止无关。
  config.static_skip = false;
  // 激励帧直接给内存里的缓冲，不落 BMP 文件：测试不往用户机器上留文件。
  std::vector<std::uint8_t> frame(static_cast<std::size_t>(kSourceWidth) * kSourceHeight * 4u,
                                  0x40u);
  config.stimulus_frames.push_back(std::move(frame));
  config.stimulus_frame_width = static_cast<int>(kSourceWidth);
  config.stimulus_frame_height = static_cast<int>(kSourceHeight);
  config.stimulus_frame_interval_ms = 33;
  // 被测的那一位：没有缩放后端（Windows 的 --stimulus-bmp 档就是这个形状）。
  config.frame_scaler = with_scaler ? nycdesk::test::RecordingFrameScaler() : nullptr;
  nycdesk::test::ResetEncodedInput();
  nycdesk::test::ResetScaledRegion();
  return config;
}

/**
 * 上报一次可视区用的消息体：桌面正中间的一半、scale = 2、1:1 目标 320x180。
 *
 * 抽成一处是因为下面有两条用例都要发**同一条**上报（一条验 ack 与编码器输入，一条验
 * 从上报到新几何帧的延迟）；各写一份的代价是两份夹具会慢慢漂成两种"可比"的前提。
 */
std::string EncodeCenterViewportBody() {
  nycdesk::protocol::Viewport viewport{};
  viewport.seq = 1;
  viewport.left = kRectLeftQ16;
  viewport.top = kRectTopQ16;
  viewport.width = kRectWidthQ16;
  viewport.height = kRectHeightQ16;
  viewport.device_px_width = kDevicePxWidth;
  viewport.device_px_height = kDevicePxHeight;
  viewport.scale = 2.0f;
  return nycdesk::protocol::EncodeViewport(viewport);
}

/** 主控端实际发的那种上报（NYCD-312 起）：永远是整块桌面，只带缩放倍数与设备像素目标。 */
std::string EncodeFullFrameViewportBody(std::uint16_t device_width, std::uint16_t device_height,
                                        float scale) {
  nycdesk::protocol::Viewport viewport{};
  viewport.seq = 2;
  viewport.left = 0;
  viewport.top = 0;
  viewport.width = 65535;
  viewport.height = 65535;
  viewport.device_px_width = device_width;
  viewport.device_px_height = device_height;
  viewport.scale = scale;
  return nycdesk::protocol::EncodeViewport(viewport);
}

/** 上报一次可视区，然后等宿主的 ack；成功时写入 *ack。 */
bool ReportAndAwaitAck(nycdesk::test::InProcessHost& host, nycdesk::protocol::ViewportAck* ack,
                       std::uint32_t timeout_ms) {
  nycdesk::transport::Channel* channel = host.channel();
  if (channel == nullptr || ack == nullptr) {
    return false;
  }
  const std::string body = EncodeCenterViewportBody();
  const Status sent = channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (!IsOk(sent)) {
    std::fprintf(stderr, "viewport_ack_truth: 发 viewport 失败（%s）\n", nycdesk::StatusName(sent));
    return false;
  }
  bool got_ack = false;
  nycdesk::test::PumpUntil(
      *channel, host.clock(), timeout_ms,
      [&got_ack, ack]() {
        if (!got_ack) {
          return false;
        }
        const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
        return encoded.encodes > 0 && encoded.width == ack->out_width &&
               encoded.height == ack->out_height;
      },
      [&got_ack, ack](std::string_view text) {
        if (got_ack || !nycdesk::protocol::LooksLikeViewportAck(text)) {
          return;
        }
        got_ack = nycdesk::protocol::DecodeViewportAck(text, ack);
      });
  return got_ack;
}

void CheckAckMatches(const nycdesk::protocol::ViewportAck& ack,
                     const nycdesk::test::EncodedInput& encoded) {
  // 好消息存在：真的有一帧进了编码器。没有这一条，下面所有"相等"都会被
  // "什么都没跑"满足（CREW：`grep -c X = 0` 也被空输出满足）。
  CHECK(encoded.encodes > 0);
  CHECK_EQ(static_cast<int>(ack.out_width), static_cast<int>(encoded.width));
  CHECK_EQ(static_cast<int>(ack.out_height), static_cast<int>(encoded.height));
  CHECK_EQ(static_cast<int>(encoded.stride), static_cast<int>(encoded.width) * 4);
}

std::size_t CountMarkerInFile(const std::string& path, const std::string& marker) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return 0;
  }
  const std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  std::size_t count = 0;
  for (std::size_t at = content.find(marker); at != std::string::npos;
       at = content.find(marker, at + marker.size())) {
    ++count;
  }
  return count;
}

}  // namespace

TEST(viewport_ack_truth_reports_real_encoded_size_without_scaler) {
  nycdesk::test::InProcessHost host;
  CHECK(host.Start(MakeConfig(/*with_scaler=*/false)));
  CHECK(host.Handshake(kPairCode));
  nycdesk::protocol::ViewportAck ack{};
  CHECK(ReportAndAwaitAck(host, &ack, 5000));
  const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
  const nycdesk::test::ScaledRegion scaled = nycdesk::test::ReadScaledRegion();

  // 没有缩放后端 = 一帧都没裁。ack 必须说整帧、原尺寸，而不是把计划报出去。
  CHECK_EQ(static_cast<int>(scaled.calls), 0);
  CHECK_EQ(static_cast<int>(ack.source_width), static_cast<int>(kSourceWidth));
  CHECK_EQ(static_cast<int>(ack.source_height), static_cast<int>(kSourceHeight));
  CHECK_EQ(static_cast<int>(ack.crop_x), 0);
  CHECK_EQ(static_cast<int>(ack.crop_y), 0);
  CHECK_EQ(static_cast<int>(ack.crop_w), static_cast<int>(kSourceWidth));
  CHECK_EQ(static_cast<int>(ack.crop_h), static_cast<int>(kSourceHeight));
  CHECK_EQ(static_cast<int>(ack.reason),
           static_cast<int>(nycdesk::protocol::ViewportReason::Geometry));
  CheckAckMatches(ack, encoded);
  // 对照：**计划**确实是裁剪（用产品自己的纯函数算一遍），而 ack 说的是整帧 ——
  // 这条差正是本用例要钉住的东西。没有这一条，"整帧"可能只是源帧本来就小。
  nycdesk::media::CropPlan plan{};
  nycdesk::protocol::ViewportReason planned = nycdesk::protocol::ViewportReason::Normal;
  const nycdesk::media::CropRequest request{
      kSourceWidth, kSourceHeight,
      nycdesk::media::NormRectQ16{kRectLeftQ16, kRectTopQ16, kRectWidthQ16, kRectHeightQ16},
      kDevicePxWidth, 2.0, 0};
  CHECK(nycdesk::media::ComputeViewportCrop(request, &plan, &planned));
  CHECK(plan.cropped);
  CHECK_EQ(static_cast<int>(plan.source_x), 160);
  CHECK_EQ(static_cast<int>(plan.source_y), 90);
  CHECK_EQ(static_cast<int>(plan.out_width), 320);
  CHECK_EQ(static_cast<int>(plan.out_height), 180);
  CHECK(encoded.width == kSourceWidth);
  host.Stop();
}

TEST(viewport_ack_truth_crops_for_real_with_scaler) {
  nycdesk::test::InProcessHost host;
  CHECK(host.Start(MakeConfig(/*with_scaler=*/true)));
  CHECK(host.Handshake(kPairCode));
  nycdesk::protocol::ViewportAck ack{};
  CHECK(ReportAndAwaitAck(host, &ack, 5000));
  const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
  const nycdesk::test::ScaledRegion scaled = nycdesk::test::ReadScaledRegion();

  // 裁剪窗口真的生效：缩放器收到的源矩形 == ack 的 crop_*，输出 == ack 的 out_* == 编码器输入。
  CHECK(scaled.calls > 0);
  CHECK_EQ(static_cast<int>(scaled.crop_x), static_cast<int>(ack.crop_x));
  CHECK_EQ(static_cast<int>(scaled.crop_y), static_cast<int>(ack.crop_y));
  CHECK_EQ(static_cast<int>(scaled.crop_w), static_cast<int>(ack.crop_w));
  CHECK_EQ(static_cast<int>(scaled.crop_h), static_cast<int>(ack.crop_h));
  CHECK_EQ(static_cast<int>(scaled.out_w), static_cast<int>(ack.out_width));
  CHECK_EQ(static_cast<int>(scaled.out_h), static_cast<int>(ack.out_height));
  CheckAckMatches(ack, encoded);
  // 1:1：输出正好等于可视区设备像素（这个场景的前提，不是被测结论）。
  CHECK_EQ(static_cast<int>(ack.out_width), static_cast<int>(kDevicePxWidth));
  CHECK_EQ(static_cast<int>(ack.out_height), static_cast<int>(kDevicePxHeight));
  CHECK_EQ(static_cast<int>(ack.reason),
           static_cast<int>(nycdesk::protocol::ViewportReason::Normal));
  host.Stop();
}

// ---------------------------------------------------------------------------
// 放大态整帧同样跟随自适应带宽上限（NYCD-506）
// ---------------------------------------------------------------------------
// 现场（NYCD-488 14:37:30）：主控端上报整块桌面（rect=0,0,1,1、scale=1.26、
// device_px=1580），宿主打出 `adaptive step=resolution 1920→1580`，但随后没有任何
// `video_scale`/`encoder_rebuild`，编码器仍按 1920×1080 出 200–300 KB 大帧。根因：
// ComputeViewportCrop 的整帧分支在 client_scale > 1 时把 out_width_cap 清零，自适应
// 目标宽度被丢掉。本用例在真 RunHost 里把「放大态整帧 + 带宽上限」走完一整跳：
// 编码器输入、缩放器输出与 ack 三处都必须是 480×270（源 640×360，scale=2.0）。
TEST(viewport_ack_truth_zoomed_full_frame_applies_bandwidth_cap) {
  nycdesk::test::SetRecordingScalerResamples(true);
  nycdesk::session::HostConfig config = MakeConfig(/*with_scaler=*/true);
  nycdesk::test::InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    nycdesk::test::SetRecordingScalerResamples(false);
    return;
  }
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000,
                                 []() { return nycdesk::test::ReadEncodedInput().encodes > 0; }));
  nycdesk::test::ResetEncodedInput();
  nycdesk::test::ResetScaledRegion();

  const std::string body = EncodeFullFrameViewportBody(/*device_width=*/480, /*device_height=*/270,
                                                       /*scale=*/2.0f);
  CHECK(IsOk(channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()))));
  bool got_ack = false;
  nycdesk::protocol::ViewportAck ack{};
  (void)nycdesk::test::PumpUntil(
      *channel, host.clock(), 5000,
      [&got_ack]() {
        const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
        return got_ack && encoded.encodes > 0 && encoded.width == 480u && encoded.height == 270u;
      },
      [&got_ack, &ack](std::string_view text) {
        if (got_ack || !nycdesk::protocol::LooksLikeViewportAck(text)) {
          return;
        }
        got_ack = nycdesk::protocol::DecodeViewportAck(text, &ack);
      });
  const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
  const nycdesk::test::ScaledRegion scaled = nycdesk::test::ReadScaledRegion();
  CHECK(got_ack);
  CHECK_EQ(static_cast<int>(encoded.width), 480);
  CHECK_EQ(static_cast<int>(encoded.height), 270);
  CHECK(scaled.calls > 0);
  CHECK_EQ(static_cast<int>(scaled.out_w), 480);
  CHECK_EQ(static_cast<int>(scaled.out_h), 270);
  CHECK_EQ(static_cast<int>(ack.out_width), 480);
  CHECK_EQ(static_cast<int>(ack.out_height), 270);
  CHECK_EQ(static_cast<int>(ack.reason),
           static_cast<int>(nycdesk::protocol::ViewportReason::Bandwidth));
  host.Stop();
  nycdesk::test::SetRecordingScalerResamples(false);
}


// ---------------------------------------------------------------------------
// ack 的 source_* 必须是**桌面**，不是这一拍交付的那一块（2026-12-05，NYCD-151）
// ---------------------------------------------------------------------------
// 现场：Android 主控经中继连 Windows（GDI 捕获），缩放 0.8x 拖动之后读数写着
// `整帧 572×1080 → 572×1080 (Normal)`，同一行还写着 `ack桌面 572×1080 ≠ 618`。
// 两句话一起读才是结论：ack 的 source 与 crop **相等**，而那一帧只有 572 宽 ——
// 它把「这一拍交付的那一块」当成了桌面。主控端按 source 反算归一矩形，
// 于是把这一块当成整块桌面铺满渲染区：画面比例与落点一起偏，而 ack 自身完全自洽。
//
// 为什么只有这条路径才现形：`--stimulus-bmp` 与「没有缩放后端」都交付整帧，那时
// source 与桌面尺寸恰好相等。本用例注入一只**GPU 交付型**后端
// （tests/support/delivering_capture_backend.hpp），让交付尺寸真的与桌面不同。

TEST(viewport_ack_truth_declares_desktop_not_delivered_frame) {
  // 桌面的物理像素是 640×360；后端接受几何请求之后，每一帧都是裁剪+缩放后的 320×180。
  nycdesk::test::DeliveringCaptureBackend backend(kSourceWidth, kSourceHeight);
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = 20;
  config.video_bitrate_kbps = 2000;
  config.static_skip = false;
  config.capture = &backend;
  nycdesk::test::ResetEncodedInput();

  nycdesk::test::InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    host.Stop();
    return;
  }
  // 先让它按整帧跑起来：源几何只有在一张**整帧**上才量得到（与产品的首帧同一条路）。
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000,
                                 []() { return nycdesk::test::ReadEncodedInput().encodes > 0; }));
  CHECK(backend.acquires() > 0);

  nycdesk::protocol::ViewportAck ack{};
  CHECK(ReportAndAwaitAck(host, &ack, 5000));
  const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();

  // 好消息先证：这一帧真的被裁成 320×180 交付了 —— 否则下面 source 的断言会被"整帧"满足。
  CHECK(backend.geometry_applied());
  CHECK_EQ(static_cast<int>(ack.crop_w), static_cast<int>(kDevicePxWidth));
  CHECK_EQ(static_cast<int>(ack.crop_h), static_cast<int>(kDevicePxHeight));
  CHECK_EQ(static_cast<int>(ack.out_width), static_cast<int>(kDevicePxWidth));
  CHECK_EQ(static_cast<int>(ack.out_height), static_cast<int>(kDevicePxHeight));
  CHECK_EQ(static_cast<int>(encoded.width), static_cast<int>(kDevicePxWidth));
  // 被测命题：source 报的是**桌面**，所以 crop/source = 一半，主控端才不会把这一块
  // 当成整块桌面。
  CHECK_EQ(static_cast<int>(ack.source_width), static_cast<int>(kSourceWidth));
  CHECK_EQ(static_cast<int>(ack.source_height), static_cast<int>(kSourceHeight));
  CHECK(ack.crop_w < ack.source_width);
  CHECK(ack.crop_h < ack.source_height);
  host.Stop();
}

// ---------------------------------------------------------------------------
// 「变清楚」的上限：上报可视区 → 按新几何编码的那一帧（2026-12-03，NYCD-125）
// ---------------------------------------------------------------------------
// 用户现场：「缩放变清楚的延迟会高」。松手/缩放到 1:1 之后，屏幕上什么时候换成按新几何
// 编码的那一帧，取决于 上报 → 算计划 → 裁剪/缩放 → 送进编码器 这一段。
//
// 断言钉的是**宿主这一侧能自己保证**的那一段：收到上报之后多久真的把新几何的帧交给了
// 编码器。300ms 是产品口径（本机实测 apply_ms=25、客户端 latency_ms=49，见
// reports/NYCD-125.md）；30fps 下一拍是 33ms，所以这个预算留足了 8 拍的余量，不是"钉死
// 一拍"的脆断言。
TEST(viewport_clear_budget_report_to_full_frame) {
  nycdesk::session::HostConfig config = MakeConfig(/*with_scaler=*/true);
  config.video_fps = 30;   // 33ms 一拍：预算里绝大部分该留给接线，而不是帧间隔
  nycdesk::test::InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    return;
  }
  // 先让它按整帧跑起来：没有这一段，"第一拍就裁好了"与"什么都没在跑"分不开。
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000,
                                 []() { return nycdesk::test::ReadEncodedInput().encodes > 0; }));
  nycdesk::test::ResetScaledRegion();

  const std::string body = EncodeCenterViewportBody();
  const std::uint64_t sent_us = host.clock().NowUs();
  CHECK(IsOk(channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()))));
  std::uint64_t landed_us = 0;
  (void)nycdesk::test::PumpUntil(*channel, host.clock(), 3000, [&landed_us, &host]() {
    const nycdesk::test::ScaledRegion scaled = nycdesk::test::ReadScaledRegion();
    const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
    if (scaled.calls > 0 && scaled.out_w == kDevicePxWidth && scaled.out_h == kDevicePxHeight &&
        encoded.width == kDevicePxWidth && encoded.height == kDevicePxHeight) {
      landed_us = host.clock().NowUs();
      return true;
    }
    return false;
  });
  // 好消息先证：真的有一张新几何的帧被裁出来了（没有这一条，下面的上限会被"什么都没发生"满足）。
  CHECK(landed_us != 0);
  CHECK(landed_us >= sent_us);
  const std::uint64_t elapsed_ms = landed_us >= sent_us ? (landed_us - sent_us) / 1000ull : 0;
  if (elapsed_ms > 300ull) {
    std::fprintf(stderr, "viewport→新几何帧 用了 %llu ms（预算 300）\n",
                 static_cast<unsigned long long>(elapsed_ms));
  }
  CHECK(elapsed_ms <= 300ull);
  CHECK_EQ(static_cast<int>(nycdesk::test::ReadEncodedInput().width),
           static_cast<int>(kDevicePxWidth));
  host.Stop();
}


// ---------------------------------------------------------------------------
// 存活上限（毫秒）：只用来抓"重建之后再也不出帧"，不是产品预算。
constexpr std::uint64_t kRebuildLivenessMs = 1000;

// 宿主僵死（2026-12-12）：改分辨率必须**新建**编码器，不许拿活动编码器 Configure
// ---------------------------------------------------------------------------
// 现场：viewport 1920x1080 → 1216x684 之后宿主不再推进，pid 10208 的崩溃处理器留下
// 0 字节 dump；pid 32004 的同类崩溃打在 nvEncMFTH264x.dll（RTWorkQ 工作线程）里。
// 平台层的根因是"异步 MFT 被当同步用"（见 mf_common.hpp），会话层的纪律是第二条：
// 已出过帧的编码器不换媒体类型。假编码器按这条契约在"活动实例被 Configure 改尺寸"时
// 拒绝并自毁，于是修前的行为是**再也没有新几何帧**（下面第一条断言直接红）。
//
// 判据是"会推进"，不是"重建有多快"：这里是**存活上限** kRebuildLivenessMs，不是产品
// 的 300ms 首帧预算（那个由 tools/hil/viewport_switch_bench.py 的 LATENCY_BUDGET_MS 量）。
// 用例名因此不承诺 "within_budget" —— 名字说预算、断言却宽 3 倍，会让人以为 300ms 有人守着。
TEST(viewport_resize_rebuilds_encoder_and_frame_lands) {
  // 要验线上序号就必须真的出包：kNone 模式下 TakePacket 恒 NotFound，一条 keyframe_idr 都
  // 不会有，序号断言会被"什么都没发生"满足（本仓库记过这个反面教材）。
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  // 从启动前就开始抓：会话开头那颗 IDR 也要算进序号序列，否则"只看到一颗"会让下面
  // 的单调性断言被"什么都没发生"满足。
  const std::string log_path = nycdesk::test::TempLogPath("resize_wire_id");
  nycdesk::test::StdoutCapture capture(log_path);
  nycdesk::session::HostConfig config = MakeConfig(/*with_scaler=*/true);
  nycdesk::test::InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    host.Stop();
    return;
  }
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000,
                                 []() { return nycdesk::test::ReadEncodedInput().encodes > 0; }));
  // 基线清零：下面数的"新建了几颗"只属于这次 resize。
  nycdesk::test::ResetEncodedInput();
  // 线上序号也一起验（见用例开头）：编码器重建会从 0 重新数，对端组帧器把序号回退当成
  // "过期帧"丢，2026-12-12 CI 的 session_recovery 就是这么红的（last=1280x720）。
  const std::uint64_t sent_us = host.clock().NowUs();
  const std::string body = EncodeCenterViewportBody();
  CHECK(IsOk(channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()))));
  // 编码在独立线程：编码器记录到新几何只说明 worker 开始编了，帧还没被会话循环取走发出去。
  // 本用例的命题是"新几何的帧真的落到了线上"，所以等到第二颗 video_keyframe 日志出现
  // （第一颗会话开头，第二颗重建后）再收工；只等编码记录会在 host 取包前 Stop，偶发漏掉第二颗。
  std::uint64_t landed_us = 0;
  (void)nycdesk::test::PumpUntil(*channel, host.clock(), 2000, [&landed_us, &host, &log_path]() {
    const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
    if (encoded.encodes > 0 && encoded.width == kDevicePxWidth &&
        encoded.height == kDevicePxHeight &&
        CountMarkerInFile(log_path, "video_keyframe frame_id=") >= 2) {
      landed_us = host.clock().NowUs();
      return true;
    }
    return false;
  });
  // 红点：修前这里 landed_us 恒为 0（活动编码器被 Configure 拒绝后不再出帧）。
  CHECK(landed_us != 0);
  const std::uint64_t elapsed_ms = landed_us >= sent_us ? (landed_us - sent_us) / 1000ull : 0;
  if (elapsed_ms > kRebuildLivenessMs) {
    std::fprintf(stderr, "resize 到新几何帧用了 %llu ms（预算 1000）\n",
                 static_cast<unsigned long long>(elapsed_ms));
  }
  CHECK(elapsed_ms <= kRebuildLivenessMs);
  const nycdesk::test::EncoderLifecycle life = nycdesk::test::ReadEncoderLifecycle();
  CHECK_EQ(static_cast<int>(life.live_reconfigures), 0);  // 没人拿活动编码器改媒体类型
  CHECK(life.creates >= 1);                               // 确实新建了一颗（修前是 0）
  host.Stop();

  // 看宿主真的发出去的 IDR 序号：重建之后那颗必须比之前的更大。
  const std::string log = capture.Read();
  std::vector<std::uint32_t> idr_ids;
  const std::string marker = "video_keyframe frame_id=";
  for (std::size_t at = log.find(marker); at != std::string::npos; at = log.find(marker, at + 1)) {
    idr_ids.push_back(static_cast<std::uint32_t>(std::strtoul(log.c_str() + at + marker.size(), nullptr, 10)));
  }
  CHECK(idr_ids.size() >= 2);  // 会话开头一颗 + 改尺寸后那颗
  bool increasing = idr_ids.size() >= 2;
  for (std::size_t i = 1; i < idr_ids.size(); ++i) {
    if (idr_ids[i] <= idr_ids[i - 1]) {
      increasing = false;
    }
  }
  CHECK(increasing);  // 序号回退 = 对端把新几何的帧全当 TooOld 丢掉
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kNone);
}

// 异步编码失败退避（NYCD-511 M1）：Encode 只是入队并返回 Ok，worker 持续失败只在
// TakePacket 上暴露。成功记账若留在 Encode 入队处，每帧都会 NoteHealthy 清零故障计数，
// 阈值 2 永远到不了，编码器坏掉后永不重建。判据：连续两帧取包失败内必须新建编码器。
TEST(viewport_ack_truth_async_encoder_failure_rebuilds_within_two_frames) {
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  nycdesk::session::HostConfig config = MakeConfig(/*with_scaler=*/false);
  nycdesk::test::SetRecordingEncoderFailEncode(true);
  nycdesk::test::InProcessHost host;
  const bool started = host.Start(config);
  const bool handshook = started && host.Handshake(kPairCode);
  bool rebuilt = false;
  if (handshook && host.channel() != nullptr) {
    rebuilt = nycdesk::test::PumpUntil(*host.channel(), host.clock(), 2000, []() {
      const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
      const nycdesk::test::EncoderLifecycle life = nycdesk::test::ReadEncoderLifecycle();
      return encoded.encodes >= 2 && life.creates >= 2;
    });
  }
  nycdesk::test::SetRecordingEncoderFailEncode(false);
  host.Stop();
  const nycdesk::test::EncodedInput encoded = nycdesk::test::ReadEncodedInput();
  const nycdesk::test::EncoderLifecycle life = nycdesk::test::ReadEncoderLifecycle();
  std::printf("  async_failure encodes=%llu creates=%llu live_reconfigures=%llu\n",
              static_cast<unsigned long long>(encoded.encodes),
              static_cast<unsigned long long>(life.creates),
              static_cast<unsigned long long>(life.live_reconfigures));
  CHECK(started);
  CHECK(handshook);
  CHECK(rebuilt);
  CHECK(encoded.encodes >= 2);
  CHECK(life.creates >= 2);
  CHECK_EQ(static_cast<int>(life.live_reconfigures), 0);
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kNone);
}

// ---------------------------------------------------------------------------
// 释放判据：静默 3 秒**不**放键，对端收工才放（2026-12-03，审查 1.1）
// ---------------------------------------------------------------------------
// 现场形态：用户按住左键拖窗口、手停 3 秒不动 → 会话层判"这个方向 3 秒没字节"并
// Fire(SilentTimeout)，宿主把它当成会话结束去 ReleaseAll → 抓取中途掉手。
// 判据收窄之后：SilentTimeout 只记一行日志；Bye / 致命错误 / 通道关闭 / 本地关闭才放键。
//
// 为什么真跑 RunHost：被测的是一条**接线**（会话事件 → 注入层），任何一层单独测都得在夹具里
// 把这条线重写一遍（NYCD-18：夹具与实现错在同一个假设上，单测永远绿）。断言落在记录型输入
// 后端上：它代表平台边界，"到没到"是它说了算，`input_stats` 说不了。

namespace {

std::string ReadRecord(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool SendJson(nycdesk::transport::Channel& channel, const std::string& body) {
  return nycdesk::IsOk(channel.SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size())));
}

}  // namespace

TEST(session_release_keeps_keys_on_silent_timeout_and_releases_on_bye) {
  namespace proto = nycdesk::protocol;
  const std::string record_path =
      (std::filesystem::temp_directory_path() /
       ("nycdesk-release-" +
        std::to_string(static_cast<unsigned long long>(::GetCurrentProcessId())) + "-" +
        std::to_string(static_cast<unsigned long long>(::GetTickCount64())) + ".txt"))
          .string();
  nycdesk::test::RecordingInputBackend backend(record_path);
  CHECK(backend.ok());

  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.input = &backend;
  config.video = false;  // 与画面无关：不建编码器，就没有"编码失败"这条噪声路径

  nycdesk::test::InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    return;
  }

  proto::Input down{};
  down.kind = proto::InputKind::MouseButton;
  down.seq = 1;
  down.button = proto::MouseButton::Left;
  down.down = true;
  CHECK(SendJson(*channel, proto::EncodeInput(down)));
  // 先证明"键真的按下了"：没有这一条，下面两条"没有释放"会被「什么都没发生」满足。
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000, [&record_path]() {
    return ReadRecord(record_path).find("mouse_button left down") != std::string::npos;
  }));

  // 手停 3.2 秒：会话层在这一段时间里 Fire(SilentTimeout)。
  const std::uint64_t until_us = host.clock().NowUs() + 3200ull * 1000ull;
  (void)nycdesk::test::PumpUntil(*channel, host.clock(), 6000,
                                 [&host, until_us]() { return host.clock().NowUs() >= until_us; });

  const std::string silent = ReadRecord(record_path);
  CHECK(silent.find("mouse_button left down") != std::string::npos);
  // ★ 红点：把释放判据改回"任何 cause 都放"，这两条立刻红。
  CHECK(silent.find("release_all") == std::string::npos);
  CHECK(silent.find("mouse_button left up") == std::string::npos);

  // 静默窗口之后再按下一条键：这是"闩锁被提前吃掉"的唯一可观测形态 —— 老代码在 3 秒那一刻
  // 已经放过一次（闩锁置位），此刻按下的键在 Bye 时就放不掉了（COL-86 那台"连续 aaaa…"的入口）。
  // 扫描码由**产品自己的表**翻译，不在夹具里另写一个 0x1E（NYCD-18：夹具与实现各写一份编码，
  // 33 个用例全绿而真机一个都不落）。
  nycdesk::ScanCode scan_a = 0;
  CHECK(nycdesk::input::TryVkToScanCode('A', &scan_a));
  proto::Input key_down{};
  key_down.kind = proto::InputKind::Key;
  key_down.seq = 2;
  key_down.scan_code = scan_a;
  key_down.down = true;
  CHECK(SendJson(*channel, proto::EncodeInput(key_down)));
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 3000, [&record_path, scan_a]() {
    char want[48];
    std::snprintf(want, sizeof(want), "key down scan=0x%04X", static_cast<unsigned>(scan_a));
    return ReadRecord(record_path).find(want) != std::string::npos;
  }));

  proto::Bye bye{};
  bye.code = "normal";
  CHECK(SendJson(*channel, proto::EncodeBye(bye)));
  CHECK(nycdesk::test::PumpUntil(*channel, host.clock(), 5000, [&record_path]() {
    return ReadRecord(record_path).find("mouse_button left up") != std::string::npos;
  }));
  const std::string after = ReadRecord(record_path);
  const std::size_t release_at = after.find("release_all");
  const std::size_t up_at = after.find("mouse_button left up");
  CHECK(release_at != std::string::npos);
  CHECK(up_at != std::string::npos);
  CHECK(release_at != std::string::npos && up_at != std::string::npos && release_at < up_at);
  // 静默窗口之后按下的那条键也必须被同一次释放抬起（闩锁在的话它不会）。
  char key_up[48];
  std::snprintf(key_up, sizeof(key_up), "key up scan=0x%04X", static_cast<unsigned>(scan_a));
  const std::size_t key_up_at = after.find(key_up);
  CHECK(key_up_at != std::string::npos);
  CHECK(key_up_at != std::string::npos && release_at < key_up_at);

  host.Stop();
  std::error_code error;
  std::filesystem::remove(std::filesystem::path(record_path), error);
}


// ---------------------------------------------------------------------------
// IDR 的账 / 视频发送失败（2026-12-03，审查 6.3 与 3.3）
// ---------------------------------------------------------------------------
// 两条判据在用户那里是同一件事：**弱网下花屏时间长，而面板上每个数字都正常**。
//   * 6.3：IDR 的账记在"请求"处，于是请求成功但那一帧被编码器吞掉/被丢掉时，账上多一颗、
//     画面上没有，闸门还会拿这颗不存在的 IDR 去压下一次请求（backoff 30 帧）。
//   * 3.3：发送失败只落一行 stderr，面板上永远是 0 丢帧。
// 断言落在两处**产品自己的输出**上：假编码器交出的包（代表"真的出了 IDR"）与宿主收工时
// 打的 `video_idr ...` 那一行。宿主 stdout 在用例期间被接到一个临时文件 —— 这是进程内跑
// RunHost 时必须付的代价（真宿主进程才有独立 stdout），也是 host_parent_gone 那套
// "读子进程日志"的进程内等价物。

namespace {

// 宿主 stdout 的接管夹具已抽到 tests/support/stdout_capture.hpp（NYCD-133 的
// host_black_frame 用例也要同一份："宿主这一侧说了什么"必须从产品自己的输出里读）。
using nycdesk::test::StdoutCapture;

/** 出包模式下的宿主配置：小帧、关闭静止跳帧（每拍都要有一帧进编码器）。 */
nycdesk::session::HostConfig MakePacketConfig() {
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = 20;
  config.video_bitrate_kbps = 2000;
  config.static_skip = false;
  std::vector<std::uint8_t> frame(64u * 64u * 4u, 0x30u);
  config.stimulus_frames.push_back(std::move(frame));
  config.stimulus_frame_width = 64;
  config.stimulus_frame_height = 64;
  config.stimulus_frame_interval_ms = 33;
  return config;
}

}  // namespace

TEST(session_video_idr_accounting_follows_the_real_idr) {
  namespace proto = nycdesk::protocol;
  nycdesk::test::ResetEncoderPacketRecord();
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  // 前两次 RequestKeyframe 被编码器"吞掉"：它回 Ok，但不出 IDR —— 正是 6.3 说的那种
  // "请求成功但画面上没有"的现场。
  //
  // 为什么是 2 而不是 1：第一次是**会话开头**那颗（NYCD-152：宿主在每个会话的第一拍无条件
  // 要一颗 IDR，见 host_runner 的 `first_frame_session_start`）。本用例要验的"被吞掉的
  // 对端请求"从第二次算起，所以注入次数跟着加一 —— 账目里多出的正是那颗契约 IDR。
  nycdesk::test::SetEncoderIgnoredRequests(2);

  const std::string log_path = nycdesk::test::TempLogPath("idr");
  StdoutCapture capture(log_path);
  CHECK(capture.active());

  nycdesk::test::InProcessHost host;
  const bool started = host.Start(MakePacketConfig());
  bool handshaken = false;
  bool frames_flowed = false;
  bool first_request_seen = false;
  bool second_request_seen = false;
  bool honored_seen = false;
  if (started) {
    handshaken = host.Handshake(kPairCode);
  }
  if (handshaken) {
    nycdesk::transport::Channel* channel = host.channel();
    // 先让帧流起来：闸门的 backoff 判据问的是"距上一颗真 IDR 过了多少帧"，要有帧才谈得上
    // "过了很多帧"。35 帧 > 闸门里写死的 30 帧窗口。
    frames_flowed = nycdesk::test::PumpUntil(*channel, host.clock(), 6000, []() {
      return nycdesk::test::ReadEncoderPacketRecord().packets >= 35;
    });
    const auto send_request = [channel]() {
      proto::KeyframeRequest request{};
      request.reason = proto::KeyframeReason::Gap;
      request.frame_id = 0;
      request.stream_id = 0;
      const std::string body = proto::EncodeKeyframeRequest(request);
      return nycdesk::IsOk(channel->SendMessage(nycdesk::MakeSpan(
          reinterpret_cast<const std::uint8_t*>(body.data()), body.size())));
    };
    if (send_request()) {
      first_request_seen = nycdesk::test::PumpUntil(*channel, host.clock(), 3000, []() {
        return nycdesk::test::ReadEncoderPacketRecord().request_calls >= 1;
      });
    }
    // 闸门的 500ms 合并窗口过去之后再请求：这一条才是被测的那次。
    const std::uint64_t until_us = host.clock().NowUs() + 600ull * 1000ull;
    (void)nycdesk::test::PumpUntil(*channel, host.clock(), 3000,
                                   [&host, until_us]() { return host.clock().NowUs() >= until_us; });
    if (first_request_seen && send_request()) {
      second_request_seen = nycdesk::test::PumpUntil(*channel, host.clock(), 3000, []() {
        return nycdesk::test::ReadEncoderPacketRecord().request_calls >= 2;
      });
    }
    // 等这一颗真的被编码器交出来：不收工太快，否则"请求挂着还没兑现"会被算成未兑现，
    // 而本用例要断言的正是"兑现了的那一颗不算未兑现"。
    if (second_request_seen) {
      honored_seen = nycdesk::test::PumpUntil(*channel, host.clock(), 3000, [&log_path]() {
        return nycdesk::test::ReadEncoderPacketRecord().keyframes >= 2 &&
               CountMarkerInFile(log_path, "video_keyframe frame_id=") >= 2;
      });
    }
  }
  host.Stop();  // 收工时 print_video_stats 才会打 video_idr 那一行
  const std::string log = capture.Read();
  const nycdesk::test::EncoderPacketRecord record = nycdesk::test::ReadEncoderPacketRecord();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kNone);
  nycdesk::test::SetEncoderIgnoredRequests(0);

  CHECK(started);
  CHECK(handshaken);
  CHECK(frames_flowed);
  // ★ 红点：账记在"请求"处时，第二次请求被 backoff 闸门压掉，这两条先红。
  //   编码器被调用三次 = 会话开头那颗 + 两次对端请求都真的到了编码器（一次被吞掉、一次兑现）。
  CHECK_EQ(static_cast<int>(record.request_calls), 3);
  CHECK_EQ(static_cast<int>(record.ignored_requests), 2);
  CHECK(first_request_seen);
  CHECK(second_request_seen);
  CHECK(honored_seen);
  // 好消息存在：真的出了 IDR（首包 + 兑现的那一次），否则下面的"未兑现=1"会被"什么都没出"满足。
  CHECK(record.keyframes >= 2);

  // 产品自己吐出的账：请求 3 次（含会话开头那颗）、其中 1 次没兑现、闸门没吞（gate_suppressed=0）、
  // 发送失败 0。这一行就是排障时能对上"用户说花屏"的那一格。
  const std::size_t at = log.find("video_idr ");
  CHECK(at != std::string::npos);
  if (at != std::string::npos) {
    const std::string line = log.substr(at, log.find('\n', at) - at);
    CHECK(line.find("video_idr requests=3 ") != std::string::npos);
    CHECK(line.find("unfulfilled=1 ") != std::string::npos);
    CHECK(line.find("gate_suppressed=0 ") != std::string::npos);
    CHECK(line.find("send_failures=0") != std::string::npos);
  }
}

TEST(session_video_send_failure_is_counted) {
  nycdesk::test::ResetEncoderPacketRecord();
  // 空包 = 宿主侧 SendEncodedFrame 必返回 InvalidArgument（video_wire.cpp 的入口检查），
  // 也就是"这一帧没发出去"那条路径。
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitEmptyPackets);

  const std::string log_path = nycdesk::test::TempLogPath("sendfail");
  StdoutCapture capture(log_path, /*capture_stderr=*/true);
  CHECK(capture.active());

  nycdesk::test::InProcessHost host;
  const bool started = host.Start(MakePacketConfig());
  bool handshaken = false;
  bool attempted = false;
  if (started) {
    handshaken = host.Handshake(kPairCode);
  }
  if (handshaken) {
    attempted = nycdesk::test::PumpUntil(*host.channel(), host.clock(), 6000, [&log_path]() {
      return nycdesk::test::ReadEncoderPacketRecord().packets >= 5 &&
             CountMarkerInFile(log_path, "丢弃 frame_id=") >= 5;
    });
  }
  host.Stop();
  const std::string log = capture.Read();
  const nycdesk::test::EncoderPacketRecord record = nycdesk::test::ReadEncoderPacketRecord();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kNone);

  CHECK(started);
  CHECK(handshaken);
  CHECK(attempted);
  CHECK(record.packets >= 5);  // 夹具真的产了包（否则"失败数"必然是 0，那是假绿）

  // 一帧都没发出去：tx 帧数必须是 0（"没有坏东西"与"好东西存在"两侧都要断言）。
  const std::size_t tx = log.find("video_tx frames=");
  CHECK(tx != std::string::npos);
  if (tx != std::string::npos) {
    CHECK(log.compare(tx, std::string("video_tx frames=0 ").size(), "video_tx frames=0 ") == 0);
  }
  // ★ 红点：改动前这一行里根本没有 send_failures 字段（数字永远查不出来）。
  const std::size_t at = log.find("video_idr ");
  CHECK(at != std::string::npos);
  if (at != std::string::npos) {
    const std::string line = log.substr(at, log.find('\n', at) - at);
    const std::string field_name = "send_failures=";
    const std::size_t field = line.find(field_name);
    CHECK(field != std::string::npos);
    if (field != std::string::npos) {
      const long counted = std::strtol(line.c_str() + field + field_name.size(), nullptr, 10);
      CHECK(counted >= 5);  // 至少把探针产出的那 5 帧都数到了
    }
  }
}

// 「每个会话的第一拍就主动要一颗 IDR」（NYCD-152）。
//
// 现场（2026-12-05，断开后第二次连接黑屏）：`收帧 30 · 首帧=无 · 解码器: 已启动 未上报` ——
// 帧在到，但主控端的新解码器一个 IDR 也没等到。宿主这一侧的问题是：会话开头**从来没有人
// 要过** IDR，首包是不是 IDR 完全靠编码器自觉（`--serve` 每场都会新建编码器，但产品没有
// 任何一条判据盯住"新会话的第一包必须是 IDR"）。主控端换了新会话就是一套干净的解码器，
// 首包是 P 帧的话它只能一直等下一颗 GOP —— 而按需 IDR 闸门还要看"距上一颗多久"，
// 于是第二次连接可以黑到用户放弃。
//
// 判据（两条同时成立才算"真的做到了"）：
//   1. 宿主自己吐出 `keyframe_force reason=first_frame_session_start`；
//   2. 同一场会话里编码器**真的**被请求过（`request_calls ≥ 1`），而且真的有帧流出
//      （`packets ≥ 1`）—— 否则"没出现某行"会被"什么都没跑"满足（CREW：好东西存在）。
// 跑两场连续会话：第二次连接是现场那一形态，只钉第一场等于没钉。
TEST(session_first_frame_idr_on_every_session) {
  namespace test = nycdesk::test;
  const char* const kMark = "keyframe_force reason=first_frame_session_start";
  int sessions_with_request = 0;
  int sessions_with_frames = 0;
  int marks_total = 0;
  std::string first_log;
  for (int index = 0; index < 2; ++index) {
    test::ResetEncoderPacketRecord();
    test::SetEncoderPacketMode(test::EncoderPacketMode::kEmitPackets);
    // 不注入"编码器吞掉请求"：本用例要的是宿主**发出请求**这个事实，不是它是否兑现。
    test::SetEncoderIgnoredRequests(0);
    const std::string tag = index == 0 ? "idr_session_1" : "idr_session_2";
    const std::string path = test::TempLogPath(tag.c_str());
    StdoutCapture capture(path);
    nycdesk::test::InProcessHost host;
    bool started = host.Start(MakePacketConfig());
    bool handshook = false;
    bool flowed = false;
    if (started) {
      handshook = host.Handshake(kPairCode);
    }
    if (handshook) {
      flowed = nycdesk::test::PumpUntil(*host.channel(), host.clock(), 3000, []() {
        return test::ReadEncoderPacketRecord().packets >= 1;
      });
    }
    const test::EncoderPacketRecord record = test::ReadEncoderPacketRecord();
    host.Stop();
    const std::string log = capture.Read();
    std::error_code ignored;
    std::filesystem::remove(std::filesystem::path(path), ignored);
    if (index == 0) {
      first_log = log;
    }
    CHECK(started);
    CHECK(handshook);
    CHECK(flowed);
    if (flowed) {
      ++sessions_with_frames;
    }
    if (record.request_calls >= 1) {
      ++sessions_with_request;
    }
    std::size_t at = 0;
    while ((at = log.find(kMark, at)) != std::string::npos) {
      ++marks_total;
      at += std::char_traits<char>::length(kMark);
    }
  }
  test::SetEncoderPacketMode(test::EncoderPacketMode::kNone);
  // ★ 红点：加会话开头这一跳之前，`keyframe_force` 一次都不出现（宿主从没要过 IDR）。
  CHECK_EQ(marks_total, 2);
  CHECK_EQ(sessions_with_request, 2);
  CHECK_EQ(sessions_with_frames, 2);
  // 同一场会话里也不许刷屏：一拍一颗就够（闸门的 500ms 合并窗口之外没有别的请求方）。
  CHECK(first_log.find(kMark) != std::string::npos);
}

// ---------------------------------------------------------------------------
// 解码器重建之后，对端的恢复请求不许被闸门压掉（COL-264）
// ---------------------------------------------------------------------------
// 现场（2026-12-11，0.5.12 / PKT110）：锁屏 5 秒再解锁，会话还在、画面不回来。客户端
// `first_frame=none … frames=16 decoder=true size=unreported`（新解码器一个 IDR 都没吃到，
// 连 OUTPUT_FORMAT_CHANGED 都没来过），宿主 `video_tx frames=16 keyframes=3 skipped=575`
// —— 16 帧之后再也没发过一帧，而对端一直在请求。
//
// 成因：锁屏销毁 Surface 的那几秒里对端**没有解码器**，收到的帧被它直接丢掉；解锁后新的
// 解码器必须从 IDR 起解，于是它发 `keyframe_request`。而按需 IDR 闸门把"对端自报收到过帧"
// 当成"上一颗 IDR 到了对端（还能解开）"的证据 —— 那几帧正是在没有解码器时收到的。
// 静止桌面上 `frames_since_idr` 永远到不了闸门的 30 帧窗口（`skipped=575` 就是这个死寂），
// 于是**之后每一次**请求都被 Backoff：与 NYCD-150 同一个闩死形状，只是这次闩在另一条
// 同样"看起来像证据"的量上。
//
// 判据两条同时成立才算真的做到：宿主把请求交给编码器（`request_calls` 长大）、且**线上**
// 真的出现一颗 keyframe 包。只断言"某行没出现"会被"什么都没跑"满足（CREW：好东西存在）。

namespace {

/** 「静止桌面 + 对端说我没有画面」这一次请求的全过程留痕。 */
struct StaticDesktopRequest {
  bool started{false};
  bool handshook{false};
  bool first_frame_on_wire{false};
  bool feedback_consumed{false};
  std::uint32_t wire_keyframes{0};
  std::uint32_t request_calls{0};
  /** 产品自己的账：`video_idr requests=… gate_suppressed=…`（宿主收工时打）。 */
  std::uint32_t idr_requests{0};
  std::uint32_t gate_suppressed{0};
  std::string log;
};

/**
 * 从宿主收工时那一行里读**计数**（只取字段名 + 数字，判据是数不是措辞）。
 *
 * 为什么不直接 `find("reason=backoff")`：那一位取决于 `frames_since_idr` 与 500ms 合并窗口
 * 哪个先命中 —— 2 核 CI runner 上会换成 `reason=rate`，断言就成了"判机器快慢"
 * （2026-12-11 PR #16 的守卫用例正是这样红的两次）。
 */
std::uint32_t CountInLine(const std::string& log, const char* field) {
  const std::size_t at = log.find(field);
  if (at == std::string::npos) {
    return 0;
  }
  std::size_t index = at;
  while (index < log.size() && (log[index] < '0' || log[index] > '9')) {
    ++index;
  }
  std::uint32_t value = 0;
  while (index < log.size() && log[index] >= '0' && log[index] <= '9') {
    value = value * 10u + static_cast<std::uint32_t>(log[index] - '0');
    ++index;
  }
  return value;
}

/**
 * 三个条件缺一不可，缺了就不再是现场形状：
 *   * 静止桌面（`static_skip`）：现场 `skipped=575`，`frames_since_idr` 到不了 30 帧窗口；
 *   * 对端自报收到过帧：闸门只在"有证据"时才走退避分支（不发反馈的老客户端由 NYCD-150
 *     那条路覆盖，行为与改前逐字节相同）；
 *   * 对端请求：这是它唯一能说"我没有画面"的出口。
 */
StaticDesktopRequest RunStaticDesktopRequest(nycdesk::protocol::KeyframeReason reason) {
  namespace proto = nycdesk::protocol;
  namespace t = nycdesk::test;
  t::ResetEncoderPacketRecord();
  t::SetEncoderPacketMode(t::EncoderPacketMode::kEmitPackets);
  t::SetEncoderIgnoredRequests(0);

  StaticDesktopRequest out;
  const std::string path = t::TempLogPath("idr_recovery");
  StdoutCapture capture(path);
  {
    t::InProcessHost host;
    nycdesk::session::HostConfig config = MakePacketConfig();
    config.static_skip = true;  // 桌面一动不动：按产品语义只该发首帧与 IDR
    out.started = host.Start(config);
    if (out.started) {
      out.handshook = host.Handshake(kPairCode);
    }
    nycdesk::transport::Channel* channel = host.channel();
    const auto count_wire = [&out](std::string_view message) {
      // 只用产品自己的判别键认定"这是媒体包"：UnpackMediaHeader 不做魔数校验，
      // 拿 JSON 帧去解也能解出一组像模像样的字段（真发生过：一条 30 字节的 JSON
      // 被算成一颗 keyframe）。
      const nycdesk::ByteSpan span =
          nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
      if (!nycdesk::media::LooksLikeMediaPacket(span)) {
        return;
      }
      proto::MediaHeader header{};
      if (!proto::UnpackMediaHeader(span.data, span.size, &header)) {
        return;
      }
      if ((header.flags & (1u << static_cast<unsigned>(proto::MediaFlags::Keyframe))) != 0) {
        ++out.wire_keyframes;
      }
    };
    // 宿主把收到的 `session.video_feedback` 转述进 `session.stats.rx_frames`
    // （host_runner.cpp:5024）。等到它非 0，才算"这条反馈真的被吃了" —— 否则闸门那一边
    // 的 `peer_feedback_seen` 还是 false，判据会跳到另一条分支（CI 上就这样红过一次）。
    const auto tick_and_watch = [&](std::string_view message) {
      count_wire(message);
      if (message.empty() || message[0] != '{') {
        return;
      }
      const std::size_t at = message.find("\"rx_frames\":");
      if (at == std::string_view::npos) {
        return;
      }
      std::size_t index = at + 12;
      long value = 0;
      while (index < message.size() && message[index] >= '0' && message[index] <= '9') {
        value = value * 10 + (message[index] - '0');
        ++index;
      }
      if (value > 0) {
        out.feedback_consumed = true;
      }
    };
    if (out.handshook) {
      out.first_frame_on_wire = t::PumpUntil(
          *channel, host.clock(), 3000,
          []() { return t::ReadEncoderPacketRecord().packets >= 1; }, tick_and_watch);
    }
    if (out.first_frame_on_wire) {
      // 对端自报「这一秒我收到 1 帧」：现场那几帧的等价物 —— 它们在**没有解码器**时收到。
      proto::VideoFeedback feedback{};
      feedback.recv_bytes = 900;
      feedback.interval_ms = 1000;
      feedback.recv_frames = 1;
      (void)SendJson(*channel, proto::EncodeVideoFeedback(feedback));
      // 先把「反馈已被宿主吃掉」变成可观测的事实（stats 里出现它），再等过闸门的 500ms
      // 合并窗口。按时间猜在忙碌的 CI runner 上会换判据（Merge 而不是 Backoff）——
      // 2026-12-11 的 PR #16 就这样红过一次。
      (void)t::PumpUntil(*channel, host.clock(), 4000,
                         [&out]() { return out.feedback_consumed; }, tick_and_watch);
      const std::uint64_t until_us = host.clock().NowUs() + 600ull * 1000ull;
      (void)t::PumpUntil(*channel, host.clock(), 2000,
                         [&host, until_us]() { return host.clock().NowUs() >= until_us; },
                         tick_and_watch);
      proto::KeyframeRequest request{};
      request.reason = reason;
      request.frame_id = 0;
      request.stream_id = 0;
      (void)SendJson(*channel, proto::EncodeKeyframeRequest(request));
      // 等到线上出现第二颗 keyframe（改前：永远等不到，预算耗尽后返回 false）。
      (void)t::PumpUntil(*channel, host.clock(), 2500,
                         [&out]() { return out.wire_keyframes >= 2; }, tick_and_watch);
    }
    out.request_calls = static_cast<std::uint32_t>(t::ReadEncoderPacketRecord().request_calls);
    host.Stop();  // 收工时产品才会打 video_idr 那一行
  }
  out.log = capture.Read();
  out.idr_requests = CountInLine(out.log, "video_idr requests=");
  out.gate_suppressed = CountInLine(out.log, "gate_suppressed=");
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(path), ignored);
  t::SetEncoderPacketMode(t::EncoderPacketMode::kNone);
  return out;
}

}  // namespace

// 现场形状：静止桌面 + 对端自报收到帧 + 一次 Recovery 请求 → 必须给 IDR。
TEST(host_idr_recovery_survives_static_desktop) {
  const StaticDesktopRequest result = RunStaticDesktopRequest(nycdesk::protocol::KeyframeReason::Recovery);
  CHECK(result.started);
  CHECK(result.handshook);
  // 好东西存在：首帧真的上路了（否则下面"没等到第二颗"会被"一颗都没发"满足）。
  CHECK(result.first_frame_on_wire);
  CHECK(result.feedback_consumed);
  // ★ 红点：闸门拿"对端收到过帧"当证据时，这两条同时红 —— 请求停在会话开头那一颗，
  //   线上也永远只有那一颗 IDR。
  CHECK(result.request_calls >= 2);
  CHECK(result.wire_keyframes >= 2);
  // 产品自己的账对得上：请求都被答应（≥2）、闸门一次都没压。
  CHECK(result.idr_requests >= 2);
  CHECK_EQ(static_cast<int>(result.gate_suppressed), 0);
}

// 雪崩防线必须留着：Gap（组帧器判出跨帧跳跃，解码器本身活着）在同样的静止桌面上照旧退避
// —— 对端收到了帧、`frames_since_idr` 还没到 30，再发一颗大 IDR 只会把链路拖得更糟。
TEST(host_idr_gap_request_still_backs_off) {
  const StaticDesktopRequest result = RunStaticDesktopRequest(nycdesk::protocol::KeyframeReason::Gap);
  CHECK(result.started);
  CHECK(result.handshook);
  CHECK(result.first_frame_on_wire);
  CHECK(result.feedback_consumed);
  // 判事实：Gap 请求**没有**到编码器、线上没有第二颗 IDR，而产品账上多了一次"被闸门压掉"。
  // 压它的理由是 rate（500ms 合并）还是 backoff（雪崩窗口）取决于机器快慢，不是判据。
  CHECK_EQ(static_cast<int>(result.request_calls), 1);
  CHECK_EQ(static_cast<int>(result.wire_keyframes), 1);
  CHECK_EQ(static_cast<int>(result.idr_requests), 1);
  CHECK(result.gate_suppressed >= 1);
}

// ---------------------------------------------------------------------------
// 每一路视频流各自的 IDR（NYCD-256）
//
// 现场：被控端摄像头灯亮、`camera_live fps=15 kbps≈800 send_failures=0`，主控端小窗一片黑。
// 桌面那一路正常 —— 说明码流在路上，断的是「摄像头这一路的请求能不能落到**摄像头编码器**」。
// 改前宿主的 `keyframe_request` 处理器不读 `stream_id`，一律落到桌面编码器：主控端为摄像头
// 要一颗 IDR，换回来的是一颗 1080p 桌面 IDR，桌面白吃一颗大包，摄像头照旧冻着。
//
// 两条用例各钉一跳：
//   1. 摄像头编码器**被建起来的那一刻**就要一颗 IDR（新编码器的第一包必须是 IDR，
//      否则对端那套干净的解码器只能等下一个 GOP）；
//   2. 主控端带 `stream_id=1` 的请求必须落到摄像头编码器上，而桌面那一颗**一个都不许动**。
// 两条都按编码器的输入几何分开记账（RequestKeyframeCallsFor），所以"桌面吃了这颗 IDR"
// 与"摄像头吃了"不再是同一个数。
// ---------------------------------------------------------------------------

namespace {

/** 摄像头那一路的宿主配置：桌面流照旧走 stimulus 帧，摄像头换成合成设备（产品路径）。 */
struct CameraHarness {
  std::unique_ptr<nycdesk::media::CameraBackend> backend;
  nycdesk::session::HostConfig config;
  bool backend_ok{false};
};

CameraHarness MakeCameraHarness() {
  CameraHarness harness;
  nycdesk::media::CameraBackend* raw = nullptr;
  harness.backend_ok =
      nycdesk::IsOk(nycdesk::media::CreateSyntheticCameraBackend(&raw)) && raw != nullptr;
  harness.backend.reset(raw);
  harness.config = MakePacketConfig();
  harness.config.allow_camera = harness.backend_ok;
  harness.config.camera_backend = harness.backend.get();
  return harness;
}

bool SendCameraStart(nycdesk::transport::Channel* channel) {
  nycdesk::protocol::CameraStart start{};
  start.width = 640;
  start.height = 480;
  start.fps = 15;
  start.kbps = 800;
  const std::string body = nycdesk::protocol::EncodeCameraStart(start);
  const nycdesk::ByteSpan span =
      nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
  return nycdesk::IsOk(channel->SendMessage(span));
}

bool SendCameraIdrRequest(nycdesk::transport::Channel* channel) {
  nycdesk::protocol::KeyframeRequest request{};
  request.reason = nycdesk::protocol::KeyframeReason::Recovery;
  request.frame_id = 0;
  request.stream_id = 1;
  const std::string body = nycdesk::protocol::EncodeKeyframeRequest(request);
  const nycdesk::ByteSpan span =
      nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
  return nycdesk::IsOk(channel->SendMessage(span));
}

/** 「摄像头这一路真的在编码」的唯一进程内事实：最近一次 Encode 的输入就是 640x480。 */
bool CameraFramesEncoded() {
  const nycdesk::test::EncodedInput input = nycdesk::test::ReadEncodedInput();
  return input.width == 640 && input.height == 480 && input.encodes >= 1;
}

}  // namespace

TEST(camera_encoder_is_asked_for_its_own_idr) {
  namespace test = nycdesk::test;
  test::ResetEncoderPacketRecord();
  test::ResetRequestKeyframeTallies();
  test::SetEncoderPacketMode(test::EncoderPacketMode::kEmitPackets);

  CameraHarness harness = MakeCameraHarness();
  CHECK(harness.backend_ok);

  const std::string log_path = test::TempLogPath("camera_start_idr");
  StdoutCapture capture(log_path);
  test::InProcessHost host;
  const bool started = host.Start(harness.config);
  bool handshaken = false;
  if (started) {
    handshaken = host.Handshake(kPairCode);
  }
  bool start_sent = false;
  bool camera_encoded = false;
  if (handshaken) {
    start_sent = SendCameraStart(host.channel());
    camera_encoded = test::PumpUntil(*host.channel(), host.clock(), 6000, CameraFramesEncoded);
  }
  // 建编码器那一拍就要过 IDR（不是"等帧来了再说"），所以等到帧之后再读账。
  const std::uint64_t camera_requests = test::RequestKeyframeCallsFor(640, 480);
  host.Stop();
  const std::string log = capture.Read();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  test::SetEncoderPacketMode(test::EncoderPacketMode::kNone);

  CHECK(started);
  CHECK(handshaken);
  CHECK(start_sent);
  // 好东西存在：摄像头这一路真的走到了编码器（否则下面那条"没请求过"会被"什么都没跑"满足）。
  CHECK(camera_encoded);
  CHECK(log.find("camera_state state=Streaming") != std::string::npos);
  // ★ 红点：建起摄像头编码器之后没有这一跳时，这里恒是 0。
  CHECK(camera_requests >= 1);
}

TEST(keyframe_request_stream1_reaches_camera_encoder) {
  namespace test = nycdesk::test;
  test::ResetEncoderPacketRecord();
  test::ResetRequestKeyframeTallies();
  test::SetEncoderPacketMode(test::EncoderPacketMode::kEmitPackets);

  CameraHarness harness = MakeCameraHarness();
  CHECK(harness.backend_ok);

  const std::string log_path = test::TempLogPath("camera_stream_idr");
  StdoutCapture capture(log_path);
  test::InProcessHost host;
  const bool started = host.Start(harness.config);
  bool handshaken = false;
  bool camera_encoded = false;
  bool request_sent = false;
  bool camera_requested = false;
  std::uint64_t desktop_before = 0;
  std::uint64_t desktop_after = 0;
  if (started) {
    handshaken = host.Handshake(kPairCode);
  }
  if (handshaken) {
    (void)SendCameraStart(host.channel());
    camera_encoded = test::PumpUntil(*host.channel(), host.clock(), 6000, CameraFramesEncoded);
    // 建编码器那一拍已经要过一颗 IDR：闸门的 500ms 合并窗口内再要一颗会被正确地合并掉
    // （那一颗正在路上，就是这块解码器要的）。所以先让过窗口，再说"这一路自己也要得来"。
    const std::uint64_t past_merge_us = host.clock().NowUs() + 700ull * 1000ull;
    (void)test::PumpUntil(*host.channel(), host.clock(), 3000,
                          [&host, past_merge_us]() { return host.clock().NowUs() >= past_merge_us; });
    // 基准取**全部编码器**的合计：桌面那颗的几何随夹具（激励图/捕获后端）而变，钉死一个
    // 尺寸会让"桌面没被碰"这条断言变成"桌面上根本没有编码器"的假绿。
    const std::uint64_t total_before = test::RequestKeyframeCallsTotal();
    const std::uint64_t camera_before = test::RequestKeyframeCallsFor(640, 480);
    desktop_before = total_before - camera_before;
    if (camera_encoded) {
      request_sent = SendCameraIdrRequest(host.channel());
    }
    if (request_sent) {
      camera_requested = test::PumpUntil(*host.channel(), host.clock(), 3000, [camera_before]() {
        return test::RequestKeyframeCallsFor(640, 480) > camera_before;
      });
    }
    desktop_after = test::RequestKeyframeCallsTotal() - test::RequestKeyframeCallsFor(640, 480);
  }
  host.Stop();
  capture.Read();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  test::SetEncoderPacketMode(test::EncoderPacketMode::kNone);

  CHECK(started);
  CHECK(handshaken);
  CHECK(camera_encoded);
  CHECK(request_sent);
  // ★ 红点：宿主不读 stream_id 时，这颗请求落到桌面编码器上 —— 这一条红，
  //   而下面"桌面没被碰"那条同时也红（它被碰了）。两条读的是同一个事实的两侧。
  CHECK(camera_requested);
  // 好东西存在：桌面那颗编码器在会话开头就被要过 IDR（否则下面那条"没被碰"是空断言）。
  CHECK(desktop_before >= 1);
  CHECK_EQ(static_cast<int>(desktop_after), static_cast<int>(desktop_before));
}

// S-16：摄像头编码器建不起来时必须回 Error/CAPTURE_FAILED，不能回 Streaming 让主控端以为在出画面。
TEST(camera_encoder_failure_reports_error) {
  namespace test = nycdesk::test;
  test::SetEncoderPacketMode(test::EncoderPacketMode::kEmitPackets);
  test::SetRecordingEncoderAvailable(false);
  CameraHarness harness = MakeCameraHarness();
  CHECK(harness.backend_ok);
  harness.config.video = false;

  const std::string log_path = test::TempLogPath("camera_encoder_fail");
  StdoutCapture capture(log_path);
  test::InProcessHost host;
  const bool started = host.Start(harness.config);
  bool handshaken = false;
  bool saw_error = false;
  bool saw_streaming = false;
  std::string error_code;
  if (started) {
    handshaken = host.Handshake(kPairCode);
  }
  if (handshaken) {
    CHECK(SendCameraStart(host.channel()));
    (void)test::PumpUntil(
        *host.channel(), host.clock(), 5000, [&saw_error]() { return saw_error; },
        [&](std::string_view text) {
          nycdesk::json::Value root;
          if (!nycdesk::IsOk(nycdesk::json::Parse(text, &root)) ||
              !nycdesk::protocol::IsCameraStateJson(root)) {
            return;
          }
          nycdesk::protocol::CameraState state{};
          if (!nycdesk::protocol::DecodeCameraState(text, &state)) {
            return;
          }
          if (state.state == nycdesk::protocol::CameraStreamState::Error) {
            saw_error = true;
            error_code = state.error_code;
          } else if (state.state == nycdesk::protocol::CameraStreamState::Streaming) {
            saw_streaming = true;
          }
        });
  }
  host.Stop();
  const std::string log = capture.Read();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  test::SetRecordingEncoderAvailable(true);
  test::SetEncoderPacketMode(test::EncoderPacketMode::kNone);

  CHECK(started);
  CHECK(handshaken);
  CHECK(saw_error);
  CHECK(!saw_streaming);
  CHECK_EQ(error_code, std::string("CAPTURE_FAILED"));
  CHECK(log.find("camera_encoder ok=0") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 静止冻结与「跳不跳帧」解耦（NYCD-414）
// ---------------------------------------------------------------------------
// 现场（NYCD-395 长稳）：--no-static-skip 关掉静止跳帧的同时也关掉了 content_static 的
// 更新（Analyze 整个在 if (config.static_skip) 里），反馈门不再冻结自适应；静态桌面
// 30fps 下周期性 IDR 被按内容码率折成 800+ ms 积压 → 自适应降到地板 → 预算拒发关键帧
// → 1 秒 video_stall → 恢复 → 再降（30 分钟 450 次步进）。
//
// 两条用例共用同一套搭台（MakePacketConfig 本来就是 static_skip=false 的静止激励）：
//   * 静止内容 + --no-static-skip：同样的拥塞反馈必须被 static_freeze 忽略，零步进；
//   * 正对照：画面在动（content_static=false）时，同样的反馈必须让自适应降档 ——
//     否则「没有 step」会被「反馈门永远忽略」满足。
namespace {

struct StaticFreezeRun {
  bool started{false};
  bool handshook{false};
  bool frames_flowed{false};
  std::string log;
};

StaticFreezeRun RunStaticFreeze(bool changing_content) {
  namespace proto = nycdesk::protocol;
  namespace t = nycdesk::test;
  t::ResetEncoderPacketRecord();
  t::SetEncoderPacketMode(t::EncoderPacketMode::kEmitPackets);
  t::SetEncoderIgnoredRequests(0);

  StaticFreezeRun out;
  const std::string path =
      t::TempLogPath(changing_content ? "static_freeze_changing" : "static_freeze_static");
  StdoutCapture capture(path);
  {
    t::InProcessHost host;
    nycdesk::session::HostConfig config = MakePacketConfig();
    config.static_skip = false;  // --no-static-skip：不跳帧，但内容静止判定必须照常
    if (changing_content) {
      // 10 帧循环、33ms 一换：20fps（50ms）下相邻两帧的索引每次前进 1~2，必然换图。
      config.stimulus_frames.clear();
      for (int index = 0; index < 10; ++index) {
        config.stimulus_frames.push_back(
            std::vector<std::uint8_t>(64u * 64u * 4u, static_cast<std::uint8_t>(0x20 + index * 0x10)));
      }
      config.stimulus_frame_interval_ms = 33;
    }
    out.started = host.Start(config);
    if (out.started) {
      out.handshook = host.Handshake(kPairCode);
    }
    nycdesk::transport::Channel* channel = host.channel();
    if (out.handshook && channel != nullptr) {
      out.frames_flowed = t::PumpUntil(*channel, host.clock(), 4000, []() {
        return t::ReadEncoderPacketRecord().packets >= 6;
      });
      // 3 个反馈样本：控制器头 2 个只预热，第 3 个才判；lost=5 是明确的拥塞证据。
      for (int index = 0; index < 3; ++index) {
        proto::VideoFeedback feedback{};
        feedback.recv_bytes = 250000;
        feedback.interval_ms = 1000;
        feedback.recv_frames = 30;
        feedback.lost_frames = 5;
        (void)SendJson(*channel, proto::EncodeVideoFeedback(feedback));
        (void)t::PumpUntil(*channel, host.clock(), 200, []() { return false; });
      }
      (void)t::PumpUntil(*channel, host.clock(), 500, []() { return false; });
    }
    host.Stop();
  }
  out.log = capture.Read();
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(path), ignored);
  t::SetEncoderPacketMode(t::EncoderPacketMode::kNone);
  return out;
}

}  // namespace

TEST(host_static_freeze_holds_without_static_skip) {
  const StaticFreezeRun run = RunStaticFreeze(false);
  CHECK(run.started);
  CHECK(run.handshook);
  CHECK(run.frames_flowed);
  // 好东西存在：反馈真的被宿主吃了（否则「没有 step」会被「什么都没收到」满足）。
  CHECK(run.log.find("fb_rx ") != std::string::npos);
  CHECK(run.log.find("adaptive sample_ignored reason=static_freeze") != std::string::npos);
  // 静止画面 + --no-static-skip：反馈门必须冻结自适应，不许出现任何步进。
  CHECK(run.log.find("adaptive step=") == std::string::npos);
}

TEST(host_static_freeze_releases_when_content_changes) {
  const StaticFreezeRun run = RunStaticFreeze(true);
  CHECK(run.started);
  CHECK(run.handshook);
  CHECK(run.frames_flowed);
  CHECK(run.log.find("fb_rx ") != std::string::npos);
  CHECK(run.log.find("adaptive step=bitrate") != std::string::npos);
}
