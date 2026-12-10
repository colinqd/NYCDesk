// 光标通道接收侧的实现。取舍理由见头文件与 docs/session-channels.md §3。

#include "nycdesk/session/cursor_client.hpp"

namespace nycdesk {
namespace session {

void CursorClient::SetCursorBaked(bool baked) {
  std::lock_guard<std::mutex> lock(mutex_);
  cursor_baked_ = baked;
  if (baked) {
    // 烘焙 = 画面里已有指针：本地状态立刻作废，切回不烘焙时不会闪一下旧位置。
    has_shown_ = false;
    has_pending_ = false;
    ++revision_;
  }
}

void CursorClient::OnFallback(const protocol::CursorFallback& fallback) {
  // 回退的含义只有一个：**指针现在在视频里**（baked=true）或不在（baked=false）。
  // 用 SetCursorBaked 落地而不是另写一套状态，是为了让"画不画"永远只有一处判据
  // （§3.7 的硬要求：两个指针与没有指针都算失败）。
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.fallbacks;
  }
  SetCursorBaked(fallback.baked);
}

void CursorClient::OnCursor(const protocol::Cursor& cursor) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++stats_.rows_received;
  // 乱序/重放：seq 不增就丢（与 session.input 同一条规则）。
  if (has_seq_ && cursor.seq <= last_seq_) {
    ++stats_.rows_stale;
    return;
  }
  // 收到一条 cursor = 对端正在跑通道，而通道只在对端**停止烘焙之后**才激活
  // （host_runner 的 activate_cursor_channel 先 SetCursorBaking(false)，失败就放弃通道）。
  // 所以这一刻必须解除烘焙。少了它，客户端会停留在初始的 baked=true 上：activation 那条
  // session.start 一旦错过（回调注册晚于 START 到达，或对端只发那一条），本地合成光标就
  // 永远不画，而日志看起来一切正常（2026-12-09 模拟机现场：rows=1 applied=1 baked=1
  // enabled=0，屏幕上一颗指针都没有）。
  if (cursor_baked_) {
    cursor_baked_ = false;
    ++revision_;
  }
  has_seq_ = true;
  last_seq_ = cursor.seq;
  stats_.last_pts_us = cursor.pts_us;
  pending_ = cursor;
  has_pending_ = true;
  if (cursor.shape_id != 0u && cache_.find(cursor.shape_id) == cache_.end() &&
      shape_request_ != cursor.shape_id) {
    // 同一张形状在途时不重复请求：60 Hz 的光标每秒来 60 条，每条都请求等于把上行打满。
    shape_request_ = cursor.shape_id;
    ++stats_.shape_requests;
  }
  CommitLocked();
}

void CursorClient::OnShape(const protocol::CursorShape& shape) {
  std::lock_guard<std::mutex> lock(mutex_);
  media::CursorShape cached;
  cached.width = static_cast<std::int32_t>(shape.width);
  cached.height = static_cast<std::int32_t>(shape.height);
  cached.hotspot_x = static_cast<std::int32_t>(shape.hotspot_x);
  cached.hotspot_y = static_cast<std::int32_t>(shape.hotspot_y);
  cached.color = shape.pixels;
  cached.op.assign(cached.color.size() / 4u, static_cast<std::uint8_t>(media::CursorPixelOp::kOpaque));
  const std::size_t expected = static_cast<std::size_t>(cached.width) * static_cast<std::size_t>(cached.height);
  if (shape.shape_id == 0u || !cached.valid() || expected == 0) {
    // 长度不符 / 没有 id：按坏包丢弃，**绝不用它画**（按声明宽高读会越界）。
    ++stats_.shapes_invalid;
    return;
  }
  ++stats_.shapes_received;
  cache_[shape.shape_id] = std::move(cached);
  cache_order_.push_back(shape.shape_id);
  while (cache_order_.size() > kCursorClientCache) {
    const std::uint32_t eldest = cache_order_.front();
    cache_order_.pop_front();
    if (cache_.find(eldest) != cache_.end()) {
      cache_.erase(eldest);
    }
  }
  if (shape_request_ == shape.shape_id) {
    shape_request_ = 0u;
  }
  CommitLocked();
}

void CursorClient::OnFramePresented(std::uint64_t pts_us) {
  std::lock_guard<std::mutex> lock(mutex_);
  presented_pts_ = pts_us;
  has_presented_ = true;
  stats_.last_presented_pts_us = pts_us;
  CommitLocked();
}

void CursorClient::CommitLocked() {
  if (!has_pending_ || !has_presented_) {
    return;
  }
  const protocol::Cursor& cursor = pending_;
  // 帧比光标旧：保持上一个位置（宁可慢一帧，也不画到错误的位置上，§3.5）。
  if (cursor.pts_us > presented_pts_) {
    return;
  }
  if (cache_.find(cursor.shape_id) == cache_.end()) {
    return;  // 形状还没到：位置留着，等形状到了再落地
  }
  const bool moved = !has_shown_ || shown_.x_norm != cursor.x_norm ||
                     shown_.y_norm != cursor.y_norm || shown_.visible != cursor.visible ||
                     shown_.shape_id != cursor.shape_id ||
                     shown_.transform_version != cursor.transform_version ||
                     shown_.display_id != cursor.display_id;
  shown_ = cursor;
  has_shown_ = true;
  has_pending_ = false;
  if (moved) {
    ++revision_;
    ++stats_.rows_applied;
    stats_.last_x_norm = cursor.x_norm;
    stats_.last_y_norm = cursor.y_norm;
    stats_.last_shape_id = cursor.shape_id;
  }
}

std::uint32_t CursorClient::TakeShapeRequest() {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::uint32_t id = shape_request_;
  shape_request_ = 0u;
  return id;
}

bool CursorClient::Snapshot(View* out, std::vector<std::uint8_t>* pixel_buffer) const {
  if (out == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  *out = View{};
  stats_.enabled = !cursor_baked_;
  stats_.cursor_baked = cursor_baked_;
  out->enabled = false;
  if (cursor_baked_ || !has_shown_ || !shown_.visible) {
    return false;
  }
  const auto found = cache_.find(shown_.shape_id);
  if (found == cache_.end()) {
    return false;
  }
  const media::CursorShape& shape = found->second;
  out->visible = true;
  out->x_norm = shown_.x_norm;
  out->y_norm = shown_.y_norm;
  out->shape_id = shown_.shape_id;
  out->transform_version = shown_.transform_version;
  out->display_id = shown_.display_id;
  out->has_shape = true;
  out->width = shape.width;
  out->height = shape.height;
  out->hotspot_x = shape.hotspot_x;
  out->hotspot_y = shape.hotspot_y;
  out->revision = revision_;
  out->enabled = true;
  if (pixel_buffer != nullptr) {
    pixel_buffer->assign(shape.color.begin(), shape.color.end());
    out->pixels = pixel_buffer->data();
    out->pixels_len = pixel_buffer->size();
  }
  return true;
}

CursorClientStats CursorClient::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  CursorClientStats copy = stats_;
  copy.enabled = !cursor_baked_;
  copy.cursor_baked = cursor_baked_;
  return copy;
}

void CursorClient::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  cache_.clear();
  cache_order_.clear();
  has_pending_ = false;
  has_shown_ = false;
  has_seq_ = false;
  last_seq_ = 0;
  has_presented_ = false;
  presented_pts_ = 0;
  shape_request_ = 0;
  cursor_baked_ = true;
}

}  // namespace session
}  // namespace nycdesk
