#include "nycdesk/unlock/type_keys_win.hpp"

#include <windows.h>

namespace nycdesk {
namespace unlock {

bool PlanScancodeStrokes(std::wstring_view wide, void* layout, std::vector<KeyStroke>* out) {
  if (out == nullptr) {
    return false;
  }
  out->clear();
  out->reserve(wide.size());
  const HKL hkl = static_cast<HKL>(layout);
  for (const wchar_t unit : wide) {
    // 低字节 = 虚拟键，高字节 = 需要的修饰键位（bit0 = Shift，bit1 = Ctrl，bit2 = Alt）。
    // 用**目标窗口**的布局而不是本线程的：注入落在那个窗口，键位必须按它的布局算。
    const SHORT mapped = ::VkKeyScanExW(unit, hkl);
    if (mapped == -1) {
      out->clear();
      return false;
    }
    const BYTE state = static_cast<BYTE>((mapped >> 8) & 0xFF);
    // 只接受「无修饰」与「仅 Shift」：Ctrl/Alt 组合不是打字，按下去会变成快捷键
    // （口令里出现一个 Ctrl 组合，等于在登录界面上乱按快捷键）。
    if ((state & ~1) != 0) {
      out->clear();
      return false;
    }
    const UINT scan = ::MapVirtualKeyExW(static_cast<UINT>(mapped & 0xFF), MAPVK_VK_TO_VSC, hkl);
    if (scan == 0) {
      out->clear();
      return false;
    }
    out->push_back(KeyStroke{static_cast<std::uint16_t>(scan), (state & 1) != 0});
  }
  return true;
}

}  // namespace unlock
}  // namespace nycdesk
