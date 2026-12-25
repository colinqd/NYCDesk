#include "nycdesk/unlock/secure_window_win.hpp"

#include <cstdio>
#include <cwctype>

namespace nycdesk {
namespace unlock {

namespace {

bool ClassNameContains(HWND window, const wchar_t* needle) {
  wchar_t name[128]{};
  const int length = ::GetClassNameW(window, name, 128);
  if (length <= 0) {
    return false;
  }
  std::wstring lowered(name, static_cast<std::size_t>(length));
  for (wchar_t& ch : lowered) {
    ch = static_cast<wchar_t>(::towlower(ch));
  }
  return lowered.find(needle) != std::wstring::npos;
}

}  // namespace

HWND FindLogonUIWindow() {
  struct Search {
    HWND found;
  } search{nullptr};
  ::EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Search*>(param);
        if (::IsWindowVisible(window) == FALSE) {
          return TRUE;
        }
        if (ClassNameContains(window, L"logonui")) {
          state->found = window;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}

HWND FindFullScreenWindow(int screen_w, int screen_h) {
  struct Search {
    int width;
    int height;
    HWND found;
  } search{screen_w, screen_h, nullptr};
  ::EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Search*>(param);
        if (::IsWindowVisible(window) == FALSE) {
          return TRUE;
        }
        RECT rect{};
        if (::GetWindowRect(window, &rect) == FALSE) {
          return TRUE;
        }
        // 留 2px 容差：全屏窗口的矩形偶尔比屏幕小一两像素（边框/DPI 取整）。
        if (rect.right - rect.left >= state->width - 2 &&
            rect.bottom - rect.top >= state->height - 2) {
          state->found = window;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}

std::string DescribeWindow(const WindowInfo& window) {
  char line[256];
  std::snprintf(line, sizeof(line), "class=%s rect=%ld,%ld,%ld,%ld visible=%d",
                window.class_name.c_str(), window.left, window.top, window.width,
                window.height, window.visible ? 1 : 0);
  return line;
}

namespace {

WindowInfo Describe(HWND window) {
  WindowInfo info;
  wchar_t name[128]{};
  const int length = ::GetClassNameW(window, name, 128);
  if (length > 0) {
    // 类名是 ASCII（Edit / DirectUIHWND / Windows.UI.Core.CoreWindow）：逐字符窄化，
    // 不用 assign(wchar_t*, wchar_t*)（MSVC 会报 C4244 窄化告警，/WX 下等于编译失败）。
    info.class_name.reserve(static_cast<std::size_t>(length));
    for (int index = 0; index < length; ++index) {
      info.class_name.push_back(static_cast<char>(name[index]));
    }
  }
  RECT rect{};
  if (::GetWindowRect(window, &rect) != FALSE) {
    info.left = rect.left;
    info.top = rect.top;
    info.width = rect.right - rect.left;
    info.height = rect.bottom - rect.top;
  }
  info.visible = ::IsWindowVisible(window) != FALSE;
  return info;
}

}  // namespace

std::vector<WindowInfo> EnumerateChildWindows(HWND parent, std::size_t max_windows) {
  std::vector<WindowInfo> windows;
  if (parent == nullptr || max_windows == 0) {
    return windows;
  }
  struct Ctx {
    std::vector<WindowInfo>* windows;
    std::size_t max_windows;
  } ctx{&windows, max_windows};
  ::EnumChildWindows(
      parent,
      [](HWND child, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Ctx*>(param);
        if (state->windows->size() >= state->max_windows) {
          return FALSE;
        }
        state->windows->push_back(Describe(child));
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&ctx));
  return windows;
}

std::vector<WindowInfo> EnumerateTopLevelWindows(std::size_t max_windows) {
  std::vector<WindowInfo> windows;
  if (max_windows == 0) {
    return windows;
  }
  struct Ctx {
    std::vector<WindowInfo>* windows;
    std::size_t max_windows;
  } ctx{&windows, max_windows};
  ::EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Ctx*>(param);
        if (state->windows->size() >= state->max_windows) {
          return FALSE;
        }
        state->windows->push_back(Describe(window));
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&ctx));
  return windows;
}

std::vector<std::string> DescribeLogonUIChildren(HWND parent, std::size_t max_lines) {
  std::vector<std::string> lines;
  if (parent == nullptr || max_lines == 0) {
    return lines;
  }
  struct Ctx {
    std::vector<std::string>* lines;
    std::size_t max_lines;
  } ctx{&lines, max_lines};
  ::EnumChildWindows(
      parent,
      [](HWND child, LPARAM param) -> BOOL {
        auto* state = reinterpret_cast<Ctx*>(param);
        if (state->lines->size() >= state->max_lines) {
          return FALSE;
        }
        wchar_t name[128]{};
        const int length = ::GetClassNameW(child, name, 128);
        RECT rect{};
        ::GetWindowRect(child, &rect);
        char line[256];
        std::snprintf(line, sizeof(line),
                      "logonui_child class=%.*ls rect=%ld,%ld,%ld,%ld visible=%d",
                      length > 0 ? length : 0, name, static_cast<long>(rect.left),
                      static_cast<long>(rect.top), static_cast<long>(rect.right - rect.left),
                      static_cast<long>(rect.bottom - rect.top),
                      ::IsWindowVisible(child) != FALSE ? 1 : 0);
        state->lines->push_back(line);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&ctx));
  return lines;
}

}  // namespace unlock
}  // namespace nycdesk
