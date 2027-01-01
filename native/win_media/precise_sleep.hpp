// 高分辨率睡眠（NYCD-506 P1）：Windows 11 新版本（本机 26300）会在进程启动约 3 秒后
// 对普通 Sleep / sleep_for 做计时器合并，即使 timeBeginPeriod(1) 返回成功，Sleep(1)
// 也会退回 ~15.6ms；会话循环、WGC 帧池轮询和光标采样都会因此掉到 ~30 拍/秒以下。
// CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 是系统提供的不受合并影响的等待路径（实测
// 持续 8 秒每拍 ~1.4ms）。失败时退回 Sleep，保证旧系统仍可运行。

#ifndef NYCDESK_WIN_MEDIA_PRECISE_SLEEP_HPP_
#define NYCDESK_WIN_MEDIA_PRECISE_SLEEP_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {
namespace win {

void PreciseSleepMs(std::uint32_t ms);

}  // namespace win
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_PRECISE_SLEEP_HPP_
