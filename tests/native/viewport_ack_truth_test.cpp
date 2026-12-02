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

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/viewport_crop.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "viewport_ack_truth_platform.hpp"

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

/**
 * 一个进程内的宿主 + 一条已握手的主控端连接。
 *
 * 端口用"先自己绑一个 0 号端口问内核要号、再关掉交给宿主"的方式拿到：RunHost 只在
 * stdout 里报真实端口，而进程内读自己的 stdout 会把 CHECK 输出一起吞掉。两次绑定之间
 * 的窗口是微秒级，ctest 里没有别的进程在抢这个号。
 */
class Harness {
 public:
  Harness() = default;
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  ~Harness() { Stop(); }

  bool Start(bool with_scaler) {
    const std::uint16_t port = ReserveFreePort();
    if (port == 0) {
      std::fprintf(stderr, "viewport_ack_truth: 无法从内核要到空闲端口\n");
      return false;
    }
    nycdesk::session::HostConfig config;
    config.port = port;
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
    config.stop_requested = stop_requested_.get();
    // 被测的那一位：没有缩放后端（Windows 的 --stimulus-bmp 档就是这个形状）。
    config.frame_scaler = with_scaler ? nycdesk::test::RecordingFrameScaler() : nullptr;
    nycdesk::test::ResetEncodedInput();
    nycdesk::test::ResetScaledRegion();

    host_ = std::thread([this, config]() {
      const Status ran = nycdesk::session::RunHost(config);
      if (!IsOk(ran)) {
        std::fprintf(stderr, "viewport_ack_truth: RunHost 返回 %s\n", nycdesk::StatusName(ran));
      }
    });

    // 连接 + SRP：都是真链路（明文 TCP，不走 TLS —— 与本次被测的几何无关）。
    nycdesk::transport::Endpoint endpoint{};
    std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
    endpoint.port = port;
    nycdesk::transport::Socket* raw = nullptr;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      if (IsOk(nycdesk::transport::Dial(endpoint, 200, &raw)) && raw != nullptr) {
        break;
      }
      raw = nullptr;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (raw == nullptr) {
      std::fprintf(stderr, "viewport_ack_truth: 连不上宿主 127.0.0.1:%u\n", port);
      return false;
    }
    channel_ = nycdesk::transport::MakeConnectedChannel(
        std::unique_ptr<nycdesk::transport::Socket>(raw), nycdesk::transport::ChannelConfig{},
        clock_);
    if (channel_ == nullptr || channel_->state() != nycdesk::transport::ChannelState::Open) {
      std::fprintf(stderr, "viewport_ack_truth: 通道没有进入 Open\n");
      return false;
    }
    const nycdesk::session::SrpOutcome handshake =
        nycdesk::session::RunClientHandshake(*channel_, clock_, kPairCode, 5000);
    if (handshake != nycdesk::session::SrpOutcome::Ok) {
      std::fprintf(stderr, "viewport_ack_truth: SRP 握手失败（%d）\n",
                   static_cast<int>(handshake));
      return false;
    }
    return true;
  }

  /** 上报一次可视区，然后等宿主的 ack；成功时写入 *ack。 */
  bool ReportAndAwaitAck(nycdesk::protocol::ViewportAck* ack, std::uint32_t timeout_ms) {
    if (channel_ == nullptr || ack == nullptr) {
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
    const Status sent = channel_->SendMessage(nycdesk::MakeSpan(
        reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
    if (!IsOk(sent)) {
      std::fprintf(stderr, "viewport_ack_truth: 发 viewport 失败（%s）\n", nycdesk::StatusName(sent));
      return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
      (void)channel_->Tick(clock_.NowUs() / 1000u);
      for (;;) {
        std::vector<std::uint8_t> message;
        if (!IsOk(channel_->PollMessage(&message))) {
          break;
        }
        const std::string_view text(reinterpret_cast<const char*>(message.data()), message.size());
        if (!nycdesk::protocol::LooksLikeViewportAck(text)) {
          continue;
        }
        if (nycdesk::protocol::DecodeViewportAck(text, ack)) {
          return true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }

  void Stop() {
    if (stop_requested_ != nullptr) {
      stop_requested_->store(true);
    }
    // 让通道也关掉：宿主主循环的下一拍就会看到 stop_requested 并走正常收工路径。
    if (channel_ != nullptr) {
      channel_->Close();
      channel_.reset();
    }
    if (host_.joinable()) {
      host_.join();
    }
  }

 private:
  static std::uint16_t ReserveFreePort() {
    nycdesk::transport::Listener* listener = nullptr;
    if (!IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener)) || listener == nullptr) {
      return 0;
    }
    const std::uint16_t port = listener->bound_port();
    listener->Close();
    delete listener;
    return port;
  }

  SteadyClock clock_;
  std::unique_ptr<nycdesk::transport::Channel> channel_;
  std::thread host_;
  // HostConfig 里 stop_requested 的落点（Start 里 copy 进 config 之前先指到这里）。
  std::shared_ptr<std::atomic<bool>> stop_requested_ = std::make_shared<std::atomic<bool>>(false);
};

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
  Harness harness;
  CHECK(harness.Start(/*with_scaler=*/false));
  nycdesk::protocol::ViewportAck ack{};
  CHECK(harness.ReportAndAwaitAck(&ack, 5000));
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
  harness.Stop();
}

TEST(viewport_ack_truth_crops_for_real_with_scaler) {
  Harness harness;
  CHECK(harness.Start(/*with_scaler=*/true));
  nycdesk::protocol::ViewportAck ack{};
  CHECK(harness.ReportAndAwaitAck(&ack, 5000));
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
  harness.Stop();
}
