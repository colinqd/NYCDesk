#ifndef RUNNER_FLUTTER_WINDOW_H_
#define RUNNER_FLUTTER_WINDOW_H_

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>

#include <memory>
#include <string>

#include "display_topology_probe.h"
#include "gpu_watchdog.h"
#include "nycdesk/common/gpu_loss.hpp"
#include "nycdesk/common/render_fallback.hpp"
#include "render_fallback_panel.h"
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
  // 建引擎 + 视图 + 三条桥，并挂上首帧回调。重建引擎时复用这一份（NYCD-262）。
  bool CreateController();
  // 拆桥与引擎。OnDestroy 与「换渲染后端」共用，顺序不能变（桥先于引擎）。
  void TeardownController();

  // 首帧自证：定时器到点后按窗口像素判一次「用户到底看到内容没有」。
  void ScheduleHealthCheck(UINT delay_ms);
  void OnHealthTimer();
  void ShowGdiFallback(nycdesk::RegionContent verdict, const nycdesk::RegionSample& sample);
  void RecreateRenderSurface();
  void ApplySoftwareRendererSwitches();
  // 降级到软件渲染：重启进程（不在同进程里换引擎，理由见 .cpp）。
  bool RelaunchWithSoftwareRenderer();
  // GPU 设备丢失看门狗（NYCD-426）：哨兵 D3D11 设备 + 定时 GetDeviceRemovedReason。
  void StartGpuWatchdog();
  void OnGpuWatchdogTimer();
  bool RelaunchAfterGpuLoss();
  std::wstring FallbackPanelText(nycdesk::RegionContent verdict, const nycdesk::RegionSample& sample) const;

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

  // 启动时测一次就存下来：GDI 兜底面板要把它写进正文，再枚举一遍只会多一条重复日志
  // （而且那一刻的拓扑可能已经和启动时不同，面板里的数字会和日志对不上）。
  nycdesk::platform::DisplayTopologyProbe display_topology_;

  // NYCD-262 首帧自证与降级阶梯（判据在 native/common/render_fallback.hpp）。
  // 阶梯本身只有四步，attempts 额外兜一层：任何意外都不许变成「一直重试」。
  nycdesk::RendererStage renderer_stage_ = nycdesk::RendererStage::kDefault;
  bool health_check_done_ = false;
  int health_attempts_ = 0;
  // 屏幕腿被遮挡的跳过次数（见 ShouldSkipHealthRound）：遮挡不是证据，但也不能永久卡住自证。
  int occlusion_skips_ = 0;
  RenderFallbackPanel render_fallback_panel_;
  nycdesk::RegionSample last_sample_;
  nycdesk::RegionContent last_verdict_ = nycdesk::RegionContent::NoData;

  // NYCD-426 GPU 设备丢失看门狗：哨兵设备与状态机（判据在 native/common/gpu_loss.hpp）。
  GpuWatchdog gpu_watchdog_;
  std::unique_ptr<nycdesk::GpuLossWatchdogState> gpu_loss_state_;
};

#endif  // RUNNER_FLUTTER_WINDOW_H_
