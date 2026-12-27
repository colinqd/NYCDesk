#include "flutter_window.h"

#include <optional>
#include <string>

#include <flutter_plugin_registrar.h>
#include <shellapi.h>

#include "cursor_clip_bridge.h"
#include "desktop_multi_window/desktop_multi_window_plugin.h"
#include "flutter/generated_plugin_registrant.h"
#include "window_manager/window_manager_plugin.h"
#include "ime_bridge.h"
#include "native_texture_bridge.h"
#include "nycdesk/platform/display_topology_win.hpp"
#include "render_health_probe.h"
#include "runner_log.h"

namespace {

// 首帧自证的时间点。引擎的「首帧回调」只说明栅格化完成，DWM 真正把内容合成上屏还要一点
// 时间；1.5 秒是本机实测的余量（回调后立刻截图仍可能读到白屏，会把正常机器误判成空白）。
constexpr UINT_PTR kRenderHealthTimerId = 0x4E43;
constexpr UINT kFirstFrameSettleMs = 1500;
constexpr UINT kReinitSettleMs = 1200;
// 被别的窗口盖住时重试的间隔：置顶一般几百毫秒就够，太短会在同一帧上反复空转。
constexpr UINT kOccludedRetryMs = 800;
// 阶梯只有四步；这一层额外防止「判据来回抖动」导致的无尽重试。
constexpr int kMaxHealthAttempts = 4;

// GPU 设备丢失看门狗（NYCD-426）：2 秒一拍足够在用户察觉前恢复，又不会让空闲进程频繁唤醒。
constexpr UINT_PTR kGpuWatchdogTimerId = 0x4E44;
constexpr UINT kGpuWatchdogIntervalMs = 2000;

// 本进程是不是「被降级重启拉起来的那个」。降级重启会把同一个命令行再跑一遍，靠这个环境
// 变量区分两代进程，否则软件渲染那一级会一直重启下去。
bool IsRelaunchedProcess() {
  wchar_t value[8] = {};
  const DWORD len = ::GetEnvironmentVariableW(L"NYCDESK_RELAUNCH", value, ARRAYSIZE(value));
  return len == 1 && value[0] == L'1';
}

// 本进程是不是「刚因 GPU 设备丢失重启过」的那个：防重启风暴的闸门，健康跑够
// kGpuRelaunchGuardClearMs 后清掉（见 nycdesk/common/gpu_loss.hpp）。
bool IsGpuRelaunchProcess() {
  wchar_t value[8] = {};
  const DWORD len = ::GetEnvironmentVariableW(L"NYCDESK_GPU_RELAUNCH", value, ARRAYSIZE(value));
  return len == 1 && value[0] == L'1';
}

// 降级重启前删掉旧进程的托盘图标：ExitProcess 不拆引擎，tray_manager 挂在主窗口上的
// WM_DESTROY 清理不会跑，Explorer 里会留下一个直到鼠标划过才消失的残影。
// tray_manager 0.5.3 的图标挂在主窗口（GetAncestor(view, GA_ROOT)）上、uID 固定为 1，
// 与插件 _ApplyIcon 的登记参数一致；这里只做 NIM_DELETE，不碰插件的静态状态。
void RemoveTrayIcon(HWND window) {
  if (window == nullptr) {
    return;
  }
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = window;
  data.uID = 1;
  const BOOL removed = ::Shell_NotifyIconW(NIM_DELETE, &data);
  LogRunnerLine(std::string("renderer_fallback tray_removed=") + (removed ? "1" : "0"));
}

}  // namespace

FlutterWindow::FlutterWindow(const flutter::DartProject& project, bool hidden)
    : project_(project), hidden_(hidden) {}

FlutterWindow::~FlutterWindow() {}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

  // 排障用：NYCDESK_RENDERER=default|reinit_surface|software|gdi 直接从某一级起步。
  // 认不出来的值退回 default（拼错不该让程序起不来）。software 这一级会先重启一次进程
  // （见下面那段），所以用户看到的是「闪一下再起来」，不是原地换引擎。
  wchar_t renderer_value[32] = {};
  const DWORD renderer_len =
      ::GetEnvironmentVariableW(L"NYCDESK_RENDERER", renderer_value, ARRAYSIZE(renderer_value));
  if (renderer_len > 0 && renderer_len < ARRAYSIZE(renderer_value)) {
    std::string narrow;
    narrow.reserve(renderer_len);
    for (DWORD i = 0; i < renderer_len; ++i) {
      narrow.push_back(static_cast<char>(renderer_value[i] & 0x7f));
    }
    renderer_stage_ = nycdesk::RendererStageFromValue(narrow);
    LogRunnerLine("render_stage_override requested=" + narrow +
                  " stage=" + nycdesk::RendererStageName(renderer_stage_));
  }
  if (renderer_stage_ == nycdesk::RendererStage::kSoftwareRenderer) {
    // 排障覆盖也走重启：这一级的产品路径就是换进程（见 RequiresProcessRelaunch），覆盖要是
    // 原地设开关，验的就不是用户会走的那条路。被降级拉起来的那个进程才真正设开关，
    // 否则会无限重启。
    if (!IsRelaunchedProcess() && RelaunchWithSoftwareRenderer()) {
      ::ExitProcess(0);
    }
    ApplySoftwareRendererSwitches();
  }

  if (!CreateController()) {
    return false;
  }

  // NYCD-243 / NYCD-255：没有直连输出（间接-only）或一条活动输出都没有时，Flutter 的 EGL
  // 窗口表面经 DWM 不呈现 / 根本没有输出可抓 —— 窗口整块空白，而同机 Chrome/记事本正常，
  // 看起来像我们的 bug。启动时问一次系统，把「环境」与「我们的 bug」分开；提示条必须在这里画
  // （见头文件）。两种拓扑的文案不同，由 common 里那张表决定。
  //
  // 探针放在 GDI 直取那一步**之前**：那条路同样会画窗口，也需要提示条（NYCD-262）。
  display_topology_ = ProbeDisplayTopology();
  if (!hidden_) {
    display_topology_banner_.MaybeShow(GetHandle(), display_topology_);
  }

  if (renderer_stage_ == nycdesk::RendererStage::kGdiFallback) {
    // 用户显式要求 GDI：不赌首帧，直接给能看见的界面。
    ShowGdiFallback(nycdesk::RegionContent::NoData, nycdesk::RegionSample());
    health_check_done_ = true;
    return true;
  }

  // 软件渲染（SwiftShader）不依赖 D3D11，哨兵设备没有意义；其余阶段都跑在 ANGLE/D3D11 上。
  if (renderer_stage_ != nycdesk::RendererStage::kSoftwareRenderer) {
    StartGpuWatchdog();
  }

  // 定时器从这里起，而不是只挂在首帧回调上：**首帧回调不来**本身就是要处理的现场
  // （引擎起不来、呈现路径卡住）。只靠回调的话，那种机器上永远不会自证。
  ScheduleHealthCheck(kFirstFrameSettleMs);
  return true;
}

bool FlutterWindow::CreateController() {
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

  // 文件管理窗口是 desktop_multi_window 起的第二个引擎：它跑的是同一个 main()，
  // 但**方法通道不跨引擎共享**，子窗口里要用的插件得在这里逐个注册。
  //
  // 这里**只注册 window_manager**，不调 RegisterPlugins（整份生成清单）：
  // 生成清单第一项就是 DesktopMultiWindowPluginRegisterWithRegistrar，而它在子引擎里
  // 会再造一个 flutter_multi_window_channel 并用 AttachFlutterMainWindow 去抢 id 0 ——
  // 主窗口已经占了 0，函数直接 return，那个多余的 channel 随之析构，析构里
  // SetMethodCallHandler(nullptr) 把**子引擎自己那条**同名通道的处理器清掉。
  // 结果：子窗口点什么都不通，DesktopMultiWindow.invokeMethod 报
  // MissingPluginException（2026-12-15 本机实测，探针原文见报告）。
  //
  // 子窗口只需要 window_manager（几何/标题/关窗/焦点）；被控端的读写走 Dart 侧的
  // 方法通道，由插件在 OnCreate 里自己建好的那条通道负责，不需要再注册一次。
  DesktopMultiWindowSetWindowCreatedCallback([](void *controller) {
    auto *flutter_view_controller =
        reinterpret_cast<flutter::FlutterViewController *>(controller);
    if (flutter_view_controller == nullptr) {
      return;
    }
    WindowManagerPluginRegisterWithRegistrar(
        flutter_view_controller->engine()->GetRegistrarForPlugin("WindowManagerPlugin"));
  });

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

void FlutterWindow::TeardownController() {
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
}

void FlutterWindow::OnDestroy() {
  ::KillTimer(GetHandle(), kGpuWatchdogTimerId);
  gpu_watchdog_.Stop();
  gpu_loss_state_.reset();
  TeardownController();
  Win32Window::OnDestroy();
}

void FlutterWindow::StartGpuWatchdog() {
  gpu_loss_state_ = std::make_unique<nycdesk::GpuLossWatchdogState>(IsGpuRelaunchProcess());
  if (!gpu_watchdog_.Start()) {
    return;
  }
  ::SetTimer(GetHandle(), kGpuWatchdogTimerId, kGpuWatchdogIntervalMs, nullptr);
  LogRunnerLine("gpu_watchdog armed interval_ms=" + std::to_string(kGpuWatchdogIntervalMs) +
                " relaunch_guard=" + (gpu_loss_state_->relaunch_guard_set() ? "1" : "0"));
}

void FlutterWindow::OnGpuWatchdogTimer() {
  if (gpu_loss_state_ == nullptr) {
    return;
  }
  const long reason = gpu_watchdog_.Poll();
  const nycdesk::GpuLossAction action =
      gpu_loss_state_->OnPoll(reason, static_cast<std::uint64_t>(::GetTickCount64()));
  if (action == nycdesk::GpuLossAction::kNone) {
    return;
  }
  if (action == nycdesk::GpuLossAction::kClearGuard) {
    ::SetEnvironmentVariableW(L"NYCDESK_GPU_RELAUNCH", nullptr);
    LogRunnerLine("gpu_watchdog guard_cleared healthy_ms=" +
                  std::to_string(nycdesk::kGpuRelaunchGuardClearMs));
    return;
  }
  LogRunnerLine(nycdesk::FormatGpuLossLog(reason, action));
  ::KillTimer(GetHandle(), kGpuWatchdogTimerId);
  gpu_watchdog_.Stop();
  if (action == nycdesk::GpuLossAction::kRelaunchSoftware) {
    if (RelaunchWithSoftwareRenderer()) {
      RemoveTrayIcon(GetHandle());
      ::ExitProcess(0);
    }
    LogRunnerLine("gpu_watchdog relaunch_failed stage=software");
  } else {
    if (RelaunchAfterGpuLoss()) {
      RemoveTrayIcon(GetHandle());
      ::ExitProcess(0);
    }
    LogRunnerLine("gpu_watchdog relaunch_failed stage=default");
  }
  ShowGdiFallback(nycdesk::RegionContent::NoData, nycdesk::RegionSample());
  health_check_done_ = true;
}

bool FlutterWindow::RelaunchAfterGpuLoss() {
  // 新进程要知道自己是被设备丢失拉起来的：再丢就升级到软件渲染，避免无限重启。
  ::SetEnvironmentVariableW(L"NYCDESK_GPU_RELAUNCH", L"1");
  // 单实例锁还在旧进程手上，新进程要等它退完（main.dart 的 kRelaunchLockWaitMs）。
  ::SetEnvironmentVariableW(L"NYCDESK_RELAUNCH", L"1");
  std::wstring command_line = ::GetCommandLineW();
  STARTUPINFOW startup_info{};
  startup_info.cb = sizeof(startup_info);
  PROCESS_INFORMATION process_info{};
  const BOOL started = ::CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, nullptr, &startup_info, &process_info);
  if (!started) {
    LogRunnerLine("gpu_watchdog relaunch_failed error=" + std::to_string(::GetLastError()));
    return false;
  }
  ::CloseHandle(process_info.hThread);
  ::CloseHandle(process_info.hProcess);
  LogRunnerLine("gpu_watchdog relaunch stage=default pid=" +
                std::to_string(process_info.dwProcessId));
  return true;
}

void FlutterWindow::ScheduleHealthCheck(UINT delay_ms) {
  if (health_check_done_ || hidden_) {
    return;
  }
  ::SetTimer(GetHandle(), kRenderHealthTimerId, delay_ms, nullptr);
}

void FlutterWindow::OnHealthTimer() {
  ::KillTimer(GetHandle(), kRenderHealthTimerId);
  if (health_check_done_ || flutter_controller_ == nullptr) {
    return;
  }
  ++health_attempts_;

  // 屏幕腿必须先真的看到这块窗口：被别的窗口挡住时读到的是别人的像素（实测踩过）。
  nycdesk::platform::WindowRaiseGuard raise(GetHandle());
  const nycdesk::platform::WindowHealthSample screen =
      nycdesk::platform::SampleWindowHealth(GetHandle(), nycdesk::platform::HealthCaptureLeg::kScreen);
  const nycdesk::platform::WindowHealthSample printwindow =
      nycdesk::platform::SampleWindowHealth(GetHandle(), nycdesk::platform::HealthCaptureLeg::kPrintWindow);

  if (!screen.exposed) {
    // 这一轮不算证据：抓到的是压在我们上面的那个窗口的像素。
    if (nycdesk::ShouldSkipHealthRound(screen.exposed, occlusion_skips_)) {
      ++occlusion_skips_;
      LogRunnerLine("render_health skipped reason=window_not_exposed skips=" + std::to_string(occlusion_skips_));
      ScheduleHealthCheck(kOccludedRetryMs);
      return;
    }
    LogRunnerLine("render_health leg=screen not_exposed give_up=1 skips=" + std::to_string(occlusion_skips_));
  }

  const nycdesk::RegionContent screen_verdict = nycdesk::JudgeWindowFrame(screen.sample);
  const nycdesk::RegionContent printwindow_verdict = nycdesk::JudgeWindowFrame(printwindow.sample);
  // 腿间否决：任一腿强判 Blank 就按 Blank 降级（NYCD-435）。屏幕腿的 Content 不再能
  // 单方面推翻 PrintWindow 腿的 Blank —— 白屏+边线的假阳性正是这样漏掉降级的。
  const nycdesk::RegionContent verdict =
      nycdesk::CombineRenderHealthVerdicts(screen_verdict, printwindow_verdict);
  LogRunnerLine(nycdesk::FormatRenderHealthLog(renderer_stage_, screen_verdict, screen.sample));
  LogRunnerLine(
      nycdesk::FormatRenderHealthLegLog("printwindow", renderer_stage_, printwindow_verdict, printwindow.sample));
  LogRunnerLine(
      nycdesk::FormatRenderHealthConsensusLog(renderer_stage_, verdict, screen_verdict, printwindow_verdict));
  if (!screen.captured) {
    LogRunnerLine("render_health_leg leg=screen capture_failed error=" + std::to_string(screen.error));
  }

  last_sample_ = screen.sample;
  last_verdict_ = verdict;

  if (verdict == nycdesk::RegionContent::Content || health_attempts_ > kMaxHealthAttempts) {
    if (renderer_stage_ != nycdesk::RendererStage::kDefault) {
      LogRunnerLine("render_health recovered stage=" + std::string(nycdesk::RendererStageName(renderer_stage_)));
    }
    health_check_done_ = true;
    if (render_fallback_panel_.visible()) {
      render_fallback_panel_.Hide();
    }
    return;
  }

  const nycdesk::RendererStage next = nycdesk::NextRendererStage(renderer_stage_, verdict);
  if (next == renderer_stage_) {
    // 已经在最后一级：用户看得到 GDI 界面，自证到此为止。
    health_check_done_ = true;
    return;
  }

  LogRunnerLine(nycdesk::FormatRendererFallbackLog(renderer_stage_, next, verdict, screen.sample));
  renderer_stage_ = next;
  switch (next) {
    case nycdesk::RendererStage::kReinitSurface:
      // 只重建表面、不改引擎设置：代价最小，先试它。
      RecreateRenderSurface();
      ScheduleHealthCheck(kReinitSettleMs);
      break;
    case nycdesk::RendererStage::kSoftwareRenderer:
      // 软件渲染开关在引擎创建那一刻就被读走，所以这一级必须换引擎；而换引擎只能换进程
      // （见 RequiresProcessRelaunch 的注释：同进程换引擎会让托盘通道消失、main() 跑两遍）。
      if (nycdesk::RequiresProcessRelaunch(next) && RelaunchWithSoftwareRenderer()) {
        // 旧进程的引擎不能在这里拆：Dart 还在跑，`main()` 返回后拆引擎会在
        // flutter_windows.dll 里 0xc0000005（2026-12-23 实测 3 次降级里 2 次崩）。
        // 降级是「换一个进程」，旧进程没有需要善后的状态——单实例锁、宿主都随进程消失；
        // 托盘图标不随进程消失（Explorer 要等鼠标划过才清），所以退出前显式删掉。
        RemoveTrayIcon(GetHandle());
        ::ExitProcess(0);
      }
      LogRunnerLine("renderer_fallback relaunch_failed stage=software");
      ShowGdiFallback(verdict, screen.sample);
      health_check_done_ = true;
      break;
    case nycdesk::RendererStage::kGdiFallback:
      ShowGdiFallback(verdict, screen.sample);
      health_check_done_ = true;
      break;
    case nycdesk::RendererStage::kDefault:
      health_check_done_ = true;
      break;
  }
}

void FlutterWindow::RecreateRenderSurface() {
  if (GetHandle() == nullptr) {
    return;
  }
  RECT client = GetClientArea();
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  if (width <= 0 || height <= 0) {
    return;
  }
  // FlutterWindowsView 只在尺寸**变了**的时候销毁并重建 EGL 表面/交换链
  // （ResizeRenderSurface 的第一句就是「尺寸相同直接返回」）。所以这里必须先改一个像素
  // 再改回来：一次改回不去的 1px 会把后面所有截图都算偏一列。
  ::SetWindowPos(GetHandle(), nullptr, 0, 0, width + 1, height + 1,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  ::Sleep(150);
  ::SetWindowPos(GetHandle(), nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  LogRunnerLine("render_health surface_recreated size=" + std::to_string(width) + "x" + std::to_string(height));
}

void FlutterWindow::ApplySoftwareRendererSwitches() {
  // Windows 嵌入层选合成器**不看开关**：egl::Manager::Create() 成功就用 OpenGL 合成器
  // （flutter_windows_engine.cc 的 `egl_manager_ ? CompositorOpenGL : CompositorSoftware`）。
  // 所以这里做的两件事是分开的：
  //   1) 重开一个引擎（新的 EGL display/device/context + 新的视图窗口），把「设备/表面建在
  //      错的时刻」这一类故障清掉 —— 这一半在任何构建里都有效；
  //   2) 带上 enable-software-rendering（只有非 release 构建读 FLUTTER_ENGINE_SWITCHES，
  //      engine_switches.cc 里是 #ifndef FLUTTER_RELEASE）—— 这一半在正式包里是 no-op。
  //   3) 让 ANGLE 走 SwiftShader（Vulkan 软件光栅）：D3D11 后端在部分机器上建不出设备或
  //      呈现不出画面（实测窗口纯白、ANGLE 报 "Could not create D3D11 device" /
  //      "No available renderers"），而 release 构建读不到第 2 条那两个开关，所以软件这一级
  //      以前只是重开一次引擎、照样白屏，最后落到 GDI 面板。SwiftShader 不依赖 D3D11，
  //      实测能把界面画出来；只在已经降级到这一级时才设，正常机器走不到这里。
  //      代价：SwiftShader 导入不了 D3D11 共享句柄的视频纹理（画面区是黑的），但界面可用，
  //      比整块 GDI 面板强。
  // 三件事都做完仍然以像素复验为准，所以「开关没生效」不会变成假绿。
  ::SetEnvironmentVariableW(L"FLUTTER_ENGINE_SWITCHES", L"1");
  ::SetEnvironmentVariableW(L"FLUTTER_ENGINE_SWITCH_1", L"enable-software-rendering");
  ::SetEnvironmentVariableW(L"ANGLE_DEFAULT_PLATFORM", L"swiftshader");
  LogRunnerLine("renderer_fallback backend_switch=software_rendering env_applied=1 angle=swiftshader");
}

/// 降级到软件渲染：**重启进程**，不在同一个进程里换引擎。
///
/// 为什么不能同进程换：软件渲染开关在引擎创建那一刻就被读走，所以必须换引擎；而换引擎会
/// 留下两个半死的世界 —— 旧引擎的 Dart 还在跑、它的插件通道已经跟着引擎没了（`tray_manager`
/// 0.5.3 还有进程级静态开关，新引擎根本注册不上托盘通道，现场就是
/// `tray 装图标失败：MissingPluginException`），新引擎的 `main()` 又跑一遍（第二个宿主、
/// 第二份 DLL）。重启进程让静态状态、单实例锁、宿主都回到「一次启动一份」。
///
/// 返回 true 表示新进程已经起来了，调用方必须立刻 `ExitProcess`——旧进程的引擎不拆。
bool FlutterWindow::RelaunchWithSoftwareRenderer() {
  ::SetEnvironmentVariableW(L"NYCDESK_RENDERER", L"software");
  // 新进程要知道自己是「被降级拉起来的」：旧进程可能还没退完，单实例锁还在它手上，
  // 立刻判「已有实例」会让降级变成「程序自己消失」。
  ::SetEnvironmentVariableW(L"NYCDESK_RELAUNCH", L"1");
  std::wstring command_line = ::GetCommandLineW();
  STARTUPINFOW startup_info{};
  startup_info.cb = sizeof(startup_info);
  PROCESS_INFORMATION process_info{};
  // bInheritHandles=TRUE：父进程的 stdout/stderr 被重定向时（排障脚本、CI 抓日志），
  // 降级拉起来的新进程要接着写同一份日志 —— 否则降级之后的诊断行全部丢失。
  const BOOL started = ::CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, nullptr, &startup_info, &process_info);
  if (!started) {
    LogRunnerLine("renderer_fallback relaunch_failed error=" + std::to_string(::GetLastError()));
    return false;
  }
  ::CloseHandle(process_info.hThread);
  ::CloseHandle(process_info.hProcess);
  LogRunnerLine("renderer_fallback relaunch stage=software pid=" +
                std::to_string(process_info.dwProcessId));
  return true;
}

std::wstring FlutterWindow::FallbackPanelText(nycdesk::RegionContent verdict,
                                              const nycdesk::RegionSample& sample) const {
  const nycdesk::platform::DisplayTopologyProbe& topology = display_topology_;
  std::wstring text =
      L"本程序的界面渲染内容未能呈现\r\n\r\n"
      L"已自动尝试：重建渲染表面 → 重启程序（软件渲染）→ GDI 兜底，仍未读到任何像素内容。\r\n"
      L"别的窗口（浏览器、记事本）正常时也会出现这种情况，所以这不是「程序没启动」。\r\n\r\n";
  text += L"判定：窗口像素 ";
  text += verdict == nycdesk::RegionContent::Content ? L"Content" : L"Blank";
  if (sample.measured) {
    text += L"（平均亮度 " + std::to_wstring(static_cast<int>(sample.mean + 0.5)) + L"，标准差 " +
            std::to_wstring(static_cast<int>(sample.stddev + 0.5)) + L"）";
  }
  text += L"\r\n";
  if (topology.measured) {
    text += L"显示拓扑：活动输出 " + std::to_wstring(topology.topology.active) + L" 路，其中间接 " +
            std::to_wstring(topology.topology.indirect) + L" 路、直连 " +
            std::to_wstring(topology.topology.direct) + L" 路\r\n";
  } else {
    text += L"显示拓扑：枚举失败（无桌面会话或驱动未就绪）\r\n";
  }
  text += L"渲染阶段：default → reinit_surface → software → gdi\r\n\r\n"
          L"这块界面由 GDI 绘制，不经过 Flutter/ANGLE，所以在任何显示拓扑下都能显示。\r\n"
          L"请把上面几行发给技术支持；环境恢复（例如接入物理显示器或重新连接远程桌面）后，\r\n"
          L"点下面的「重新检测渲染」会让程序重新走一遍自证，能出画就自动收回这块面板。";
  return text;
}

void FlutterWindow::ShowGdiFallback(nycdesk::RegionContent verdict, const nycdesk::RegionSample& sample) {
  HWND content = flutter_controller_ && flutter_controller_->view() ? flutter_controller_->view()->GetNativeWindow()
                                                                   : nullptr;
  render_fallback_panel_.Show(GetHandle(), content, FallbackPanelText(verdict, sample));
  LogRunnerLine("renderer_fallback panel=gdi visible=" + std::string(render_fallback_panel_.visible() ? "1" : "0"));
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  // 顶部提示条与 GDI 兜底面板都是父窗口的子窗口、不是 Flutter 的：它们的
  // WM_CTLCOLORSTATIC 必须在这里回，交给引擎只会落空（引擎只认识 FlutterView 那个 HWND 的子树）。
  if (message == WM_CTLCOLORSTATIC) {
    HDC dc = reinterpret_cast<HDC>(wparam);
    HWND control = reinterpret_cast<HWND>(lparam);
    if (HBRUSH brush = render_fallback_panel_.OnCtlColor(dc, control)) {
      return reinterpret_cast<LRESULT>(brush);
    }
    if (HBRUSH brush = display_topology_banner_.OnCtlColor(dc, control)) {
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
      // 换渲染后端时引擎可能正在被拆掉：这里必须能空过。
      if (flutter_controller_) {
        flutter_controller_->engine()->ReloadSystemFonts();
      }
      break;
    case WM_TIMER:
      if (wparam == kRenderHealthTimerId) {
        OnHealthTimer();
        return 0;
      }
      if (wparam == kGpuWatchdogTimerId) {
        OnGpuWatchdogTimer();
        return 0;
      }
      break;
    case WM_COMMAND:
      if (render_fallback_panel_.OnCommand(wparam) == RenderFallbackPanel::Command::kRetry) {
        // 用户重试：从默认一级重新走自证（阶梯的状态归零，避免「降过一次就永远降着」）。
        LogRunnerLine("render_health retry_requested");
        render_fallback_panel_.Hide();
        renderer_stage_ = nycdesk::RendererStage::kDefault;
        health_attempts_ = 0;
        health_check_done_ = false;
        ScheduleHealthCheck(kFirstFrameSettleMs);
        return 0;
      }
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
      render_fallback_panel_.Reposition();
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
