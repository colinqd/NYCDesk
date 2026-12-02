#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_scaler.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/viewport_crop.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "session_probe.hpp"
#include "tls_stub.hpp"
#include "viewport_ack_truth_platform.hpp"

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
}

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
    width_ = static_cast<std::uint16_t>(config.width & ~1u);
    height_ = static_cast<std::uint16_t>(config.height & ~1u);
    nycdesk::test::RecordEncoderConfigured();
    return Status::Ok;
  }

  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t /*pts_us*/) override {
    if (width_ == 0 || height_ == 0 || stride < static_cast<std::uint32_t>(width_) * 4u) {
      return Status::InvalidArgument;
    }
    if (bgra.size < static_cast<std::size_t>(stride) * height_) {
      return Status::InvalidArgument;
    }
    nycdesk::test::RecordEncodedInput(width_, height_, stride);
    return Status::Ok;
  }

  Status TakePacket(EncodedPacket* out) override {
    if (out != nullptr) {
      *out = EncodedPacket{};
    }
    return Status::NotFound;  // 「现在没有」：本 sink 永远不产出码流。
  }

  Status SetTargetBitrate(std::uint32_t /*kbps*/) override { return Status::Ok; }
  Status RequestKeyframe() override { return Status::Ok; }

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
};

// 真的裁切：**只实现 1:1**（输出 == 裁剪窗口时逐像素拷贝）。
//
// 本用例要证明的是"裁剪真的发生了、ack 报的就是这一块"，不是"重采样质量如何"；
// 非 1:1 的请求如实返回 NotSupported —— 宿主于是退化成整帧并如实回 Geometry，
// 那条路径正是第一个用例覆盖的形状。少写一条重采样路径，也少一份与平台实现重复的代码。
class RecordingScaler final : public FrameScalerBase {
 protected:
  Status Render(const ScaleJob& job) override {
    if (job.out_width != job.region.width || job.out_height != job.region.height) {
      return Status::NotSupported;
    }
    const std::uint32_t out_stride = job.out_width * 4u;
    const std::size_t bytes = static_cast<std::size_t>(out_stride) * job.out_height;
    buffer_.resize(bytes);
    for (std::uint32_t y = 0; y < job.out_height; ++y) {
      std::memcpy(buffer_.data() + static_cast<std::size_t>(y) * out_stride,
                  job.src + static_cast<std::size_t>(job.region.y + y) * job.src_stride +
                      static_cast<std::size_t>(job.region.x) * 4u,
                  out_stride);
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

 private:
  std::vector<std::uint8_t> buffer_;
};

}  // namespace

Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto* encoder = new RecordingEncoder();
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

/** 上报一次可视区，然后等宿主的 ack；成功时写入 *ack。 */
bool ReportAndAwaitAck(nycdesk::test::InProcessHost& host, nycdesk::protocol::ViewportAck* ack,
                       std::uint32_t timeout_ms) {
  nycdesk::transport::Channel* channel = host.channel();
  if (channel == nullptr || ack == nullptr) {
    return false;
  }
  nycdesk::protocol::Viewport viewport{};
  viewport.seq = 1;
  viewport.left = kRectLeftQ16;
  viewport.top = kRectTopQ16;
  viewport.width = kRectWidthQ16;
  viewport.height = kRectHeightQ16;
  viewport.device_px_width = kDevicePxWidth;
  viewport.device_px_height = kDevicePxHeight;
  viewport.scale = 2.0f;
  const std::string body = nycdesk::protocol::EncodeViewport(viewport);
  const Status sent = channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (!IsOk(sent)) {
    std::fprintf(stderr, "viewport_ack_truth: 发 viewport 失败（%s）\n", nycdesk::StatusName(sent));
    return false;
  }
  bool got_ack = false;
  nycdesk::test::PumpUntil(
      *channel, host.clock(), timeout_ms, [&got_ack]() { return got_ack; },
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
      kDevicePxWidth, kDevicePxHeight, 2.0, 0};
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
