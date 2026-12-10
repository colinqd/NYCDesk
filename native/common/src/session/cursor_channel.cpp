// 光标通道发送侧的实现。取舍理由见头文件。

#include "nycdesk/session/cursor_channel.hpp"

#include <algorithm>
#include <cstdio>

namespace nycdesk {
namespace session {
namespace {

// FNV-1a 32：够快、无表，且**跨平台逐位一致**（客户端在 Kotlin 侧用同一份算法校验形状，
// 不需要在线上传哈希算法）。哈希只是"同形状复用"的键，不承担任何安全职责。
std::uint32_t HashBytes(const std::uint8_t* data, std::size_t size, std::uint32_t seed) noexcept {
  std::uint32_t hash = seed;
  for (std::size_t index = 0; index < size; ++index) {
    hash ^= data[index];
    hash *= 16777619u;
  }
  return hash;
}

void HashPod(std::int32_t value, std::uint32_t* hash) noexcept {
  const std::uint32_t bits = static_cast<std::uint32_t>(value);
  const std::uint8_t bytes[4] = {static_cast<std::uint8_t>(bits & 0xFFu),
                                 static_cast<std::uint8_t>((bits >> 8) & 0xFFu),
                                 static_cast<std::uint8_t>((bits >> 16) & 0xFFu),
                                 static_cast<std::uint8_t>((bits >> 24) & 0xFFu)};
  *hash = HashBytes(bytes, sizeof(bytes), *hash);
}

}  // namespace

std::uint32_t CursorNormalize(std::int32_t pixel, std::int32_t origin, std::uint32_t size) noexcept {
  if (size == 0) {
    return 0;
  }
  // 目标屏之外的像素（双屏边界上那一像素的抖动）夹到 0..10000：不夹的话 0..10000 的
  // 契约会被越界值破坏，客户端按比例一乘就画到画面外面。
  const std::int64_t relative = static_cast<std::int64_t>(pixel) - static_cast<std::int64_t>(origin);
  const std::int64_t clamped = std::clamp<std::int64_t>(relative, 0, static_cast<std::int64_t>(size));
  return static_cast<std::uint32_t>((clamped * 10000 + static_cast<std::int64_t>(size) / 2) /
                                    static_cast<std::int64_t>(size));
}

std::uint32_t CursorShapeHash(const media::CursorShape& shape) noexcept {
  std::uint32_t hash = 2166136261u;
  HashPod(shape.width, &hash);
  HashPod(shape.height, &hash);
  HashPod(shape.hotspot_x, &hash);
  HashPod(shape.hotspot_y, &hash);
  hash = HashBytes(shape.color.data(), shape.color.size(), hash);
  // 0 是「没有形状」的保留值，撞上就顺移一位：客户端见到 0 只会"保持上一个或先不画"，
  // 一个真实形状被当成 0 的表现是"光标永远是上一张脸"，很难归因。
  return hash == 0 ? 1u : hash;
}

CursorChannelSender::CursorChannelSender(PeerSession& session, Clock& clock,
                                         std::uint32_t max_hz)
    : session_(session),
      clock_(clock),
      min_interval_us_(1000000ull / static_cast<std::uint64_t>(max_hz == 0 ? 1u : max_hz)) {}

void CursorChannelSender::Activate() {
  active_ = true;
  const std::uint64_t now_us = clock_.NowUs();
  active_since_us_ = now_us;
  last_row_us_ = now_us;
  // 基线：激活之前（以及上一轮回退期间）的发送失败不算这一轮的账，
  // 否则一次回退之后的重新激活会被历史失败立刻再判一次回退。
  send_failures_base_ = stats_.send_failures;
}

void CursorChannelSender::Reactivate() {
  // 回退已经让被控端重新烘焙过指针：客户端那边的 last_sent 与几何都作废，
  // 第一条状态必须真的上线（否则客户端要等到下一次指针移动才看见指针）。
  last_sent_ = State{};
  slot_ = State{};
  Activate();
}

std::optional<protocol::CursorFallbackReason> CursorChannelSender::NeedsFallback(
    std::uint64_t now_us) {
  if (!active_) {
    return std::nullopt;
  }
  // 发送失败优先于空闲：写不出去的时候"再等 3 秒"没有任何意义，而且 3 秒之后
  // 原因会被记成 IdleTimeout —— 把"通道坏了"错报成"没数据"，正是本轮要消灭的那类日志。
  if (stats_.send_failures > send_failures_base_) {
    return protocol::CursorFallbackReason::SendFailed;
  }
  if (now_us > last_row_us_ && now_us - last_row_us_ >= kCursorIdleFallbackUs) {
    return protocol::CursorFallbackReason::IdleTimeout;
  }
  return std::nullopt;
}

void CursorChannelSender::OnGeometry(const CursorFrameGeometry& geometry) {
  // 第一次给几何不算变化：版本号从 0 起，会话开头不需要再对齐一次。
  const bool changed = geometry_.usable() &&
                       (geometry.display_id != geometry_.display_id ||
                       geometry.display_x != geometry_.display_x ||
                       geometry.display_y != geometry_.display_y ||
                       geometry.display_width != geometry_.display_width ||
                       geometry.display_height != geometry_.display_height ||
                       geometry.frame_width != geometry_.frame_width ||
                       geometry.frame_height != geometry_.frame_height);
  geometry_ = geometry;
  if (changed) {
    ++stats_.transform_version;
    // 旧坐标属于旧几何：把 last_sent 作废，下一次 Poll 必然发一条（即便指针没动）。
    last_sent_ = State{};
  }
}

void CursorChannelSender::OnShapeRequest(const protocol::CursorShapeRequest& request) {
  if (request.shape_id == 0) {
    return;  // 协商信号：不是"要某个形状"，由调用方处理
  }
  ++stats_.shape_requests;
  const auto found = shapes_.find(request.shape_id);
  if (found == shapes_.end()) {
    // 客户端要的 id 我们这边已经丢了（会话里形状太多）。**不要**拿当前形状顶替：
    // 客户端按 id 缓存，塞错位图就是"光标变成另一个形状且再也不会自愈"。
    ++stats_.shape_resend_miss;
    std::printf("cursor_shape_resend_miss shape_id=%u\n", static_cast<unsigned>(request.shape_id));
    std::fflush(stdout);
    return;
  }
  protocol::CursorShape resent{};
  resent.shape_id = request.shape_id;
  resent.width = static_cast<std::uint16_t>(found->second.width);
  resent.height = static_cast<std::uint16_t>(found->second.height);
  resent.hotspot_x = static_cast<std::int16_t>(found->second.hotspot_x);
  resent.hotspot_y = static_cast<std::int16_t>(found->second.hotspot_y);
  resent.pixels = found->second.color;
  if (IsOk(session_.SendCursorShape(resent))) {
    ++stats_.shape_resends;
    stats_.shape_bytes += resent.pixels.size();
  }
}

bool CursorChannelSender::SameState(const State& a, const State& b) const noexcept {
  if (!a.valid || !b.valid) {
    return a.valid == b.valid;
  }
  // pts_us 不参与判等：位置/可见性/形状没变时，只有时间戳更新不该产生流量
  // （那正是「静止不动也每秒发 60 条」的来源）。
  return a.visible == b.visible && a.x_norm == b.x_norm && a.y_norm == b.y_norm &&
         a.shape_id == b.shape_id && a.transform_version == b.transform_version &&
         a.display_id == b.display_id;
}

void CursorChannelSender::Flush(const State& state) {
  if (!state.valid) {
    return;
  }
  // 形状先于位置：客户端拿到 cursor 时若 shape_id 还没缓存，只能先不画（§3.6 不许把热点
  // 当 (0,0)），于是形状晚一条的表现就是"第一下指针不出现"。
  if (shape_pending_) {
    protocol::CursorShape message{};
    message.shape_id = pending_shape_id_;
    message.width = static_cast<std::uint16_t>(pending_shape_.width);
    message.height = static_cast<std::uint16_t>(pending_shape_.height);
    message.hotspot_x = static_cast<std::int16_t>(pending_shape_.hotspot_x);
    message.hotspot_y = static_cast<std::int16_t>(pending_shape_.hotspot_y);
    message.pixels = pending_shape_.color;
    const Status sent = session_.SendCursorShape(message);
    if (!IsOk(sent)) {
      ++stats_.send_failures;
      return;  // 槽与形状都留着，下一拍再来
    }
    shape_pending_ = false;
    ++stats_.shapes_sent;
    stats_.shape_bytes += message.pixels.size();
  }
  protocol::Cursor cursor{};
  cursor.seq = next_seq_;
  cursor.visible = state.visible;
  cursor.x_norm = state.x_norm;
  cursor.y_norm = state.y_norm;
  cursor.shape_id = state.shape_id;
  // 打戳要**按客户端看得到的粒度**截断到毫秒：帧头里的 pts 是毫秒（SendEncodedFrame
  // 传的是 pts_us/1000），主控端上屏后报回来的自然是 333000 us 而不是 333333 us。
  // 拿未截断的 333333 去比 "pts <= 已上屏帧的 pts" 永远差 333 us，指针就卡在第一帧上
  // （2026-12-09 模拟机现场：宿主 36 条 cursor、App 只落地 1 条，pts=0 presented=333000）。
  cursor.pts_us = geometry_.video_pts_us / 1000ull * 1000ull;
  cursor.transform_version = state.transform_version;
  cursor.display_id = state.display_id;
  const Status sent = session_.SendCursor(cursor);
  if (!IsOk(sent)) {
    ++stats_.send_failures;
    return;
  }
  ++next_seq_;
  ++stats_.rows_sent;
  last_row_us_ = clock_.NowUs();
  stats_.last_x_norm = state.x_norm;
  stats_.last_y_norm = state.y_norm;
  stats_.last_shape_id = state.shape_id;
  stats_.last_seq = cursor.seq;
  last_sent_ = state;
}

void CursorChannelSender::Poll(media::CursorSource& source) {
  if (!active_ || !geometry_.usable()) {
    return;
  }
  const std::uint64_t now_us = clock_.NowUs();
  // 空窗优先于采样：3 秒没有上线时，这一拍**什么都不发**（连心跳也不发），
  // 让 NeedsFallback 看见的窗口保持真实。
  //
  // 为什么必须在发送之前判：心跳与"空窗"共用 last_row_us_，先发一条心跳就把窗口刷新了 ——
  // 宿主被挂起 4.5 秒之后的第一拍会先补一条心跳，再判"刚发过、没断"，于是永远不回退
  // （2026-12-10 模拟机实测：挂起 4.5 秒后日志里只有 cursor_channel active=1，一条
  // cursor_fallback 都没有）。
  if (active_ && last_row_us_ != 0 && now_us > last_row_us_ &&
      now_us - last_row_us_ >= kCursorIdleFallbackUs) {
    ++stats_.idle_gaps;
    return;
  }
  if (sampled_once_ && now_us - last_sample_us_ < min_interval_us_) {
    return;
  }
  sampled_once_ = true;
  last_sample_us_ = now_us;

  media::CursorSample sample{};
  const bool read = source.ReadCursor(&sample) && sample.shape.valid();
  if (!read) {
    ++stats_.read_failures;
  }

  // 形状：变了就进 pending（位图随它走一次，之后靠 shape_id 复用）。
  if (read) {
    const std::uint32_t shape_id = CursorShapeHash(sample.shape);
    if (shape_id != current_shape_id_) {
      current_shape_id_ = shape_id;
      pending_shape_ = sample.shape;
      pending_shape_id_ = shape_id;
      shape_pending_ = true;
      // 保留最近 kCursorShapeHistory 个：按 id 排序淘汰不是 LRU —— 光标形状的复用模式是
      // 「几个来回切」，多余的历史丢哪个都不影响正确性（丢了客户端会来要，这里如实记 miss）。
      shapes_[shape_id] = sample.shape;
      while (shapes_.size() > kCursorShapeHistory) {
        shapes_.erase(shapes_.begin());
      }
    }
  }

  State next{};
  next.valid = true;
  // 读不到 = 这一刻没有指针（未显示/读失败）。位置沿用上一次的：visible=false 时客户端
  // 本来就不画，位置只作为"它回到可见时从哪里开始"的兜底。
  next.visible = read && sample.visible;
  next.shape_id = read ? current_shape_id_ : last_sent_.shape_id;
  // 协议字段是 u32：几何版本一秒钟最多变几次，u32 够用；显式收窄让这里不会变成
  // 「静默截断」的温床（MSVC /W4 就会在这里报 C4244）。
  next.transform_version = static_cast<std::uint32_t>(stats_.transform_version);
  next.display_id = geometry_.display_id;
  if (read) {
    next.x_norm = CursorNormalize(sample.screen_x, geometry_.display_x, geometry_.display_width);
    next.y_norm = CursorNormalize(sample.screen_y, geometry_.display_y, geometry_.display_height);
  } else {
    next.x_norm = last_sent_.x_norm;
    next.y_norm = last_sent_.y_norm;
  }

  if (SameState(next, last_sent_) && !shape_pending_) {
    ++stats_.rows_unchanged;
    // 1 Hz 心跳（schema_rev 27，COL-228）：状态没变也每秒发一条。
    //
    // 为什么值得多花这 ~60 B/s：静止桌面本来就不产生新状态，而运行期回退的判据是
    // 「3 秒没有 cursor 上线」。没有心跳的话，客户端看到的空窗与被控端断流一模一样 ——
    // 一次静止就把指针判成"没有"，回退与恢复每秒来回抖一次。有心跳之后，空窗就只可能
    // 来自真的发不出去（发送失败会在 NeedsFallback 里先被判成 SendFailed）。
    if (now_us > last_row_us_ && now_us - last_row_us_ >= kCursorKeepaliveUs) {
      const std::uint64_t rows_before = stats_.rows_sent;
      Flush(next);
      if (stats_.rows_sent > rows_before) {
        ++stats_.rows_keepalive;
      }
    }
    return;  // 槽空：没有新位置就不写（心跳除外）
  }
  // 单槽只保留最新：上一次没发出去的状态直接覆盖（它描述的是一个已经不存在的时刻）。
  if (slot_.valid && !SameState(slot_, last_sent_)) {
    ++stats_.rows_coalesced;
  }
  slot_ = next;
  Flush(slot_);
  if (SameState(slot_, last_sent_)) {
    slot_ = State{};
  }
}

void CursorChannelSender::Report() const {
  std::printf("cursor_tx rows=%llu unchanged=%llu coalesced=%llu shapes=%llu shape_bytes=%llu "
              "requests=%llu resend=%llu resend_miss=%llu read_fail=%llu send_fail=%llu "
              "transform_version=%u x=%u y=%u shape_id=%u seq=%u\n",
              static_cast<unsigned long long>(stats_.rows_sent),
              static_cast<unsigned long long>(stats_.rows_unchanged),
              static_cast<unsigned long long>(stats_.rows_coalesced),
              static_cast<unsigned long long>(stats_.shapes_sent),
              static_cast<unsigned long long>(stats_.shape_bytes),
              static_cast<unsigned long long>(stats_.shape_requests),
              static_cast<unsigned long long>(stats_.shape_resends),
              static_cast<unsigned long long>(stats_.shape_resend_miss),
              static_cast<unsigned long long>(stats_.read_failures),
              static_cast<unsigned long long>(stats_.send_failures),
              static_cast<unsigned>(stats_.transform_version),
              static_cast<unsigned>(stats_.last_x_norm),
              static_cast<unsigned>(stats_.last_y_norm),
              static_cast<unsigned>(stats_.last_shape_id),
              static_cast<unsigned>(stats_.last_seq));
  std::fflush(stdout);
}

}  // namespace session
}  // namespace nycdesk
