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

#include "viewport_ack_truth_platform.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_scaler.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "tls_stub.hpp"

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
