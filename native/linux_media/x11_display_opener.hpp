// 「连 X server」这一个动作的唯一入口，并且**可在测试里替换**。
//
// 为什么必须能替换：重试的**成功分支**（前几次失败、之后成功）在真实环境里只由瞬时故障驱动。
// 实测 12 轮完整 CI 里一次都没撞上（撞到的全是负向用例的「全部失败」分支），
// 而不能被执行的代码路径等于不存在。测试用一个「前 N 次返回空、之后返回非空」的假 opener
// 就能确定性地走一遍，且不依赖 X server 是否稳定 —— 而 WSLg 的 X 恰恰不稳定。
//
// attempts/delay 由调用方给：产品侧从环境变量取默认（见 x11_capture.cpp 的 ReadOpenEnv），
// 测试夹具用一个更短的固定值，单测用 1ms 让用例不拖时间。

#ifndef NYCDESK_LINUX_MEDIA_X11_DISPLAY_OPENER_HPP_
#define NYCDESK_LINUX_MEDIA_X11_DISPLAY_OPENER_HPP_

#include "x11_internal.hpp"

namespace nycdesk {
namespace linux_media {

using DisplayOpener = Display* (*)();

// 有上限地连接 X server：每次失败打一行日志；放弃时再打一行，写明尝试次数与累计等待时长，
// 让运维看到 IoError 时能分清「X 真没了」和「等得不够久」。返回值只保证是「成功打开时的连接」。
Display* OpenDisplayWithRetry(int attempts, int delay_ms, DisplayOpener opener);

// 产品路径用这一个：尝试次数/间隔取自 NYCDESK_X11_OPEN_ATTEMPTS / NYCDESK_X11_OPEN_DELAY_MS，
// 非法值退回默认并打一行日志。捕获与注入共用同一份「等多久、试几次」的口径 ——
// 两条路径各读一套环境变量，运维调一个不生效是最容易踩的坑。
Display* OpenDisplayWithEnvRetry();

// 单次连接入口（枚举/探测用）：与上面共用同一个可替换的 opener，但不重试。
Display* OpenDisplayOnce();

// 测试用：在作用域内替换「连 X」这一个动作（析构还原真实 XOpenDisplay）。
//
// 为什么需要：`Init`/枚举路径上的 X IO 错误（连上之后 X server 立刻消失）在真实环境里
// 只能靠杀 Xvfb 撞，而窗口只有几毫秒。用一个「连上就把 fd 关掉」的 opener 就能确定性地
// 让下一条 X 请求触发 IO 错误，验证守卫真的覆盖到了 Init（NYCD-352 F-08）。
class ScopedDisplayOpener {
 public:
  explicit ScopedDisplayOpener(DisplayOpener opener) noexcept;
  ~ScopedDisplayOpener();
  ScopedDisplayOpener(const ScopedDisplayOpener&) = delete;
  ScopedDisplayOpener& operator=(const ScopedDisplayOpener&) = delete;
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_X11_DISPLAY_OPENER_HPP_
