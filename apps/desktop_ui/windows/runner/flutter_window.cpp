#include "flutter_window.h"

#include <optional>

#include <flutter_plugin_registrar.h>

#include "cursor_clip_bridge.h"
#include "flutter/generated_plugin_registrant.h"
#include "ime_bridge.h"
#include "native_texture_bridge.h"

FlutterWindow::FlutterWindow(const flutter::DartProject& project, bool hidden)
    : project_(project), hidden_(hidden) {}

FlutterWindow::~FlutterWindow() {}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

  RECT frame = GetClientArea();

  // The size here must match the window dimensions to avoid unnecessary surface
  // creation / destruction in the startup path.
  flutter_controller_ = std::make_unique<flutter::FlutterViewController>(
      frame.right - frame.left, frame.bottom - frame.top, project_);
  // Ensure that basic setup of the controller was successful.
  if (!flutter_controller_->engine() || !flutter_controller_->view()) {
    return false;
  }
  RegisterPlugins(flutter_controller_->engine());

  // FFI texture bridge: obtain the engine's texture registrar so Dart can
  // register shared handles as external textures. The registrar is owned by
  // the engine, so the bridge must not outlive flutter_controller_.
  const FlutterDesktopPluginRegistrarRef registrar =
      flutter_controller_->engine()->GetRegistrarForPlugin("nycdesk_texture");
  if (registrar != nullptr) {
    const FlutterDesktopTextureRegistrarRef texture_registrar =
        FlutterDesktopRegistrarGetTextureRegistrar(registrar);
    if (texture_registrar != nullptr) {
      native_texture_bridge_ = std::make_unique<NativeTextureBridge>(
          flutter_controller_->engine()->messenger(), texture_registrar);
    }
  }
  // Cursor clip channel: ClipCursor/clear only. Dart supplies the rectangle in
  // physical client pixels; this window's HWND turns it into screen coordinates --
  // the runner is the only place that knows where the window sits on screen.
  cursor_clip_bridge_ = std::make_unique<CursorClipBridge>(
      flutter_controller_->engine()->messenger(), GetHandle());
  // IME channel: session page disables the local IME by default so physical keys
  // reach the remote unchanged (see ime_bridge.h for why Flutter cannot do this).
  ime_bridge_ = std::make_unique<ImeBridge>(flutter_controller_->engine()->messenger());

  SetChildContent(flutter_controller_->view()->GetNativeWindow());

  // NYCD-243 / NYCD-255：没有直连输出（间接-only）或一条活动输出都没有时，Flutter 的 EGL
  // 窗口表面经 DWM 不呈现 / 根本没有输出可抓 —— 窗口整块空白或远端整块黑，而同机
  // Chrome/记事本看起来正常，像我们的 bug。启动时问一次系统，把「环境」与「我们的 bug」分开；
  // 提示条必须在这里画（见头文件）。两种拓扑的文案不同，由 common 里那张表决定。
  const nycdesk::platform::DisplayTopologyProbe topology = ProbeDisplayTopology();
  if (!hidden_) {
    display_topology_banner_.MaybeShow(GetHandle(), topology);
  }

  flutter_controller_->engine()->SetNextFrameCallback([this]() {
    // Hidden mode must stay invisible; Show() is also guarded in Win32Window.
    if (!hidden_) {
      this->Show();
    }
  });

  // Flutter can complete the first frame before the "show window" callback is
  // registered. The following call ensures a frame is pending to ensure the
  // window is shown. It is a no-op if the first frame hasn't completed yet.
  flutter_controller_->ForceRedraw();

  return true;
}

void FlutterWindow::OnDestroy() {
  // Restore the user's input method before the engine goes away: leaving TSF
  // deactivated affects the whole desktop, not just this app.
  if (ime_bridge_) {
    ime_bridge_ = nullptr;
  }
  // Stop the bridge (drop channel handler, unregister engine textures) before
  // tearing down the engine.
  if (native_texture_bridge_) {
    native_texture_bridge_ = nullptr;
  }
  // Release the clip before tearing down the engine: the clip is process-level
  // state, and leaking it hands the next launch a frozen mouse.
  if (cursor_clip_bridge_) {
    cursor_clip_bridge_ = nullptr;
  }
  if (flutter_controller_) {
    flutter_controller_ = nullptr;
  }

  Win32Window::OnDestroy();
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  // 顶部提示条是父窗口的子窗口、不是 Flutter 的：它的 WM_CTLCOLORSTATIC 必须在这里回，
  // 交给引擎只会落空（引擎只认识 FlutterView 那个 HWND 的子树）。
  if (message == WM_CTLCOLORSTATIC) {
    if (HBRUSH brush = display_topology_banner_.OnCtlColor(
            reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam))) {
      return reinterpret_cast<LRESULT>(brush);
    }
  }

  // Give Flutter, including plugins, an opportunity to handle window messages.
  if (flutter_controller_) {
    std::optional<LRESULT> result =
        flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam,
                                                      lparam);
    if (result) {
      return *result;
    }
  }

  switch (message) {
    case WM_FONTCHANGE:
      flutter_controller_->engine()->ReloadSystemFonts();
      break;
    // Window moved/resized/DPI changed: the screen rect moved with it. Without a
    // re-clip the cursor stays pinned to the previous rectangle.
    case WM_MOVE:
    case WM_SIZE:
    case WM_DPICHANGED:
      if (cursor_clip_bridge_) {
        cursor_clip_bridge_->Reapply();
      }
      // 提示条始终贴顶、占满客户区宽度；DPI 变了高度也要跟着变。
      display_topology_banner_.Reposition();
      break;
    // Release immediately on focus loss: Win32 does not clear ClipCursor when
    // another window takes the foreground.
    case WM_ACTIVATE:
      if (cursor_clip_bridge_ && LOWORD(wparam) == WA_INACTIVE) {
        cursor_clip_bridge_->Release();
      }
      break;
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}
