// 本地键鼠禁用（schema_rev 38）：WH_KEYBOARD_LL + WH_MOUSE_LL 低级钩子实现。
//
// 过滤判定在 native/common/include/nycdesk/session/input_block.hpp（纯函数，MinGW 单测
// 钉住「注入放行 / 物理吞掉」）；本文件只做 OS 调用：装/撤钩子、取 flags、返回 1 吞事件。
//
// 为什么用低级钩子而不是 BlockInput()：BlockInput 会把**注入**事件也一起挡掉（远程控制
// 直接失灵），而且需要更高权限；低级钩子能按 INJECTED 标志区分本地物理输入与远程注入。
// 为什么钩子装在遮罩线程：低级钩子要求安装它的线程泵消息，否则系统超时后会自动摘掉；
// 遮罩线程本来就有 GetMessageW 循环，复用它不新增线程。

#include "input_block_win.hpp"

#include "nycdesk/session/input_block.hpp"

#include <atomic>

namespace nycdesk {
namespace platform {
namespace {

std::atomic<bool> g_installed{false};
HHOOK g_keyboard_hook = nullptr;
HHOOK g_mouse_hook = nullptr;

HMODULE ModuleForProc(const void* proc) {
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(proc), &module)) {
    return module;
  }
  return GetModuleHandleW(nullptr);
}

LRESULT CALLBACK KeyboardHookProc(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    if (info != nullptr) {
      const bool injected = session::IsInjectedInputFlags(
          info->flags, LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED);
      if (session::ShouldSwallowLocalInput(injected)) {
        return 1;
      }
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

LRESULT CALLBACK MouseHookProc(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
    if (info != nullptr) {
      const bool injected = session::IsInjectedInputFlags(
          info->flags, LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED);
      if (session::ShouldSwallowLocalInput(injected)) {
        return 1;
      }
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

}  // namespace

bool InstallInputBlockHooks(DWORD* os_error) {
  if (g_installed.load()) {
    return true;
  }
  if (os_error != nullptr) {
    *os_error = 0;
  }
  const HHOOK keyboard = SetWindowsHookExW(
      WH_KEYBOARD_LL, KeyboardHookProc,
      ModuleForProc(reinterpret_cast<const void*>(&KeyboardHookProc)), 0);
  if (keyboard == nullptr) {
    if (os_error != nullptr) {
      *os_error = GetLastError();
    }
    return false;
  }
  const HHOOK mouse = SetWindowsHookExW(
      WH_MOUSE_LL, MouseHookProc,
      ModuleForProc(reinterpret_cast<const void*>(&MouseHookProc)), 0);
  if (mouse == nullptr) {
    const DWORD error = GetLastError();
    UnhookWindowsHookEx(keyboard);
    if (os_error != nullptr) {
      *os_error = error;
    }
    return false;
  }
  g_keyboard_hook = keyboard;
  g_mouse_hook = mouse;
  g_installed.store(true);
  return true;
}

void UninstallInputBlockHooks() {
  if (g_keyboard_hook != nullptr) {
    UnhookWindowsHookEx(g_keyboard_hook);
    g_keyboard_hook = nullptr;
  }
  if (g_mouse_hook != nullptr) {
    UnhookWindowsHookEx(g_mouse_hook);
    g_mouse_hook = nullptr;
  }
  g_installed.store(false);
}

bool InputBlockHooksInstalled() noexcept { return g_installed.load(); }

}  // namespace platform
}  // namespace nycdesk
