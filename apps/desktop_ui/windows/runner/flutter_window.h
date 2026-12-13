#ifndef RUNNER_FLUTTER_WINDOW_H_
#define RUNNER_FLUTTER_WINDOW_H_

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>

#include <memory>

#include "display_topology_probe.h"
#include "win32_window.h"

class CursorClipBridge;
class ImeBridge;
class NativeTextureBridge;

// A window that does nothing but host a Flutter view.
class FlutterWindow : public Win32Window {
 public:
  // Creates a new FlutterWindow hosting a Flutter view running |project|.
  // |hidden| keeps the window off the taskbar and invisible (unattended mode).
  explicit FlutterWindow(const flutter::DartProject& project,
                         bool hidden = false);
  virtual ~FlutterWindow();

 protected:
  // Win32Window:
  bool OnCreate() override;
  void OnDestroy() override;
  LRESULT MessageHandler(HWND window, UINT const message, WPARAM const wparam,
                         LPARAM const lparam) noexcept override;

 private:
  // The project to run.
  flutter::DartProject project_;

  // Hidden window mode (no taskbar icon, window never shown).
  bool hidden_ = false;

  // The Flutter instance hosted by this window.
  std::unique_ptr<flutter::FlutterViewController> flutter_controller_;

  // Bridge registering FFI shared texture handles with the Flutter engine.
  std::unique_ptr<NativeTextureBridge> native_texture_bridge_;

  // Native half of mouse lock (ClipCursor). Destroyed before the engine; its
  // destructor clears any active clip.
  std::unique_ptr<CursorClipBridge> cursor_clip_bridge_;

  // Session page IME switch (nycdesk/ime). Default off: physical keys go raw.
  std::unique_ptr<ImeBridge> ime_bridge_;

  // NYCD-243 自证：唯一活动输出是间接/虚拟显示器时，用 GDI 在窗口顶部盖一条警告。
  // 不走 Dart —— 那种机器上 Flutter 表面压根不呈现，Dart 写的字用户看不到。
  DisplayTopologyBanner display_topology_banner_;
};

#endif  // RUNNER_FLUTTER_WINDOW_H_
