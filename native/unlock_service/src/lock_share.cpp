#include "nycdesk/unlock/lock_share.hpp"

#include "nycdesk/unlock/inject_guard.hpp"

#include <algorithm>
#include <limits>

namespace nycdesk {
namespace unlock {
namespace {

constexpr std::size_t kAlign = 64;

std::size_t AlignUp(std::size_t value) {
  return (value + kAlign - 1) / kAlign * kAlign;
}

bool IsKnownSuffix(std::string_view suffix) {
  return suffix == "mem" || suffix == "frame" || suffix == "input" || suffix == "stop" ||
         suffix == "ready";
}

std::int32_t RoundDiv(std::int64_t numerator, std::int64_t denominator) {
  if (denominator <= 0) {
    return 0;
  }
  const std::int64_t rounded =
      numerator >= 0 ? (numerator + denominator / 2) / denominator
                     : -((-numerator + denominator / 2) / denominator);
  if (rounded > std::numeric_limits<std::int32_t>::max()) {
    return std::numeric_limits<std::int32_t>::max();
  }
  if (rounded < std::numeric_limits<std::int32_t>::min()) {
    return std::numeric_limits<std::int32_t>::min();
  }
  return static_cast<std::int32_t>(rounded);
}

}  // namespace

Status ComputeLockShareLayout(std::uint32_t max_width, std::uint32_t max_height,
                              LockShareLayout* out) {
  if (out == nullptr || max_width == 0 || max_height == 0 ||
      max_width > kLockCaptureMaxWidth || max_height > kLockCaptureMaxHeight) {
    return Status::InvalidArgument;
  }
  const std::size_t frame_bytes =
      static_cast<std::size_t>(max_width) * static_cast<std::size_t>(max_height) * 4u;
  if (frame_bytes == 0 || frame_bytes > 64u * 1024u * 1024u) {
    return Status::InvalidArgument;
  }
  LockShareLayout layout;
  layout.header_offset = 0;
  layout.ring_offset = AlignUp(sizeof(LockShareHeader));
  layout.frames_offset = AlignUp(layout.ring_offset + sizeof(LockInputRecord) * kLockInputCapacity);
  layout.frame_bytes = frame_bytes;
  layout.total_bytes = layout.frames_offset + frame_bytes * kLockFrameBuffers;
  *out = layout;
  return Status::Ok;
}

Status ComputeLockScreenCaptureSize(std::uint32_t src_w, std::uint32_t src_h,
                                    std::uint32_t max_w, std::uint32_t max_h,
                                    std::uint32_t* out_w, std::uint32_t* out_h) {
  if (out_w == nullptr || out_h == nullptr || src_w == 0 || src_h == 0 || max_w == 0 ||
      max_h == 0) {
    return Status::InvalidArgument;
  }
  const std::uint32_t limit_w = std::min(max_w, kLockCaptureMaxWidth);
  const std::uint32_t limit_h = std::min(max_h, kLockCaptureMaxHeight);
  if (limit_w == 0 || limit_h == 0) {
    return Status::InvalidArgument;
  }
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  if (src_w <= limit_w && src_h <= limit_h) {
    width = src_w;
    height = src_h;
  } else {
    const double scale = std::min(static_cast<double>(limit_w) / static_cast<double>(src_w),
                                  static_cast<double>(limit_h) / static_cast<double>(src_h));
    width = static_cast<std::uint32_t>(static_cast<double>(src_w) * scale);
    height = static_cast<std::uint32_t>(static_cast<double>(src_h) * scale);
    width = std::min(width, limit_w);
    height = std::min(height, limit_h);
  }
  if (width == 0) {
    width = 1;
  }
  if (height == 0) {
    height = 1;
  }
  // 偶数对齐：H.264 编码器对奇数宽高的处理因实现而异，而这条路径不该把差异带进编码器。
  if (width > 2) {
    width &= ~1u;
  }
  if (height > 2) {
    height &= ~1u;
  }
  *out_w = width;
  *out_h = height;
  return Status::Ok;
}

Status MapLockScreenPoint(std::int32_t x_norm, std::int32_t y_norm, std::uint32_t frame_w,
                          std::uint32_t frame_h, std::int32_t src_x, std::int32_t src_y,
                          std::uint32_t src_w, std::uint32_t src_h, std::int32_t* out_x,
                          std::int32_t* out_y) {
  if (out_x == nullptr || out_y == nullptr || frame_w == 0 || frame_h == 0 || src_w == 0 ||
      src_h == 0) {
    return Status::InvalidArgument;
  }
  const std::int32_t clamped_x = std::clamp<std::int32_t>(x_norm, 0, 10000);
  const std::int32_t clamped_y = std::clamp<std::int32_t>(y_norm, 0, 10000);
  const std::int32_t frame_x =
      frame_w > 1 ? RoundDiv(static_cast<std::int64_t>(frame_w - 1) * clamped_x, 10000) : 0;
  const std::int32_t frame_y =
      frame_h > 1 ? RoundDiv(static_cast<std::int64_t>(frame_h - 1) * clamped_y, 10000) : 0;
  const std::int32_t src_px =
      frame_w > 1 ? RoundDiv(static_cast<std::int64_t>(frame_x) * (src_w - 1), frame_w - 1) : 0;
  const std::int32_t src_py =
      frame_h > 1 ? RoundDiv(static_cast<std::int64_t>(frame_y) * (src_h - 1), frame_h - 1) : 0;
  *out_x = src_x + src_px;
  *out_y = src_y + src_py;
  return Status::Ok;
}

std::int32_t ToSendInputAbsolute(std::int32_t point, std::int32_t origin, std::uint32_t extent) {
  if (extent <= 1) {
    return 0;
  }
  std::int64_t offset = static_cast<std::int64_t>(point) - static_cast<std::int64_t>(origin);
  if (offset < 0) {
    offset = 0;
  }
  const std::int64_t max_offset = static_cast<std::int64_t>(extent) - 1;
  if (offset > max_offset) {
    offset = max_offset;
  }
  return static_cast<std::int32_t>(
      (offset * std::int64_t{65535} + max_offset / 2) / max_offset);
}

LockInputBatch PlanInputDrain(std::uint32_t head, std::uint32_t tail,
                              std::uint32_t capacity) noexcept {
  LockInputBatch batch;
  if (capacity == 0) {
    // 共享内存被改坏：不能除零，直接把尾指针追到 head。
    batch.tail = head;
    return batch;
  }
  const std::uint32_t pending = head - tail;
  if (pending == 0) {
    batch.tail = tail;
    return batch;
  }
  if (pending > capacity) {
    // 宿主侧写入前会检查 head - tail >= capacity 并拒绝，所以超过容量只可能是
    // 伪造/损坏的头：丢弃全部积压并重同步，绝不迭代几十亿次。
    batch.tail = head;
    return batch;
  }
  batch.tail = tail;
  batch.count = pending;
  return batch;
}

bool IsValidLockShareToken(std::string_view token) {
  if (token.size() != kLockTokenChars) {
    return false;
  }
  for (const char c : token) {
    const bool digit = c >= '0' && c <= '9';
    const bool lower = c >= 'a' && c <= 'f';
    if (!digit && !lower) {
      return false;
    }
  }
  return true;
}

std::string LockShareObjectName(std::string_view token, std::string_view suffix) {
  if (!IsValidLockShareToken(token) || !IsKnownSuffix(suffix)) {
    return std::string();
  }
  std::string name = "Global\\NYCDeskLock-";
  name.append(token);
  name.push_back('-');
  name.append(suffix);
  return name;
}

std::string LockShareTokenFromBytes(const std::uint8_t* bytes, std::size_t size) {
  if (bytes == nullptr || size != kLockTokenBytes) {
    return std::string();
  }
  static const char kHex[] = "0123456789abcdef";
  std::string token;
  token.reserve(kLockTokenChars);
  for (std::size_t index = 0; index < size; ++index) {
    token.push_back(kHex[(bytes[index] >> 4) & 0x0F]);
    token.push_back(kHex[bytes[index] & 0x0F]);
  }
  return token;
}

LockDesktopAction DecideLockDesktop(const std::string& input_desktop,
                                    const std::string& bound_desktop, bool lock_known,
                                    bool locked) noexcept {
  if (lock_known && !locked) {
    return LockDesktopAction::kExitUnlocked;
  }
  if (input_desktop.empty()) {
    return LockDesktopAction::kWait;
  }
  if (bound_desktop.empty() || input_desktop != bound_desktop) {
    return LockDesktopAction::kBind;
  }
  return LockDesktopAction::kKeep;
}

AdvanceAction DecideAdvancePasswordScreen(const std::string& bound_desktop,
                                          const std::string& input_desktop) noexcept {
  // 两边都必须是安全桌面：线程绑在 Winlogon 且输入桌面也是 Winlogon 才能 SendInput。
  // 任一边是 Default（幕布态）或空（切换中）都等下一拍桌面跟随重新绑。
  if (!IsSecureDesktopName(bound_desktop) || !IsSecureDesktopName(input_desktop)) {
    return AdvanceAction::kWait;
  }
  return AdvanceAction::kAdvance;
}

KeepAliveDecision DecideKeepAlive(std::uint64_t now_ms, std::uint64_t last_ms, double luma,
                                  double baseline, std::uint64_t interval_ms,
                                  double luma_delta) noexcept {
  KeepAliveDecision decision;
  // 间隔没到就什么都不做：抑制动作本身也是输入，每拍都发等于把空闲计时器按住不放，
  // 反而让「用户真的在操作」这件事变得不可观测。
  if (last_ms != 0 && now_ms - last_ms < interval_ms) {
    return decision;
  }
  decision.nudge = true;
  if (baseline <= 0.0) {
    // 第一拍：界面刚被推进过，这一拍的亮度就是密码框那一屏的基线。
    decision.set_baseline = true;
    return decision;
  }
  const double delta = luma > baseline ? luma - baseline : baseline - luma;
  decision.re_advance = delta > luma_delta;
  return decision;
}

bool HelperHeartbeatAlive(std::uint64_t heartbeat_ms, std::uint64_t now_ms,
                          std::uint64_t share_age_ms, std::uint64_t start_grace_ms,
                          std::uint64_t alive_window_ms) noexcept {
  // 心跳从没写过：老助手不写这个字段，不参与这条判据，别误杀。
  if (heartbeat_ms == 0) {
    return true;
  }
  // 共享刚起来：header 里可能是**上一个助手**留下的心跳，一律当「新助手还没跑到第一拍」。
  if (share_age_ms <= start_grace_ms) {
    return true;
  }
  if (now_ms < heartbeat_ms) {
    return true;
  }
  return now_ms - heartbeat_ms <= alive_window_ms;
}

HelperLiveness DecideHelperLiveness(std::uint32_t capture_alive, std::uint64_t heartbeat_ms,
                                    std::uint64_t now_ms, std::uint64_t alive_window_ms) noexcept {
  if (capture_alive != 0) {
    return HelperLiveness::kAlive;
  }
  // 心跳从没写过（0 表示「老助手没这个字段」或「还没进循环」）：这时只能信 capture_alive。
  if (heartbeat_ms == 0) {
    return HelperLiveness::kGone;
  }
  if (now_ms < heartbeat_ms) {
    return HelperLiveness::kAlive;
  }
  return now_ms - heartbeat_ms <= alive_window_ms ? HelperLiveness::kAlive : HelperLiveness::kGone;
}

Status ValidateLockScreenStart(const LockScreenStart& request, std::string* why) {
  if ((request.width == 0) != (request.height == 0)) {
    if (why != nullptr) {
      *why = "锁屏共享的宽高必须同时为 0（取主屏）或同时非 0";
    }
    return Status::InvalidArgument;
  }
  if (request.width > 16384 || request.height > 16384) {
    if (why != nullptr) {
      *why = "锁屏共享的源矩形超出 16384 像素上限";
    }
    return Status::InvalidArgument;
  }
  if (request.max_fps == 0 || request.max_fps > 60) {
    if (why != nullptr) {
      *why = "锁屏共享帧率必须在 1..60";
    }
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
