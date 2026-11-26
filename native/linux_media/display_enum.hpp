// RandR 屏表：原始根窗口几何（给捕获后端）与 DisplayInfo（给会话层）的连接点。
//
// 为什么分成两层，而不是直接产出 DisplayInfo：
//   捕获后端要的是「根窗口里的一个矩形」——XGetImage/XShmGetImage 的源坐标必须是 X 的
//   原始坐标；而 wire 上的 Display 按 docs/contracts.md §4 的约定「主屏 = 虚拟桌面原点
//   (0,0)」（wire 结构里**没有** primary 位，三端靠这条判定主屏）。X11 的根坐标空间恒从
//   (0,0) 起、主屏却可能落在 (1920,0)，所以只有 ToDisplayInfos 做一次「以主屏原点为基准」
//   的整体平移；归一化坐标 → 像素、物理像素 → 注入坐标这些数学一律留在 native/common 的
//   DisplayMap，本层一个都不做。
//
// 为什么 id 要自己分配：XRRGetMonitors 的返回顺序跨进程不保证一致（与 Windows 的
// EnumDisplayMonitors 同性质），按「主屏优先 + (x, y) 升序」排序后再编号 1..N，
// 与 native/win_media/display_win.cpp 同一规则；0 永远是「主屏」别名而不是真实 id。
//
// 为什么本头文件**不** include <X11/Xlib.h>：
//   X11 是宏污染源（X.h 的 `None`、`Bool`，Xlib.h 的 `Display` typedef），而生成物
//   nycdesk/protocol_gen.hpp 里有 `protocol::Display` 与 `MouseButton::None`。两者进同一个
//   翻译单元时，谁先谁后都能编出「能过但语义被宏改写」的代码。所以 X 类型只出现在 .cpp 里，
//   对外只给 MonitorGeometry 这种纯数据。
//
// X11 与 Windows 的两处语义差异（记在这里，免得后来的人以为漏了）：
//   1. 根坐标没有负值（根窗口从 0,0 开始），Windows 的副屏可以在负坐标；平移之后
//      Linux 上「主屏右侧的屏」在表里是正的、「主屏左侧的屏」是负的 —— 与 Windows 一致；
//   2. scale 恒为 1.0：X11 没有按显示器生效的缩放（Xft.dpi 是字体提示，不是坐标变换），
//      RandR 的毫米尺寸是面板标称尺寸（Xvfb 甚至报 0×0）。把标称 DPI 当 scale 会让
//      相对位移的整体灵敏度偏掉，所以这里如实报 1.0 / 96dpi。

#ifndef NYCDESK_LINUX_MEDIA_DISPLAY_ENUM_HPP_
#define NYCDESK_LINUX_MEDIA_DISPLAY_ENUM_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/platform/display.hpp"

namespace nycdesk {
namespace linux_media {

// 一块屏在根窗口里的原始几何（X 坐标，永不平移）。
struct MonitorGeometry {
  std::uint32_t id{0};
  std::string name{};
  std::int32_t x{0};
  std::int32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  bool primary{false};
};

// 枚举当前 X 会话的全部屏；顺序 = id 顺序（主屏优先，其余按 (x, y) 升序）。
// 三条路径依次退化：RandR 1.5 monitors → RandR 1.2 CRTC → 单块屏（无 RandR）。
// 空表只在 X 连接不可用时出现（DISPLAY 未设置 / 服务端拒绝）。
std::vector<MonitorGeometry> EnumerateMonitors();

// 按 display_id 解析屏：0 = 主屏别名，其余精确匹配。找不到返回 nullptr，
// 由调用方决定是否回退 —— 这里不替调用方吞掉「请求了一块不存在的屏」。
const MonitorGeometry* FindMonitor(const std::vector<MonitorGeometry>& monitors, std::uint32_t display_id) noexcept;

// 原始几何 → platform 契约的 DisplayInfo（含「主屏原点为基准」的平移）。
std::vector<DisplayInfo> ToDisplayInfos(const std::vector<MonitorGeometry>& monitors);

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_DISPLAY_ENUM_HPP_
