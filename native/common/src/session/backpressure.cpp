#include "nycdesk/session/backpressure.hpp"

#include <cstddef>
#include <cstdint>

#include "nycdesk/media/backlog_budget.hpp"

namespace nycdesk {
namespace session {

namespace {

// ---- 视频积压预算（NYCD-129）----
//
// 视频道上允许多少积压之后就不再收新帧。250 ms 是"用户还能当它实时"的上限：超过它，
// 屏幕上的一帧就已经比桌面晚了四分之一秒，再多压只会把延迟继续推高（而用户要的是最新一帧）。
//
// 折算用的是**主控端回报的实收速率**，不是本端 SendQueue 的速率估计。为什么：那份估计要
// 速率采样窗口攒满（8 x 250 ms）之后才有效，而链路饱和时会话循环一次阻塞一帧的时长、采样
// 变得稀疏，估计迟迟不收敛 —— 实测同一套参数下"收敛了"就降一次档、"没收敛"就一次都没有
// （NYCD-129 §3）。实收速率是主控端当场数出来的字节数，与我们的发送节奏无关，而且它正是
// 控制器"降多少"用的同一个数，两处口径因此天然一致。
//
// 窗口本身**不在这里定义**：它与主控端「算不算拥塞证据」的那条判据是同一个数，只在
// media/backlog_budget.hpp 里写一次（两处各写一份 250 时，改一侧两侧单测都还是绿的）。
// 这里不再另起一个同名常量：同一个数两个名字，读代码的人还得回去确认它们相等。
// 还没收到过反馈（会话刚开始）时的宽松定值：那时按 250 ms 折算会得到 0 字节、第一帧就被丢，
// "还不知道带宽就把画面丢光"比多压一点严重得多。
constexpr std::size_t kVideoBacklogUnknownRateBytes = 512u * 1024u;

// 摄像头积压预算：判据只看**摄像头这一条道**的队列，与桌面那一路无关。
//
// 2026-12-09 真机"摄像头已打开但没有帧"的根因就在这里：原来读的是 `stats().video.queued_bytes`
// （桌面那条道），桌面一有积压就把摄像头帧整帧丢掉，camera_tx 从头到尾是 0。两条流共用一条道，
// 就等于让先入队的、码率是摄像头十倍的桌面流决定摄像头能不能发。
//
// 400 ms 是「还能看」的上界：超过它，画面里的人和动作就已经对不上了。
constexpr std::uint32_t kCameraBacklogBudgetMs = 400;
// 单颗关键帧可能就超过 400 ms 的额度（1080p 的 IDR 几十 KB），所以给一个地板，
// 否则每次 IDR 之后的第一帧都会被自己丢掉，摄像头变成"每 30 帧出一帧"。
constexpr std::size_t kCameraBacklogFloorBytes = 128u * 1024u;

}  // namespace

std::size_t VideoBacklogLimit(std::uint32_t link_kbps) noexcept {
  if (link_kbps == 0) {
    return kVideoBacklogUnknownRateBytes;
  }
  // kbps × 1000 ÷ 8 = 字节/秒；× 250ms ÷ 1000 = 250ms 的字节数。
  return static_cast<std::size_t>(link_kbps) * 1000u / 8u * media::kVideoBacklogBudgetMs / 1000u;
}

std::uint32_t VideoBacklogMs(std::size_t queued_bytes, std::uint32_t link_kbps) noexcept {
  if (link_kbps == 0) {
    return 0;
  }
  // 字节 × 8 ÷ kbps = 毫秒。旧口径写 ×8000，是因为 feedback_link_kbps 当时存的是 bps
  // （recv_bytes × 8000 ÷ interval_ms），两处 1000 倍误差互相抵消；但 VideoBacklogLimit
  // 没有跟着抵消，限值被放大 1000 倍（2 Mbps 链路上是 66 MB 而不是 66 KB），
  // 「在途超过 250ms 就丢新帧」这条判据因此从未生效（NYCD-414 实测 limit=66013062）。
  const std::uint64_t ms =
      static_cast<std::uint64_t>(queued_bytes) * 8ull / static_cast<std::uint64_t>(link_kbps);
  return static_cast<std::uint32_t>(ms > 0xFFFFFFFFull ? 0xFFFFFFFFull : ms);
}

std::size_t CameraBacklogLimit(std::uint32_t camera_kbps) noexcept {
  const std::uint32_t kbps = camera_kbps == 0 ? 800u : camera_kbps;
  const std::size_t by_budget =
      static_cast<std::size_t>(kbps) * 1000u / 8u * kCameraBacklogBudgetMs / 1000u;
  return by_budget > kCameraBacklogFloorBytes ? by_budget : kCameraBacklogFloorBytes;
}

// 概率丢帧的采样器：判定只依赖 (frame_id, seed)，同一个 seed 永远丢同一批帧。
// 刻意不用 <random>：验收数字要能复现，而 std::uniform_int_distribution 的实现是
// 库内定的，换编译器/换版本就可能换序列。
bool DropByRate(std::uint32_t frame_id, std::uint32_t seed, std::uint32_t percent) noexcept {
  std::uint32_t x = frame_id * 2654435761u ^ (seed == 0u ? 0x9e3779b9u : seed);
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return (x % 100u) < percent;
}

}  // namespace session
}  // namespace nycdesk
