// NYCDesk common 基础值类型：输入/坐标/修饰键。
//
// 纪律：这里只放**平台无关**的值对象。协议里的枚举（Platform/Role/MouseButton/…）
// 一律来自 protocol_gen.hpp，本文件绝不重复定义 —— 否则就是「第二份协议定义」。

#ifndef NYCDESK_COMMON_TYPES_HPP_
#define NYCDESK_COMMON_TYPES_HPP_

#include <cstdint>

namespace nycdesk {

// 键盘扫描码（平台层负责把 VK / Xlib keycode 转成扫描码，common 不认识平台键码）。
using ScanCode = std::uint16_t;

// 修饰键状态。用独立 bool 而不是位掩码，是为了让平台层实现时不必自己发明位序。
struct Modifiers {
  bool ctrl{false};
  bool shift{false};
  bool alt{false};
  bool meta{false};
};

// 物理像素坐标（可为负：左/上方的副屏）。
struct AbsPoint {
  std::int32_t x{0};
  std::int32_t y{0};
};

// 归一化坐标，[0,1] 区间；用于「画面内的相对位置」这一层语义。
struct NormPoint {
  float u{0.0f};
  float v{0.0f};
};

// 相对位移（原始像素增量），平台层再按 DPI 换算。
struct RelDelta {
  std::int32_t dx{0};
  std::int32_t dy{0};
};

// SendInput 绝对坐标的上限（0..65535 覆盖整个虚拟桌面）。
inline constexpr std::int32_t kSendInputMax = 65535;

// 把值夹到 [0,1]；NaN 归一为 0（输入来自对端，必须防御）。
inline float Clamp01(float value) noexcept {
  if (!(value > 0.0f)) {  // 同时拦住 NaN
    return 0.0f;
  }
  if (value > 1.0f) {
    return 1.0f;
  }
  return value;
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_TYPES_HPP_
