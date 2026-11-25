// 显示器枚举的**平台契约**（纯数据，不暴露任何图形 API 句柄）。
//
// 为什么从 MediaEngine 拆出来：会话层需要在**没有创建媒体引擎**时也能枚举显示器
// （配对页展示、选择目标屏、Linux/Android 复用同一份会话代码）。把它挂在
// CaptureBackend 上会迫使每个调用方先构造一个捕获后端。
//
// 实现：
//   * Windows —— native/win_media/display_win.cpp（WGC/DXGI/GDI 三个后端共用）；
//   * Linux / Android —— 随 W3.x 落地。
//
// id 稳定性：主屏优先，其余按 (x, y) 升序分配 1..N（规则与 common/display_map.hpp 一致），
// 不依赖 EnumDisplayMonitors 的原始顺序 —— 那个顺序跨启动不保证一致。

#ifndef NYCDESK_PLATFORM_DISPLAY_HPP_
#define NYCDESK_PLATFORM_DISPLAY_HPP_

#include <vector>

#include "nycdesk/common/display_map.hpp"

namespace nycdesk {
namespace platform {

// 枚举当前显示器。失败（无权限/无桌面会话）返回空表，不抛异常。
std::vector<DisplayInfo> EnumerateDisplays();

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_DISPLAY_HPP_
