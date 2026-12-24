// 会话内锁屏助手：唯一能看见并操作 Winlogon 安全桌面的进程。
//
// 它由 SYSTEM 服务用 CreateProcessAsUser 投放进交互会话，落地在 winsta0\default，
// 然后自己 OpenInputDesktop 跟到**当前输入桌面**（锁屏壁纸态是 Default、口令框态是
// Winlogon —— 由系统决定，本进程不假设；NYCD-321 的 share=lost 就是假设成 Winlogon
// 之后桌面名一变就退出）。采集走 GDI
// BitBlt（DXGI 的复制会话绑定在创建时的桌面上，切不到安全桌面），输入走 SendInput
// （SendInput 作用在**调用线程**的桌面上，所以采集与注入必须同一条线程）。
//
// 三条不许越过的线：
//   1. **只有锁屏时才注入**：每一批输入之前都复核会话锁状态（session_lock_win.cpp 那一份）。
//      UAC 的安全桌面也叫 Winlogon，但它出现时会话不是锁定态，这一条把它挡在外面。
//   2. **宿主消失就退出**：共享段里有宿主心跳；超过 5s 没更新就收工，绝不留一个在锁屏
//      桌面上持续 BitBlt 的 SYSTEM 进程。
//   3. **不打印任何输入内容**：日志只有桌面名、尺寸、错误码与计数。

#include "win_detail.hpp"
#include "lock_helper_internal.hpp"

#include "nycdesk/unlock/desktop_dup.hpp"
#include "nycdesk/unlock/frame_stats.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/inject_slot_win.hpp"
#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/secure_capture.hpp"
#include "nycdesk/unlock/secure_window_win.hpp"

#include <windows.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace nycdesk {
namespace unlock {
using namespace lock_helper_detail;

int RunLockScreenHelper(const LockScreenHelperOptions& options) {
  if (options.session_id < 0) {
    LogHelper(options.session_id, "缺少 --session");
    return 4;
  }
  Share share;
  std::string detail;
  if (!OpenShare(options, &share, &detail)) {
    LogHelper(options.session_id, detail);
    CloseShare(&share);
    return 4;
  }
  // 尺寸先定下来：服务建段时按 max(width,1080p) 预留，实际采集按源矩形等比缩。
  std::uint32_t capture_w = 0;
  std::uint32_t capture_h = 0;
  if (!IsOk(ComputeLockScreenCaptureSize(options.target.width, options.target.height,
                                         share.max_width, share.max_height, &capture_w,
                                         &capture_h))) {
    LogHelper(options.session_id, "采集尺寸计算失败");
    CloseShare(&share);
    return 4;
  }
  FillHeader(&share, options.target, capture_w, capture_h);

  // 线程级 DPI：不设的话，150% 缩放下 GetDC(NULL) 给的是逻辑桌面，BitBlt 只取左上角一块。
  (void)::SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  BITMAPINFO bitmap{};
  bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bitmap.bmiHeader.biWidth = static_cast<LONG>(capture_w);
  bitmap.bmiHeader.biHeight = -static_cast<LONG>(capture_h);  // top-down：与共享段行序一致
  bitmap.bmiHeader.biPlanes = 1;
  bitmap.bmiHeader.biBitCount = 32;
  bitmap.bmiHeader.biCompression = BI_RGB;
  void* dib_pixels = nullptr;
  HDC memory_dc = ::CreateCompatibleDC(nullptr);
  HBITMAP dib = ::CreateDIBSection(memory_dc, &bitmap, DIB_RGB_COLORS, &dib_pixels, nullptr, 0);
  if (memory_dc == nullptr || dib == nullptr || dib_pixels == nullptr) {
    LogHelper(options.session_id, "CreateDIBSection 失败");
    if (dib != nullptr) ::DeleteObject(dib);
    if (memory_dc != nullptr) ::DeleteDC(memory_dc);
    CloseShare(&share);
    return 4;
  }
  HGDIOBJ previous = ::SelectObject(memory_dc, dib);
  ::SetStretchBltMode(memory_dc, HALFTONE);
  ::SetBrushOrgEx(memory_dc, 0, 0, nullptr);

  HDESK desktop = nullptr;
  HDC screen_dc = nullptr;
  // 当前绑定的输入桌面名：名字变了就跟着换（见循环里的「桌面跟随」）。
  std::string bound_desktop;

  // 安全桌面的取画面：DDA 优先（SYSTEM 下能采安全桌面），PrintWindow 兜底，GDI 只留解锁态。
  DesktopDuplicator duplicator;
  std::string duplicator_detail;
  // DDA 的帧是**整屏原生尺寸**，而目标帧可能被缩放过：先落到这块缓冲，再 StretchDIBits 到
  // 目标 DIB。直接按目标尺寸拷会变成「左上角裁剪」而不是缩放。
  std::vector<std::uint32_t> dup_buffer;
  std::uint32_t dup_width = 0;
  std::uint32_t dup_height = 0;
  // 初始化失败不要每拍重试：D3D11 设备创建是毫秒级的，33ms 一拍重试等于把采集循环拖垮。
  ULONGLONG last_dup_init_ms = 0;

  InjectorSlot input_slot;
  std::uint32_t skipped_inputs = 0;
  ULONGLONG last_lock_check = 0;
  bool locked = false;
  bool lock_known = false;
  bool announced_ready = false;
  bool first_frame_logged = false;
  bool logonui_children_logged = false;
  bool curtain_revealed = false;
  // 幕布掀开之后要再点一次才能到密码框那一屏；这一拍只置位，下一拍（桌面跟随已经
  // 把线程绑到新的输入桌面）才真正点。见 AdvanceToPasswordScreen 的调用点。
  bool advance_pending = false;
  std::uint32_t advance_attempts = 0;
  std::uint32_t black_frames = 0;
  ULONGLONG last_publish_ms = 0;
  ULONGLONG advance_retry_at_ms = 0;
  // 锁屏界面的「保持」状态：上次抑制空闲的时刻、次数、以及密码框那一屏的亮度基线。
  ULONGLONG last_keepalive_ms = 0;
  std::uint32_t keepalive_ticks = 0;
  double password_luma = 0.0;
  bool exited_unlocked = false;
  const ULONGLONG started_ms = ::GetTickCount64();

  // 助手心跳必须独立于主循环：主循环里有阻塞操作（推进前等界面重绘、BitBlt/PrintWindow、
  // 日志落盘），而宿主判「助手没了」只看心跳年龄（kLockHelperAliveWindowMs = 1500ms）。
  // 2026-12-23 现场：Default 上推进阻塞 2.6s → 心跳停摆 → 宿主判 helper_stale → 每 ~30s
  // 断一次共享。心跳的语义是「助手进程还活着」，不是「主循环这一拍没卡住」。
  HANDLE heartbeat_stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::thread heartbeat_thread;
  if (heartbeat_stop != nullptr) {
    heartbeat_thread = std::thread([&share, heartbeat_stop]() {
      do {
        share.header->helper_heartbeat_ms = ::GetTickCount64();
      } while (::WaitForSingleObject(heartbeat_stop,
                                     static_cast<DWORD>(kLockHelperHeartbeatIntervalMs)) ==
               WAIT_TIMEOUT);
    });
  }
  while (true) {
    const HANDLE wait_handles[2] = {share.stop_event, share.input_event};
    const DWORD waited = ::WaitForMultipleObjects(2, wait_handles, FALSE, kFrameIntervalMs);
    if (waited == WAIT_OBJECT_0) {
      // 这条出口以前是**静默**的：宿主 `share=lost` 之后调 Stop()，助手悄悄退出，
      // 日志里只剩「已切到输入桌面」一行 —— 于是「助手为什么退」和「宿主为什么丢帧」
      // 分不开（2026-12-21 现场）。落一行，下次能直接对上时间。
      LogHelper(options.session_id, "宿主要求停止，退出");
      break;
    }
    if (waited == WAIT_FAILED) {
      LogHelper(options.session_id, "等待事件失败");
      break;
    }
    const ULONGLONG now = ::GetTickCount64();
    // 每拍写一次助手心跳：宿主判「助手没了」之前会先看它是否还在跳（见 DecideHelperLiveness）。
    share.header->helper_heartbeat_ms = now;
    if (!announced_ready && now - started_ms > kBindTimeoutMs) {
      // 6 秒内既没看到 Winlogon 也没确认锁定：宿主已经不该等这条通道了。
      // 不置 ready 直接退出，服务会把它报成「助手没有就绪」，宿主保持「锁定+拒绝输入」。
      LogHelper(options.session_id, "等待锁屏态超时（会话未锁定或输入桌面读不到），退出");
      break;
    }
    if (share.header->host_alive == 0 ||
        now - share.header->heartbeat_ms > kLockHeartbeatTimeoutMs) {
      LogHelper(options.session_id, "宿主心跳消失，退出");
      break;
    }

    // 桌面跟随（NYCD-321 第 2 项）：采集的必须是**当前输入桌面**，而不是"名叫 Winlogon 的桌面"。
    //
    // 现场（2026-12-21）：`lock_screen share=on` 之后 24–29ms 就 `share=lost reason=IoError`，
    // 两次复现。原因是本循环原先要求桌面名恒等于 Winlogon：锁屏那一刻输入桌面短暂是
    // Winlogon（助手据此置 ready、宿主据此报 share=on），几十毫秒后系统把输入桌面切回
    // Default（壁纸态，LockApp 画在上面），下一拍读到 Default 就 `break` —— 助手退出、
    // `capture_alive=0`、宿主 Acquire 拿到 IoError。手机端于是停在最后一帧（整屏黑）。
    //
    // 判据改成「会话锁着 + 采集当前输入桌面」：桌面名变了就跟着换（SetThreadDesktop），
    // 只有**会话解锁**或**宿主消失**才退出。锁屏界面在哪个桌面由系统决定，不由本进程假设。
    // 锁状态每 500ms 复核一次：UAC 的安全桌面也叫 Winlogon，但那时会话不是锁定态。
    if (now - last_lock_check >= 500) {
      last_lock_check = now;
      lock_known = IsSessionLocked(options.session_id, &locked, nullptr);
    }
    HDESK candidate = nullptr;
    const std::string desktop_name = InputDesktopName(&candidate);
    const LockDesktopAction action =
        DecideLockDesktop(desktop_name, bound_desktop, lock_known, locked);
    if (action == LockDesktopAction::kExitUnlocked) {
      if (candidate != nullptr) ::CloseDesktop(candidate);
      LogHelper(options.session_id, "会话已解锁，退出");
      exited_unlocked = true;
      break;
    }
    if (action == LockDesktopAction::kWait) {
      if (candidate != nullptr) ::CloseDesktop(candidate);
      continue;  // 这一拍读不到输入桌面（切换中）：下一拍再看
    }
    if (action == LockDesktopAction::kBind) {
      // SetThreadDesktop 在拥有窗口/钩子的线程上会失败；本线程从创建到现在没有任何窗口。
      if (::SetThreadDesktop(candidate)) {
        if (desktop != nullptr) {
          ::CloseDesktop(desktop);  // 换桌面之后旧句柄不再需要
        }
        desktop = candidate;
        bound_desktop = desktop_name;
        if (screen_dc != nullptr) {
          ::ReleaseDC(nullptr, screen_dc);
        }
        screen_dc = ::GetDC(nullptr);
        // 复制会话绑在创建时的桌面上：换桌面必须重建，否则拿到的是旧桌面的帧。
        duplicator.Reset();
        // **绑回 Default 就把「幕布已掀」复位。**
        //
        // 2026-12-22 17:14:20 现场：助手绑回 Default（幕布态，31 秒空闲后系统自己退回去），
        // 但 `curtain_revealed` 还是 true，于是再也没掀过幕布 —— 下一次解锁助手
        // `SwitchDesktop(Winlogon)` 之后整段会话一路纯黑。幕布重新盖上了，标志位必须跟着回去。
        if (!IsSecureDesktopName(desktop_name)) {
          curtain_revealed = false;
        }
        LogHelper(options.session_id, std::string("已切到输入桌面 ") + desktop_name + " " +
                                          std::to_string(capture_w) + "x" +
                                          std::to_string(capture_h));
      } else {
        ::CloseDesktop(candidate);
        continue;
      }
    } else {
      ::CloseDesktop(candidate);
    }
    if (!lock_known || !locked) {
      continue;
    }
    // 掀幕布必须在**幕布所在的那个桌面**上做：2026-12-21 窗口 7g 在 Default 上掀成功
    // （用户确认看到登录界面），7h 挪到 Winlogon 上掀就等于掀了个看不见的桌面 ——
    // 切回 Default 时幕布还在。所以这里只在**非安全桌面**上掀，且只掀一次。
    bool revealed_this_iteration = false;
    if (!curtain_revealed) {
      if (!IsSecureDesktopName(bound_desktop)) {
        curtain_revealed = true;
        std::string reveal_detail;
        const bool revealed = RevealCurtain(&reveal_detail);
        LogHelper(options.session_id, std::string("幕布已掀 ok=") + (revealed ? "1" : "0") +
                                          " desktop=" + bound_desktop + " " + reveal_detail);
        // 推进**不能**在同一拍做：掀幕布那一下会让系统把输入桌面切走，而本线程还绑在
        // 旧桌面上，紧接着的 SendInput 必然失败 —— 2026-12-22 五个窗口里
        // `凭据面推进 ok=0` 五次全中，就是这个形态。放到下一拍，等桌面跟随把线程
        // 绑到新的输入桌面之后再做。
        advance_pending = true;
        advance_attempts = 0;
        advance_retry_at_ms = 0;
        revealed_this_iteration = true;
      } else {
        // 服务在锁屏态重启（2026-12-22 D5 现场：09:21 重启 → 09:22 新助手起来，
        // 再也没打过「幕布已掀」，`.7` 冻在 4 分钟前的旧帧）。
        //
        // 原因不是「没有锁屏事件」—— 这个循环本来就是每拍判一次，不是事件驱动。
        // 真正的原因是**输入桌面已经是安全桌面**：上一轮助手已经把幕布掀开、登录界面
        // 就在眼前，于是 `!IsSecureDesktopName` 永远不成立，`curtain_revealed` 永远是
        // false，后面「推进密码框」与「抑制空闲」两段都不会跑。
        //
        // 所以这里必须把它当成「已掀」：幕布确实已经开了，缺的只是把界面推到密码框那一屏。
        curtain_revealed = true;
        // **跳过掀幕布不等于不用推进。** 真机日志 5/5 成功都有一次
        // `幕布已掀 ok=1 desktop=Default`，3/3 失败都是 `ok=skip` —— 差别就在这一下。
        // 全局 SendInput 在 Winlogon 上没有落点（`foreground=?`），所以直接投递到窗口。
        std::string click_detail;
        const bool clicked = ClickLogonUIWindow(&click_detail);
        LogHelper(options.session_id,
                  std::string("幕布已掀 ok=skip reason=已在登录界面 desktop=") + bound_desktop +
                      " 推进=" + (clicked ? "1" : "0") + " " + click_detail);
        advance_pending = true;
        advance_attempts = 0;
        advance_retry_at_ms = 0;
        revealed_this_iteration = true;
      }
    }
    // 推进到密码框那一屏：等桌面跟随把线程绑到当前输入桌面之后再做（见上面 advance_pending）。
    // **只在安全桌面（Winlogon）上推进**：Default 是幕布态，掀幕布之后系统会自己切到
    // Winlogon；在 Default 上 SendInput 要么点到幕布、要么因为线程桌面已经不是输入桌面
    // 而 err=5（2026-12-23 现场）。等桌面跟随把线程绑到 Winlogon 再推进。
    // **失败要重试**：失败一次就放弃会让界面永远停在壁纸屏 —— 2026-12-22 11:24 现场
    // `ok=0 err=5` 之后再也没有第二次推进，`.7` 冻在壁纸上，而 keepalive 的
    // `re_advance` 又因为亮度基线就是壁纸而永不触发。
    if (advance_pending && !revealed_this_iteration && now >= advance_retry_at_ms &&
        DecideAdvancePasswordScreen(bound_desktop, desktop_name) == AdvanceAction::kAdvance) {
      std::string advance_detail;
      const bool advanced = AdvanceToPasswordScreen(&advance_detail);
      ++advance_attempts;
      LogHelper(options.session_id, std::string("凭据面推进 ok=") + (advanced ? "1" : "0") +
                                        " stage=password desktop=" + bound_desktop +
                                        " attempt=" + std::to_string(advance_attempts) +
                                        (advanced ? std::string()
                                                  : " 推进失败原因=" + advance_detail));
      const ULONGLONG after_advance = ::GetTickCount64();
      if (advanced || advance_attempts >= kAdvanceMaxAttempts) {
        advance_pending = false;
        advance_attempts = 0;
      } else {
        advance_retry_at_ms = after_advance + kAdvanceRetryMs;
      }
      last_keepalive_ms = after_advance;
    }
    if (!announced_ready) {
      // ready 的含义是「已经绑上 Winlogon 且确认会话锁定，可以开始出帧」；
      // 提前置位会让宿主把一条还没有帧的通道当成可用，锁屏画面会一直黑。
      ::SetEvent(share.ready_event);
      announced_ready = true;
    }
    if (screen_dc == nullptr) {
      continue;
    }
    // 先注入再采集：输入事件把等待提前唤醒，这一拍先让按键落到登录框，再花时间 BitBlt。
    //
    // 与自动/手动解锁共用服务那一把跨进程注入槽：解锁助手输入口令期间槽位被占，
    // 这一批画面输入就整批丢掉（不排队、不交错）。这是 NYCD-316/320 人审留下的
    // 唯一一条真实交错路径。
    const bool can_inject = input_slot.TryAcquire();
    DrainInput(&share, can_inject, &skipped_inputs, options.session_id);
    if (can_inject) {
      input_slot.Release();
    }

    // 采集：安全桌面上 GDI 拿不到合成内容（DWM 不合成安全桌面），所以按
    // DDA → PrintWindow → BitBlt 的顺序退让；普通桌面仍走 BitBlt。
    const bool secure_desktop = IsSecureDesktopName(bound_desktop);
    // PrintWindow 的对象必须是 **LogonUI 的登录窗口**：抓「任意整屏窗口」会抓错，
    // 抓错就还是黑的（2026-12-21 窗口 7f 之前的兜底就是这么失效的）。
    const HWND logonui_window = secure_desktop ? FindLogonUIWindow() : nullptr;
    const HWND fullscreen_window =
        secure_desktop ? (logonui_window != nullptr
                              ? logonui_window
                              : FindFullScreenWindow(::GetSystemMetrics(SM_CXSCREEN),
                                                     ::GetSystemMetrics(SM_CYSCREEN)))
                       : nullptr;
    if (secure_desktop && !logonui_children_logged && logonui_window != nullptr) {
      // 只打一次：窗口树是静态的，每拍打会把日志刷爆。
      logonui_children_logged = true;
      for (const std::string& line : DescribeLogonUIChildren(logonui_window, 32)) {
        LogHelper(options.session_id, line);
      }
    }
    if (secure_desktop && !duplicator.ready() && now - last_dup_init_ms >= kDupInitRetryMs) {
      // 初始化失败不致命：这一拍退 PrintWindow，隔一会儿再试（DDA 可能只是还没就绪）。
      last_dup_init_ms = now;
      (void)duplicator.Init(&duplicator_detail);
    }
    const SecureCapturePath path =
        ChooseSecureCapturePath(secure_desktop, duplicator.ready(), fullscreen_window != nullptr);
    bool captured = false;
    SecureCapturePath used = path;
    if (path == SecureCapturePath::kDesktopDup) {
      std::uint32_t frame_w = 0;
      std::uint32_t frame_h = 0;
      // 先按整屏原生尺寸落缓冲（尺寸变了就重建），再缩放到目标帧。
      if (dup_buffer.empty() || dup_width != static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXSCREEN)) ||
          dup_height != static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYSCREEN))) {
        dup_width = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXSCREEN));
        dup_height = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYSCREEN));
        dup_buffer.assign(static_cast<std::size_t>(dup_width) * dup_height, 0);
      }
      const DesktopDuplicator::Acquire acquired = duplicator.AcquireFrame(
          dup_buffer.data(), dup_width, dup_width, dup_height, &frame_w, &frame_h,
          &duplicator_detail);
      if (acquired == DesktopDuplicator::Acquire::kFrame) {
        // 帧尺寸与缓冲不一致时按实际帧尺寸缩放（DDA 的帧就是输出分辨率）。
        BITMAPINFO frame_info{};
        frame_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        frame_info.bmiHeader.biWidth = static_cast<LONG>(dup_width);
        frame_info.bmiHeader.biHeight = -static_cast<LONG>(dup_height);
        frame_info.bmiHeader.biPlanes = 1;
        frame_info.bmiHeader.biBitCount = 32;
        frame_info.bmiHeader.biCompression = BI_RGB;
        const int stretched = ::StretchDIBits(
            memory_dc, 0, 0, static_cast<int>(capture_w), static_cast<int>(capture_h), 0, 0,
            static_cast<int>(dup_width), static_cast<int>(dup_height), dup_buffer.data(),
            &frame_info, DIB_RGB_COLORS, SRCCOPY);
        captured = stretched != static_cast<int>(GDI_ERROR);
      } else if (acquired == DesktopDuplicator::Acquire::kNoFrame) {
        continue;  // 桌面静止：这一拍没有新帧，不是错误
      } else {
        // ACCESS_LOST 是桌面切换的正常信号（MS 文档明列）：重建会话，这一拍退 PrintWindow。
        duplicator.Reset();
        used = fullscreen_window != nullptr ? SecureCapturePath::kPrintWindow
                                           : SecureCapturePath::kBitBlt;
      }
    }
    // PrintWindow 到底试没试、试出来多黑：`used` 在下面会被改写成 kBitBlt，所以
    // `capture_path=bitblt` 同时代表「没有窗口可画」和「画了但太黑被拒」两种完全不同的
    // 现场。2026-12-22 17:15 的 `spread_max=0.000000` 就卡在这个歧义上 —— 分不清
    // 「LogonUI 没渲染」与「PrintWindow 拿不到内容」。-1 表示这一拍没试。
    double printwindow_luma = -1.0;
    if (!captured && used == SecureCapturePath::kPrintWindow && fullscreen_window != nullptr) {
      // PW_RENDERFULLCONTENT：让窗口自己把 DWM 重定向 surface 画进 DC（Win8.1+）。
      constexpr DWORD kRenderFullContent = 0x2;
      if (::PrintWindow(fullscreen_window, memory_dc, kRenderFullContent) != FALSE) {
        printwindow_luma = MeasureFrameLuma(static_cast<const std::uint32_t*>(dib_pixels),
                                            capture_w, capture_h, 4096);
        captured = AcceptCompositedFrame(true, printwindow_luma, kMinCompositedLuma);
      }
    }
    // 安全桌面上 BitBlt 出的是黑图，但**黑图也是图** —— 它是唯一能出帧的那一档
    // （WGC/DDA 在安全桌面上 `DuplicateOutput` 直接失败）。删掉它等于把「采到黑图」
    // 换成「永远等不到帧」，助手会卡在等首帧上（2026-12-22 14:42 现场：推进之后
    // 5 分钟零输出）。所以这一档保留，改的是**判据**：安全桌面上不因全黑重建/退出。
    if (!captured) {
      used = SecureCapturePath::kBitBlt;
      // 源矩形按帧尺寸等比缩放。相等时用 BitBlt（省掉一次重采样）。
      captured = (capture_w == options.target.width && capture_h == options.target.height)
                     ? ::BitBlt(memory_dc, 0, 0, static_cast<int>(capture_w),
                                static_cast<int>(capture_h), screen_dc, options.target.x,
                                options.target.y, SRCCOPY) != FALSE
                     : ::StretchBlt(memory_dc, 0, 0, static_cast<int>(capture_w),
                                    static_cast<int>(capture_h), screen_dc, options.target.x,
                                    options.target.y, static_cast<int>(options.target.width),
                                    static_cast<int>(options.target.height), SRCCOPY) != FALSE;
    }
    if (!captured) {
      continue;
    }
    if (!first_frame_logged) {
      // 第一帧到底是不是黑的，以及**为什么**黑：2026-12-21 两轮现场都只有宿主侧
      // `capture_black verdict=UniformBlack luma_mean=0.0`，分不清「屏幕真的黑（显示器
      // 休眠/锁屏未绘制）」与「取画面的路径不对（安全桌面的 DC 拿不到内容）」。
      // 这里把三件事一次打出来：这一帧自己的亮度、屏幕 DC 的尺寸、桌面上有几个可见窗口。
      first_frame_logged = true;
      const std::uint32_t* pixels = static_cast<const std::uint32_t*>(dib_pixels);
      const double luma = MeasureFrameLuma(pixels, capture_w, capture_h, 4096);
      char line[256];
      std::snprintf(line, sizeof(line),
                    "首帧 capture_path=%s luma=%.1f spread=%.1f printwindow_luma=%.1f "
                    "frame=%ux%u dc=%dx%d screen=%dx%d visible_windows=%d",
                    SecureCapturePathName(used), luma, printwindow_luma,
                    MeasureFrameStats(pixels, capture_w, capture_h).spread, capture_w, capture_h,
                    ::GetDeviceCaps(screen_dc, HORZRES), ::GetDeviceCaps(screen_dc, VERTRES),
                    ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN),
                    CountVisibleWindows());
      LogHelper(options.session_id, line);
    }
    // 光标不在屏幕 DC 里（它由驱动/组合器叠加），需要自己画。位置换算与输入同一套。
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (::GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) != 0 &&
        cursor.hCursor != nullptr) {
      std::int32_t frame_x = 0;
      std::int32_t frame_y = 0;
      const std::int32_t rel_x = cursor.ptScreenPos.x - options.target.x;
      const std::int32_t rel_y = cursor.ptScreenPos.y - options.target.y;
      frame_x = rel_x * static_cast<std::int32_t>(capture_w) /
                static_cast<std::int32_t>(options.target.width);
      frame_y = rel_y * static_cast<std::int32_t>(capture_h) /
                static_cast<std::int32_t>(options.target.height);
      ::DrawIconEx(memory_dc, frame_x, frame_y, cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    }
    // 锁屏界面的「保持」：Windows 在无输入约 4 分钟后退回壁纸 + 时钟那一屏
    // （2026-12-22 真机 v1→v2→v3→v4）。每 60 秒发一次**相对移动 0 位移**重置空闲计时器；
    // 同时用整屏亮度判断界面有没有已经退回 —— 退回了就再点一次推进。
    //
    // 为什么亮度能当判据：密码框那一屏有头像 + 输入框 + 按钮，与纯壁纸 + 时钟的整屏平均
    // 亮度差远超 8。日志里同时打 luma 与基线，判据错了能一眼看出来并改阈值。
    if (curtain_revealed && now - last_keepalive_ms >= kKeepAliveMs) {
      // 先存更新前的值：DecideKeepAlive 用 now - last 判间隔，传刚写进去的 now 会恒早退。
      const ULONGLONG prev_keepalive_ms = last_keepalive_ms;
      last_keepalive_ms = now;
      ++keepalive_ticks;
      const std::uint32_t* pixels = static_cast<const std::uint32_t*>(dib_pixels);
      const double luma = MeasureFrameLuma(pixels, capture_w, capture_h, 4096);
      if (password_luma <= 0.0) {
        password_luma = luma;  // 第一拍当基线：此时刚推进过，界面在密码框那一屏
      }
      const KeepAliveDecision decision =
          DecideKeepAlive(now, prev_keepalive_ms, luma, password_luma, kKeepAliveMs, kStageLumaDelta);
      if (decision.set_baseline) {
        password_luma = luma;
      }
      const bool reverted = decision.re_advance;
      const bool nudged = decision.nudge && NudgeIdle();
      std::string reverted_detail;
      if (reverted) {
        (void)AdvanceToPasswordScreen(&reverted_detail);
      }
      char line[192];
      std::snprintf(line, sizeof(line),
                    "凭据面保持 tick=%u stage=%s luma=%.1f base=%.1f nudge=%d%s",
                    keepalive_ticks, reverted ? "curtain" : "password", luma, password_luma,
                    nudged ? 1 : 0,
                    reverted ? (reverted_detail.empty() ? " 已重新推进"
                                                       : (" 重新推进失败 " + reverted_detail).c_str())
                             : "");
      LogHelper(options.session_id, line);
    }
    // 全黑帧判据：均值判不出来（锁屏本来就暗），标准差能 —— 全黑帧接近 0。
    // 连续 N 拍全黑就退出，让宿主 `share=stale` → 重建（换一条采集路）。
    const FrameStats stats =
        MeasureFrameStats(static_cast<const std::uint32_t*>(dib_pixels), capture_w, capture_h);
    // 全黑判据只在**普通桌面**上生效：安全桌面上 BitBlt 必然全黑，那是采集路径的
    // 固有属性，不是故障。在这里判它会变成「采到黑图 → 判故障 → 重建 → 还是黑图」的死循环。
    if (IsBlackFrameFailure(stats.spread, IsSecureDesktopName(bound_desktop), kBlackFrameSpread)) {
      ++black_frames;
      if (black_frames >= kBlackFrameLimit) {
        char line[192];
        std::snprintf(line, sizeof(line),
                      "画面全黑 capture_path=%s mean=%.1f spread=%.1f 连续=%u 退出让宿主重建",
                      SecureCapturePathName(used), stats.mean, stats.spread, black_frames);
        LogHelper(options.session_id, line);
        break;
      }
    } else {
      black_frames = 0;
    }
    // 每 2 秒至少发一帧：静止画面下宿主的关键帧永远等不到可挂的帧（见 PublishFrame 的 force）。
    const bool force_publish = now - last_publish_ms >= kForcePublishMs;
    if (PublishFrame(&share, dib_pixels, capture_w, capture_h, force_publish)) {
      last_publish_ms = now;
    }
  }

  if (exited_unlocked && share.header != nullptr) {
    // 解锁退出：宿主还要等 3 秒确认解锁（过滤切桌面造成的假解锁事件）。这 3 秒里
    // 助手若立刻停心跳，宿主会判 helper_stale / acquire_fault，把「正常解锁」变成
    // `share=lost reason=IoError`（2026-12-23 现场 host:13935-13936）。
    // capture_alive 先置 0（不再出帧），心跳再撑一个确认窗口或直到宿主要求停止。
    share.header->capture_alive = 0;
    ::SetEvent(share.frame_event);
    const ULONGLONG grace_deadline = ::GetTickCount64() + kUnlockHeartbeatGraceMs;
    while (::GetTickCount64() < grace_deadline) {
      if (::WaitForSingleObject(share.stop_event, 100) == WAIT_OBJECT_0) {
        break;
      }
      if (share.header->host_alive == 0 ||
          ::GetTickCount64() - share.header->heartbeat_ms > kLockHeartbeatTimeoutMs) {
        break;
      }
    }
  }
  if (heartbeat_stop != nullptr) {
    ::SetEvent(heartbeat_stop);
  }
  if (heartbeat_thread.joinable()) {
    heartbeat_thread.join();
  }
  if (heartbeat_stop != nullptr) {
    ::CloseHandle(heartbeat_stop);
  }
  if (skipped_inputs > 0) {
    // 只报条数：这是「解锁在进行，画面输入被让路」的可观测面，不涉及任何输入内容。
    LogHelper(options.session_id, "注入槽被占，跳过画面输入 " + std::to_string(skipped_inputs) + " 条");
  }
  if (!exited_unlocked && share.header != nullptr) {
    share.header->capture_alive = 0;
    ::SetEvent(share.frame_event);
  }
  if (screen_dc != nullptr) {
    ::ReleaseDC(nullptr, screen_dc);
  }
  if (desktop != nullptr) {
    ::CloseDesktop(desktop);
  }
  if (previous != nullptr) {
    ::SelectObject(memory_dc, previous);
  }
  if (dib != nullptr) {
    ::DeleteObject(dib);
  }
  if (memory_dc != nullptr) {
    ::DeleteDC(memory_dc);
  }
  CloseShare(&share);
  return 0;
}

}  // namespace unlock
}  // namespace nycdesk
