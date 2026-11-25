#include "flutter_window.h"

#include <optional>

#include <flutter_plugin_registrar.h>

#include "flutter/generated_plugin_registrant.h"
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
  SetChildContent(flutter_controller_->view()->GetNativeWindow());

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
  // Stop the bridge (drop channel handler, unregister engine textures) before
  // tearing down the engine.
  if (native_texture_bridge_) {
    native_texture_bridge_ = nullptr;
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
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}
