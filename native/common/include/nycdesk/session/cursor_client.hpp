// 光标通道的**接收侧**（主控端）：状态 + 形状缓存 + 帧时间戳对齐。
//
// 为什么它必须在 common 而不是各端各写一份：桌面壳（FFI）与 Android 是两条独立的 UI 实现，
// 但它们对「哪一条 cursor 该画、形状从哪来」的判断必须逐条相同 —— 差一条就会一端画两个
// 指针、（或者一端一个都没有）。判据在这里只有一份，Android 侧那份 Kotlin 实现按同一套
// 语义写（apps/android/.../view/CursorChannel.kt），两边的单测用同一组用例。
//
// 与发送侧的关系：`CursorChannelSender` 管"发什么"，本类管"收到的怎么用"，两者共用
// protocol.toml 的同一族消息与 docs/session-channels.md §3 的口径。
//
// 线程模型：回调和 `OnFramePresented` 在会话线程；`Snapshot`/`TakeShapeRequest` 可能来自
// UI 线程（FFI 的轮询）。所以状态有一把锁 —— 与发送侧（只在一个线程上跑）不同。

#ifndef NYCDESK_SESSION_CURSOR_CLIENT_HPP_
#define NYCDESK_SESSION_CURSOR_CLIENT_HPP_

#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "nycdesk/media/cursor_bake.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 客户端形状缓存容量（§3.7：32 张）。被控端保留的历史数量可以不同（它按 id 留 16 个），
// 这里只影响"最快的几十次形状切换不用再要一次位图"。
inline constexpr std::size_t kCursorClientCache = 32;

struct CursorClientStats {
  std::uint64_t rows_received{0};
  std::uint64_t rows_stale{0};
  std::uint64_t shapes_received{0};
  std::uint64_t shapes_invalid{0};
  std::uint64_t shape_requests{0};
  std::uint64_t rows_applied{0};
  std::uint32_t last_x_norm{0};
  std::uint32_t last_y_norm{0};
  std::uint32_t last_shape_id{0};
  std::uint64_t last_pts_us{0};
  std::uint64_t last_presented_pts_us{0};
  bool enabled{false};
  bool cursor_baked{true};
  // 收到过几条 session.cursor_fallback（每次回退 +1；重新激活不会减）。
  std::uint64_t fallbacks{0};
};

class CursorClient {
 public:
  // 当前该画的东西（拷贝给 UI 用）。visible=false 或 !has_shape = 不画。
  struct View {
    /** 本地合成是否生效（= 没有烘焙）。false 时调用方一个像素都不许画。 */
    bool enabled{false};
    bool visible{false};
    std::uint32_t x_norm{0};
    std::uint32_t y_norm{0};
    std::uint32_t shape_id{0};
    std::uint32_t transform_version{0};
    std::uint32_t display_id{0};
    bool has_shape{false};
    std::int32_t width{0};
    std::int32_t height{0};
    std::int32_t hotspot_x{0};
    std::int32_t hotspot_y{0};
    // 只在 pixels_len > 0 时有效：BGRA，width*height*4。由 Snapshot 按需拷出。
    const std::uint8_t* pixels{nullptr};
    std::size_t pixels_len{0};
    // 单调计数：每落地一条新位置 +1，UI 据此决定要不要重绘（不必比较浮点坐标）。
    std::uint64_t revision{0};
  };

  // ---- 会话线程 ----
  void OnCursor(const protocol::Cursor& cursor);
  void OnShape(const protocol::CursorShape& shape);
  // 一帧**已经上屏**：此后 pts <= 它的 cursor 才可以画（§3.5 的时间对齐）。
  void OnFramePresented(std::uint64_t pts_us);
  // 被控端报的 `session.start.cursor_baked`。true = 画面里已有指针，本地**不画**。
  void SetCursorBaked(bool baked);
  // 运行期回退（schema_rev 27，COL-228）：被控端已把指针切回烘焙。等价于 SetCursorBaked
  // 加一次可核对的记账（stats().fallbacks），因为「为什么指针突然改由视频提供」必须有据可查。
  void OnFallback(const protocol::CursorFallback& fallback);
  // 取一条待发的 `cursor_shape_request`（0 = 没有）。会话线程发出去。
  std::uint32_t TakeShapeRequest();

  /**
   * 拷贝一份当前视图。`pixels` 非空时把位图拷进 `pixel_buffer`（调用方持有的向量），
   * 视图里的指针指向它 —— 返回 true = 这一帧该画。
   */
  bool Snapshot(View* out, std::vector<std::uint8_t>* pixel_buffer) const;

  CursorClientStats stats() const;
  void Reset();

 private:
  void CommitLocked();

  mutable std::mutex mutex_;
  std::unordered_map<std::uint32_t, media::CursorShape> cache_;
  std::deque<std::uint32_t> cache_order_;
  protocol::Cursor pending_{};
  bool has_pending_{false};
  protocol::Cursor shown_{};
  bool has_shown_{false};
  std::uint64_t last_seq_{0};
  bool has_seq_{false};
  std::uint64_t presented_pts_{0};
  bool has_presented_{false};
  bool cursor_baked_{true};
  std::uint32_t shape_request_{0};
  std::uint64_t revision_{0};
  mutable CursorClientStats stats_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CURSOR_CLIENT_HPP_
