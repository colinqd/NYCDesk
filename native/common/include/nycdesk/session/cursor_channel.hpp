// 光标通道的**发送侧**（被控端）：单槽只保留最新 + 形状按内容哈希去重。
//
// 口径来源 docs/session-channels.md §3（协议见 protocol.toml 的 session.cursor 一族）。
// 这一层只回答三个问题，平台与会话编排都不在这里：
//   1. 什么时候发一条 cursor（有状态变化、且距上一条 ≥ 1/hz）；
//   2. 什么时候发一条 cursor_shape（形状哈希变了、或被客户端点名要过）；
//   3. 坐标怎么归一到「目标屏的 0..10000」（与 session.input 同一口径，见 §3.4/§3.6）。
//
// 为什么「单槽」是真实存在的而不是「采样时就发了」：链路卡住时 Send 可能返回 Busy
// （通道已关/队列满），那一刻槽里必须只留**最新**的位置，恢复后一条带出去 —— 逐个补发
// 已过期的位置就是在慢链路上自己堵自己（§2.1 的原话）。
//
// 为什么形状哈希是内容哈希而不是「第几个形状」：同形状不同实例（系统里十几个箭头句柄）
// 要复用同一个 id，否则每次 SetCursor 都会多发一次位图；反过来同一个 id 必须意味着
// 同一张位图，否则客户端按 id 复用就会画出上一个形状。
//
// 线程模型：全部在会话线程上（采样、入队、统计都在同一拍），不加锁。

#ifndef NYCDESK_SESSION_CURSOR_CHANNEL_HPP_
#define NYCDESK_SESSION_CURSOR_CHANNEL_HPP_

#include <cstdint>
#include <map>
#include <optional>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/media/cursor_bake.hpp"
#include "nycdesk/media/cursor_source.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace nycdesk {
namespace session {

// 光标发送节拍上限。60 Hz 是「跟手」的公认下限（一帧 16.7 ms），再高只是多占带宽：
// 主控端的显示刷新与触摸采样本身就在这个量级。
inline constexpr std::uint32_t kCursorMaxHz = 60;

// 运行期回退（schema_rev 27，COL-228）的两个窗口。
//
// 3 秒无 cursor 上线 = 通道坏了：被控端每秒发一条心跳（kCursorKeepaliveUs），所以
// 「静」不等于「没发」——静止桌面照样有一条 60 B 的心跳，真断了才会空 3 秒。
// 为什么是 3 秒而不是 1 秒：一次 GC 抖动或一帧大关键帧就能让链路堵上几百毫秒，
// 1 秒会把正常的慢拍判成断流，而回退本身是有代价的（重新烘焙 + 主控端收起本地光标）。
inline constexpr std::uint64_t kCursorKeepaliveUs = 1'000'000ull;
inline constexpr std::uint64_t kCursorIdleFallbackUs = 3'000'000ull;

// 客户端缓存容量（§3.7：32 个，LRU）。被控端保留的历史形状数量与它**不必**一致：
// 被控端多留几个只是让「客户端淘汰后立刻回来要」这条路径能秒答，留多了是内存，
// 留少了是`shape_resend_miss`（如实记账，客户端会再要一次）。
inline constexpr std::size_t kCursorShapeHistory = 16;

// 像素 → 归一（0..10000）。**与 session.input 的归一化同一口径**：相对目标屏左上角。
//
// 为什么用 0..10000 而不是 (width-1) 做分母：与 input 保持一致才有意义 —— 两个方向
// 各用一个分母时，主控端点到的位置与看到的指针会差一个像素级常数，而那是验收判据
// （≤2 px）里去不掉的一项。四舍五入而不是截断，同理。
std::uint32_t CursorNormalize(std::int32_t pixel, std::int32_t origin, std::uint32_t size) noexcept;

// 形状内容哈希：像素 + 尺寸 + 热点。0 是保留值（"没有形状"），所以 0 被映射成 1。
std::uint32_t CursorShapeHash(const media::CursorShape& shape) noexcept;

// 一条 cursor 消息的几何上下文：目标屏在虚拟桌面里的位置/尺寸 + 采样时最近一帧的 pts。
//
// 为什么 pts 要从外面传进来：被控端的视频时间线是「帧号 × 帧间隔」的虚拟时间（帧可以
// 静止跳帧、可以丢），墙钟与它没有固定换算。光标必须带上**与帧同一时间线**的时刻，客户端
// 才能用「正在显示的那一帧的 pts >= cursor.pts」对齐（§3.5）。取不到帧时填 0。
struct CursorFrameGeometry {
  std::uint32_t display_id{0};
  std::int32_t display_x{0};
  std::int32_t display_y{0};
  std::uint32_t display_width{0};
  std::uint32_t display_height{0};
  // 这一版几何下**编码输出**的尺寸（裁剪 + 缩放之后）。它不参与归一（归一永远是相对目标屏），
  // 只参与 transform_version 的判等：裁剪窗口一变，主控端的「桌面矩形 → 帧矩形」映射就变了，
  // 旧几何下算出来的坐标不能再套用。
  std::uint32_t frame_width{0};
  std::uint32_t frame_height{0};
  std::uint64_t video_pts_us{0};

  bool usable() const noexcept { return display_width != 0 && display_height != 0; }
};

struct CursorChannelStats {
  std::uint64_t rows_sent{0};          // 真正上线的 cursor 条数
  std::uint64_t rows_coalesced{0};     // 被单槽覆盖掉的采样数（链路慢时的直接证据）
  std::uint64_t rows_unchanged{0};     // 状态没变的采样数（"没有新位置不产生流量"）
  std::uint64_t rows_keepalive{0};     // 其中真正发出去的心跳条数（1 Hz，见 §3.7 回退）
  std::uint64_t shapes_sent{0};
  std::uint64_t shape_bytes{0};
  std::uint64_t shape_requests{0};
  std::uint64_t shape_resends{0};
  std::uint64_t shape_resend_miss{0};  // 请求的 id 已经不在历史里（只能等它下一次出现）
  std::uint64_t read_failures{0};      // 读不到可画指针的采样数（含未显示）
  std::uint64_t idle_gaps{0};          // 超过 kCursorIdleFallbackUs 没有上线的拍数（回退判据）
  std::uint64_t send_failures{0};      // 本拍没发出去（队列 Busy/通道关），槽里留着最新值
  std::uint64_t transform_version{0};
  std::uint32_t last_x_norm{0};
  std::uint32_t last_y_norm{0};
  std::uint32_t last_shape_id{0};
  std::uint32_t last_seq{0};
};

class CursorChannelSender {
 public:
  CursorChannelSender(PeerSession& session, Clock& clock,
                      std::uint32_t max_hz = kCursorMaxHz);

  CursorChannelSender(const CursorChannelSender&) = delete;
  CursorChannelSender& operator=(const CursorChannelSender&) = delete;

  // 协商成功（客户端证明它支持光标通道）：开始采样与发送。幂等。
  void Activate();
  bool active() const noexcept { return active_; }

  // 运行期回退（schema_rev 27，COL-228）：这一拍该不该回退？nullopt = 通道正常。
  //
  // 两条判据：3 秒没有任何一条 cursor 上线（IdleTimeout），或这一轮激活之后出现过
  // 发送失败（SendFailed —— 通道已经不可写，再等只会让用户一直看不到指针）。
  // 判定放在发送侧而不是 host_runner：这两个计数只有这里看得全，且单测能直接驱动。
  std::optional<protocol::CursorFallbackReason> NeedsFallback(std::uint64_t now_us);

  // 回退之后再激活（客户端重发协商信号）：把 last_sent 作废，让第一条状态立刻上线，
  // 心跳窗口从这一刻重算 —— 一次回退不许把通道锁死。
  void Reactivate();

  // 上一次真正发出 cursor 的时刻（墙钟微秒）。host_runner 用它写回退消息的 last_seq 对照。
  std::uint64_t last_row_us() const noexcept { return last_row_us_; }

  // 客户端点名要某个形状（LRU 淘汰后再遇到）。shape_id = 0 是**协商信号**（"我要光标
  // 通道"），由调用方处理，这里只记账并且不重发任何形状。
  void OnShapeRequest(const protocol::CursorShapeRequest& request);

  // 几何变化（换屏 / 缩放 / 输出尺寸变了）：transform_version +1，并立刻同步一次位置。
  //
  // 为什么几何变化必须立刻发一条：客户端丢弃 transform_version 与当前帧不一致的坐标，
  // 变化之后若还沿用「状态没变就不发」，主控端的指针会停在旧位置直到用户再动一下鼠标。
  void OnGeometry(const CursorFrameGeometry& geometry);

  // 每拍调用：采样 → 必要时发形状 → 有变化时发位置。节流到 max_hz。
  // source 非 const：ReadCursor 是一次读取系统状态的动作，平台实现内部会更新自己的快照。
  void Poll(media::CursorSource& source);

  // 每秒一行的诊断（由调用方按自己的节拍调用）。字段口径见 docs/session-channels.md。
  void Report() const;

  const CursorChannelStats& stats() const noexcept { return stats_; }
  const CursorFrameGeometry& geometry() const noexcept { return geometry_; }

 private:
  struct State {
    bool valid{false};
    bool visible{false};
    std::uint32_t x_norm{0};
    std::uint32_t y_norm{0};
    std::uint32_t shape_id{0};
    std::uint32_t transform_version{0};
    std::uint32_t display_id{0};
  };

  bool SameState(const State& a, const State& b) const noexcept;
  // 把槽里的形状/位置真正交出去。失败**不清槽**：那一刻的值是最新的。
  void Flush(const State& state);

  PeerSession& session_;
  Clock& clock_;
  std::uint64_t min_interval_us_{0};
  // 运行期回退的窗口（3 秒）与心跳间隔（1 秒）。心跳是回退判据的前提：静止桌面本来
  // 就不产生新状态，没有心跳就分不清「静止」与「断了」。
  std::uint64_t last_row_us_{0};
  std::uint64_t active_since_us_{0};
  std::uint64_t send_failures_base_{0};
  std::uint64_t last_sample_us_{0};
  // 有没有采过样。用独立标志而不是 last_sample_us_ != 0：FakeClock 从 0 起步时
  // 第二次采样会被当成第一次放行（单测实测：1 ms 内连发 2 条）。
  bool sampled_once_{false};
  bool active_{false};
  CursorFrameGeometry geometry_{};
  // 已经算出过的形状 → 位图（按 id 留最近 kCursorShapeHistory 个）。
  std::map<std::uint32_t, media::CursorShape> shapes_;
  std::uint32_t current_shape_id_{0};
  // 还没发出去的形状（形状变了，客户端还不知道）。
  bool shape_pending_{false};
  media::CursorShape pending_shape_{};
  std::uint32_t pending_shape_id_{0};
  // 单槽：最新的位置状态。空（!valid）时一个字节都不写。
  State slot_{};
  State last_sent_{};
  std::uint32_t next_seq_{1};
  CursorChannelStats stats_{};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CURSOR_CHANNEL_HPP_
