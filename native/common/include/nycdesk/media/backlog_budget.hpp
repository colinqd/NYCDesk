// 视频积压的判据窗口（毫秒）：**一个数，两个消费者**。
//
//   * 被控端（session/host_runner.cpp）用它决定「在途视频折成链路时间超过多少就不再收新帧」；
//   * 主控端的判定（media/feedback_gate.cpp）用它决定「这个样本算不算拥塞证据」。
//
// 两者必须相等。不相等时的现场是「我们在丢帧，而判定说不算拥塞」——两边各自的日志都正常，
// 只有把两个数放在一起才看得出来（feedback_gate.cpp 的旧注释点名过这个风险，但当时两边
// 各写一份 250，没有任何东西把它们连起来：改一侧，两侧的单测都还是绿的）。
//
// 为什么不做成参数：它是一条产品判据 —— 250 ms 就是用户还能当成「实时」的上限，不是一个
// 可调旋钮。所以这里只有一个 inline constexpr，两处都引用它：改这一处，两侧行为同时变，
// 没有「另一处忘了改」这种可能。

#ifndef NYCDESK_MEDIA_BACKLOG_BUDGET_HPP_
#define NYCDESK_MEDIA_BACKLOG_BUDGET_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/** 视频积压判据窗口：超过它，屏幕上的一帧就已经比桌面晚四分之一秒。 */
inline constexpr std::uint32_t kVideoBacklogBudgetMs = 250;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_BACKLOG_BUDGET_HPP_
