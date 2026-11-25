#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <windows.h>

#include <cwchar>

#include "flutter_window.h"
#include "utils.h"

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE prev,
                      _In_ wchar_t *command_line, _In_ int show_command) {
  // Attach to console when present (e.g., 'flutter run') or create a
  // new console when running with a debugger.
  if (!::AttachConsole(ATTACH_PARENT_PROCESS) && ::IsDebuggerPresent()) {
    CreateAndAttachConsole();
  }

  // Initialize COM, so that it is available for use in the library and/or
  // plugins.
  ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  flutter::DartProject project(L"data");

  std::vector<std::string> command_line_arguments =
      GetCommandLineArguments();

  project.set_dart_entrypoint_arguments(std::move(command_line_arguments));

  // NYCDESK_WINDOW_MODE=hidden|normal (case-insensitive, default normal).
  // hidden: WS_EX_TOOLWINDOW, no taskbar icon, window stays invisible (for
  //         unattended screenshots/automation).
  // normal: standard overlapped window with a taskbar icon; minimizing and
  //         restoring from the taskbar is the default Win32 behavior.
  bool hidden_window = false;
  wchar_t window_mode[32] = {};
  const DWORD window_mode_len = ::GetEnvironmentVariableW(
      L"NYCDESK_WINDOW_MODE", window_mode, ARRAYSIZE(window_mode));
  if (window_mode_len > 0 && window_mode_len < ARRAYSIZE(window_mode) &&
      _wcsicmp(window_mode, L"hidden") == 0) {
    hidden_window = true;
  }

  FlutterWindow window(project, hidden_window);
  Win32Window::Point origin(10, 10);
  Win32Window::Size size(1280, 720);
  if (!window.Create(L"nycdesk_desktop_ui", origin, size, hidden_window)) {
    return EXIT_FAILURE;
  }
  window.SetQuitOnClose(true);

  ::MSG msg;
  while (::GetMessage(&msg, nullptr, 0, 0)) {
    ::TranslateMessage(&msg);
    ::DispatchMessage(&msg);
  }

  ::CoUninitialize();
  return EXIT_SUCCESS;
}
