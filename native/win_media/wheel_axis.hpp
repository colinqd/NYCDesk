// 协议滚轮增量 ↔ Win32 注入/采集增量的换算（Windows 平台内部头，不导出）。
//
// 为什么要单独一个文件、两条 constexpr 函数：
//
// 1. **两套符号约定正好相反，换算只能有一处。** 协议（session.input）为了两端一致，
//    把两轴定成同一个含义：**正值 = 内容向下 / 向右移动**（也就是「内容跟着手指走」，
//    见 protocol.toml 的 wheel / hwheel doc）。而 Win32 的 MOUSEEVENTF_WHEEL /
//    MOUSEEVENTF_HWHEEL 的 mouseData **正值是「滚轮往上 / 往右转」**，
//    表现出来是内容**往下 / 往左**移动。纵向这两条约定恰好对齐（往上转 = 内容下移），
//    横向则相反 —— 直接照抄会让「手指往右拖，画面往左跑」，正是主控端 2026-11-28
//    报的那个方向 bug 的镜像版本。
// 2. 换算放在这里就能被单测直接钉住（native/win_media/tests/wheel_axis_test.cpp）：
//    SendInput 本身没法在 ctest 里断言，能断言的是「喂给 mouseData 的那个数」。
// 3. 采集方向（Raw Input 的 RI_MOUSE_HWHEEL）同理：usButtonData 正值 = 向右转，
//    换算回协议口径也要取反，否则「被控端反向控制主控端」时横向又是反的。

#ifndef NYCDESK_WIN_MEDIA_WHEEL_AXIS_HPP_
#define NYCDESK_WIN_MEDIA_WHEEL_AXIS_HPP_

#include <cstdint>

namespace nycdesk::media::win {

// 协议 wheel（正 = 内容下移） → MOUSEEVENTF_WHEEL 的 mouseData（正 = 向上转 = 内容下移）。
// 纵向两侧同向，所以是恒等映射；写出来是为了让两条轴放在一起看，谁取反一目了然。
constexpr std::int32_t WheelMouseDataFromWire(std::int16_t wire_delta) noexcept {
  return static_cast<std::int32_t>(wire_delta);
}

// 协议 hwheel（正 = 内容右移） → MOUSEEVENTF_HWHEEL 的 mouseData（正 = 向右转 = 内容左移）。
// 取反后才是「内容跟手」。mouseData 是 DWORD 但语义是**有符号** LONG，调用方必须按
// LONG 扩符号再转 DWORD，否则负值会变成 +65280 那种天文数字。
constexpr std::int32_t HWheelMouseDataFromWire(std::int16_t wire_delta) noexcept {
  return -static_cast<std::int32_t>(wire_delta);
}

// Raw Input 的 RI_MOUSE_HWHEEL usButtonData（正 = 向右转 = 内容左移） → 协议 hwheel（正 = 内容右移）。
constexpr std::int16_t HWheelWireFromRaw(std::int32_t raw_delta) noexcept {
  return static_cast<std::int16_t>(-raw_delta);
}

// Raw Input 的 RI_MOUSE_WHEEL usButtonData（正 = 向上转 = 内容下移） → 协议 wheel。
constexpr std::int16_t WheelWireFromRaw(std::int32_t raw_delta) noexcept {
  return static_cast<std::int16_t>(raw_delta);
}

}  // namespace nycdesk::media::win

#endif  // NYCDESK_WIN_MEDIA_WHEEL_AXIS_HPP_
