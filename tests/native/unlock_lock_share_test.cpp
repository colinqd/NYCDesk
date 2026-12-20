// 锁屏共享布局/几何/令牌的纯逻辑单测。
//
// 这些数字一旦算错，现场表现是「画面有、点击偏」或「助手与宿主对同一块内存的长度理解
// 不一致」——两种都只能在真机锁屏时暴露，所以必须在这里先钉死。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/lock_share.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

}  // namespace

TEST(unlock_lock_share_layout_aligns_sections) {
  LockShareLayout layout{};
  CHECK(ComputeLockShareLayout(1920, 1080, &layout) == Status::Ok);
  CHECK_EQ(layout.header_offset, static_cast<std::size_t>(0));
  CHECK_EQ(layout.ring_offset, static_cast<std::size_t>(128));
  CHECK_EQ(layout.frames_offset % 64, static_cast<std::size_t>(0));
  CHECK_EQ(layout.frame_bytes, static_cast<std::size_t>(1920 * 1080 * 4));
  CHECK_EQ(layout.total_bytes,
           layout.frames_offset + layout.frame_bytes * kLockFrameBuffers);
  // 33 MB 量级：不为 4K 预留（上限压到 1080p 是刻意的，见头文件）。
  CHECK(layout.total_bytes > 30u * 1024u * 1024u);
  CHECK(layout.total_bytes < 36u * 1024u * 1024u);
}

TEST(unlock_lock_share_layout_rejects_bad_bounds) {
  LockShareLayout layout{};
  CHECK(ComputeLockShareLayout(0, 1080, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 0, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1921, 1080, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 1081, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 1080, nullptr) == Status::InvalidArgument);
}

TEST(unlock_lock_share_capture_size_keeps_small_and_scales_large) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(ComputeLockScreenCaptureSize(800, 600, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(800));
  CHECK_EQ(height, static_cast<std::uint32_t>(600));

  CHECK(ComputeLockScreenCaptureSize(3840, 2160, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(1920));
  CHECK_EQ(height, static_cast<std::uint32_t>(1080));

  // 超宽屏：按较紧的那一维缩，另一边留余量，不拉伸。
  CHECK(ComputeLockScreenCaptureSize(3440, 1440, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(1920));
  CHECK_EQ(height, static_cast<std::uint32_t>(802));
  CHECK(width <= 1920 && height <= 1080);

  // 竖屏：宽度成为紧约束，高度顶满。
  CHECK(ComputeLockScreenCaptureSize(1080, 1920, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(height, static_cast<std::uint32_t>(1080));
  CHECK(width <= 1080);
  CHECK_EQ(width % 2, static_cast<std::uint32_t>(0));
}

TEST(unlock_lock_share_capture_size_rejects_invalid) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(ComputeLockScreenCaptureSize(0, 1080, 1920, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 0, 1920, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 1080, 0, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 1080, 1920, 1080, nullptr, &height) ==
        Status::InvalidArgument);
}

TEST(unlock_lock_share_point_maps_frame_back_to_source_rect) {
  std::int32_t x = 0;
  std::int32_t y = 0;
  // 源矩形 3840x2160 从 x=-100 开始，帧缩到 1920x1080。
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, -100, 0, 3840, 2160, &x, &y) == Status::Ok);
  CHECK_EQ(x, -100);
  CHECK_EQ(y, 0);
  CHECK(MapLockScreenPoint(10000, 10000, 1920, 1080, -100, 0, 3840, 2160, &x, &y) ==
        Status::Ok);
  CHECK_EQ(x, 3739);
  CHECK_EQ(y, 2159);
  CHECK(MapLockScreenPoint(5000, 5000, 1920, 1080, -100, 0, 3840, 2160, &x, &y) ==
        Status::Ok);
  CHECK_EQ(x, 1821);
  CHECK_EQ(y, 1081);
}

TEST(unlock_lock_share_point_rejects_zero_geometry) {
  std::int32_t x = 0;
  std::int32_t y = 0;
  CHECK(MapLockScreenPoint(0, 0, 0, 1080, 0, 0, 1920, 1080, &x, &y) == Status::InvalidArgument);
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, 0, 0, 0, 1080, &x, &y) == Status::InvalidArgument);
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, 0, 0, 1920, 1080, nullptr, &y) ==
        Status::InvalidArgument);
}

TEST(unlock_lock_share_sendinput_absolute_handles_negative_origin) {
  // 副屏在主屏左侧（origin=-1920, extent=3840）时，point=0 是虚拟桌面正中间。
  CHECK_EQ(ToSendInputAbsolute(0, -1920, 3840), static_cast<std::int32_t>(32776));
  CHECK_EQ(ToSendInputAbsolute(-1920, -1920, 3840), static_cast<std::int32_t>(0));
  CHECK_EQ(ToSendInputAbsolute(1919, -1920, 3840), static_cast<std::int32_t>(65535));
  // 越界夹住，不产生负的绝对坐标。
  CHECK_EQ(ToSendInputAbsolute(-5000, -1920, 3840), static_cast<std::int32_t>(0));
  CHECK_EQ(ToSendInputAbsolute(5000, -1920, 3840), static_cast<std::int32_t>(65535));
  // 退化几何：没有可映射的区域。
  CHECK_EQ(ToSendInputAbsolute(10, 0, 1), static_cast<std::int32_t>(0));
}

TEST(unlock_lock_share_token_and_object_names) {
  const std::string token = "0123456789abcdef";
  CHECK(IsValidLockShareToken(token));
  CHECK(!IsValidLockShareToken("0123456789ABCDEF"));
  CHECK(!IsValidLockShareToken("0123456789abcde"));
  CHECK(!IsValidLockShareToken("g123456789abcdef"));
  CHECK(LockShareObjectName(token, "mem") == "Global\\NYCDeskLock-0123456789abcdef-mem");
  CHECK(LockShareObjectName(token, "frame") == "Global\\NYCDeskLock-0123456789abcdef-frame");
  CHECK(LockShareObjectName(token, "input") == "Global\\NYCDeskLock-0123456789abcdef-input");
  CHECK(LockShareObjectName(token, "stop") == "Global\\NYCDeskLock-0123456789abcdef-stop");
  CHECK(LockShareObjectName(token, "ready") == "Global\\NYCDeskLock-0123456789abcdef-ready");
  CHECK(LockShareObjectName(token, "other").empty());
  CHECK(LockShareObjectName("bad", "mem").empty());
}

TEST(unlock_lock_share_token_from_bytes_is_lowercase_hex) {
  const std::uint8_t bytes[8] = {0x00, 0x0F, 0xA5, 0x5A, 0xFF, 0x10, 0x01, 0x80};
  CHECK(LockShareTokenFromBytes(bytes, sizeof(bytes)) == "000fa55aff100180");
  CHECK(LockShareTokenFromBytes(bytes, 4).empty());
  CHECK(LockShareTokenFromBytes(nullptr, 8).empty());
}

TEST(unlock_lock_share_start_validation) {
  LockScreenStart request;
  std::string why;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);  // 宽高都为 0 = 取主屏
  request.width = 1920;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.height = 1080;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);
  request.max_fps = 0;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.max_fps = 61;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.max_fps = 30;
  request.width = 20000;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.width = 3840;
  request.height = 2160;
  request.x = -1920;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);
}

TEST(unlock_lock_share_caps_failure_says_three_different_things) {
  // 三种失败在真机上对应三个不同的下一步动作；压成一句就会让用户做错事。
  ClientResult result;
  std::string why;
  session::LockShareFailure failure = session::LockShareFailure::None;

  result.outcome = ClientOutcome::ServiceUnavailable;
  result.status = Status::NotFound;
  CHECK(ClassifyLockShareCaps(result, 0, &failure, &why) == Status::NotSupported);
  CHECK(why.find("不可达") != std::string::npos);
  CHECK(why.find("过旧") == std::string::npos);
  // 分类必须与文案同源：宿主把这一项原样变成主控端的 LockShareReason。
  CHECK(failure == session::LockShareFailure::ServiceUnavailable);

  // 管道通了但没回包：服务忙，重试有用，不许说成能力缺失。
  result = ClientResult{};
  result.status = Status::Timeout;
  CHECK(ClassifyLockShareCaps(result, 0, &failure, &why) == Status::Busy);
  CHECK(why.find("稍后重试") != std::string::npos);
  CHECK(why.find("过旧") == std::string::npos);
  CHECK(failure == session::LockShareFailure::ServiceBusy);

  // 连上了但能力位里没有锁屏共享：这才是「组件过旧」。
  result = ClientResult{};
  result.outcome = ClientOutcome::Ok;
  result.status = Status::Ok;
  CHECK(ClassifyLockShareCaps(result, kCapsUnlock, &failure, &why) == Status::NotSupported);
  CHECK(why.find("过旧") != std::string::npos);
  CHECK(failure == session::LockShareFailure::ServiceTooOld);

  // 带锁屏共享位：Ok，且不改动 detail（调用方可能已经填了别的原因）。
  why = "unchanged";
  CHECK(ClassifyLockShareCaps(result, kCapsUnlock | kCapsLockScreenShare, &failure, &why) ==
        Status::Ok);
  CHECK_EQ(why, std::string("unchanged"));
  CHECK(failure == session::LockShareFailure::None);
}
