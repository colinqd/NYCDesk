// 背压与丢帧的**纯计算**：视频/摄像头两路积压预算 + 可复现的概率丢帧。
//
// 为什么单独一个 TU：这三样是宿主会话循环里唯一"只依赖几个整数、与媒体/传输/OS 无关"的判据，
// 以前夹在 6000 行的 host_runner.cpp 中间，改一个阈值要在整个编译单元里翻。搬出来之后
// 它们可以被任何一端复用（主控端的判定用的是同一个 250 ms，见 media/backlog_budget.hpp）。
//
// 一个数只写一次：视频那条的窗口来自 `media/backlog_budget.hpp`，这里不再另起同名常量 ——
// 两处各写一份 250 时，改一侧两侧单测都还是绿的。

#ifndef NYCDESK_SESSION_BACKPRESSURE_HPP_
#define NYCDESK_SESSION_BACKPRESSURE_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace session {

/** 视频道当前允许的积压字节数；link_kbps == 0（还没收到过反馈）时给宽松定值。 */
std::size_t VideoBacklogLimit(std::uint32_t link_kbps) noexcept;

/** 在途视频折成链路时间的毫秒数；link_kbps == 0 时返回 0 = "没法判"。 */
std::uint32_t VideoBacklogMs(std::size_t queued_bytes, std::uint32_t link_kbps) noexcept;

/** 摄像头那一路当前允许的积压字节数（只看摄像头自己的速率，与桌面无关）。 */
std::size_t CameraBacklogLimit(std::uint32_t camera_kbps) noexcept;

/** 概率丢帧：判定只依赖 (frame_id, seed)，同一个 seed 永远丢同一批帧。 */
bool DropByRate(std::uint32_t frame_id, std::uint32_t seed, std::uint32_t percent) noexcept;

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_BACKPRESSURE_HPP_
