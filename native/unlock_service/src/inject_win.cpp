// 活动桌面上的 SendInput 注入。
//
// 与 native/win_media/input_win.cpp 同一套口径（扫描码 + E0 扩展位 + 绝对坐标按虚拟桌面
// 归一），差别只有两条，都是「服务在自己的会话里替目标桌面干活」带来的：
//   * 注入前先 SetThreadDesktop(OpenInputDesktop())：服务线程默认在 service-0x0-... 桌面，
//     直接 SendInput 会落在一个没有用户的桌面上，且返回值仍然是 1（静默无效）。
//     锁屏之后 OpenInputDesktop 会拿到 Winlogon 安全桌面 —— 这正是阶段 2 的核心动作，
//     阶段 1 先在未锁屏时验证它与直连 WinInput 等价。
//   * 桌面句柄按线程缓存：SetThreadDesktop 每调一次就要新开一个句柄，逐帧重开必然句柄泄漏。
//     注入失败时把缓存丢掉，下一次重新取（桌面切换/会话切换后能自愈）。
//
// UIPI 限制与原实现相同：目标前台窗口完整性级别更高时 SendInput 返回 0；这里翻成
// InjectFailed 如实上报，不重试、不伪装成功。

#include "win_detail.hpp"

#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <cstdio>
#include <functional>
#include <string>

namespace nycdesk {
namespace unlock {
namespace {

void SetDetail(std::string* detail, std::string text) {
  if (detail != nullptr) {
    *detail = std::move(text);
  }
}

// 归一化坐标（0..10000）→ SendInput 的 0..65535。用整数运算避免浮点在边界上的截断差异。
LONG ToAbsolute(std::uint16_t norm) {
  return static_cast<LONG>((static_cast<std::uint32_t>(norm) * 65535u + 5000u) / 10000u);
}

// 桌面的 UI 名（UOI_NAME）。OpenInputDesktop 成功**不代表**落在安全桌面上：未锁屏时它给的是
// "Default"，而 SendInput 照样成功 —— 字符就进了用户正在打字的窗口（2026-11-30 事故）。
std::string DesktopName(HDESK desktop) {
  wchar_t buffer[128] = {};
  DWORD needed = 0;
  if (desktop == nullptr ||
      !::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed)) {
    return std::string();
  }
  return Narrow(std::wstring(buffer));
}

// 单机注入者互斥：同一时刻只允许一个注入者，**抢不到就拒绝**（不排队）。
// 为什么用 Global 名字：服务在会话 0、宿主在用户会话，Local\ 前缀两边看不到同一个对象。
class InjectorSlot {
 public:
  InjectorSlot() = default;
  InjectorSlot(const InjectorSlot&) = delete;
  InjectorSlot& operator=(const InjectorSlot&) = delete;
  ~InjectorSlot() { Release(); }

  bool TryAcquire() {
    if (held_) {
      return true;
    }
    if (handle_ == nullptr) {
      handle_ = ::CreateMutexW(nullptr, FALSE, L"Global\\NYCDeskInjectorSlot");
      // 打不开（权限不足）时按「拿不到通道」处理：宁可不打字，也不能两个进程一起打。
      if (handle_ == nullptr) {
        return false;
      }
    }
    if (::WaitForSingleObject(handle_, 0) != WAIT_OBJECT_0) {
      return false;
    }
    held_ = true;
    return true;
  }

  void Release() {
    if (held_ && handle_ != nullptr) {
      ::ReleaseMutex(handle_);
    }
    held_ = false;
  }

 private:
  HANDLE handle_{nullptr};
  bool held_{false};
};

class SystemInputSink : public RequestHandler::Sink {
 public:
  explicit SystemInputSink(int target_session) : target_session_(target_session) {}
  ~SystemInputSink() override {
    if (desktop_ != nullptr) {
      ::CloseDesktop(desktop_);
    }
  }

  // 注入前的三重校验（安全桌面 / 桌面名 / 活动会话）。每次请求都判一次：锁态与会话归属
  // 都可能在两条请求之间变化，缓存"上次通过了"等于把闸门变成一个一次性开关。
  //
  // 「有没有安全桌面」问的是**目标会话**（LogonUI 是否存活），不是本进程的桌面：
  // 服务在会话 0，它的 OpenInputDesktop 与用户会话毫无关系。
  InjectRefusal CheckPreconditions(std::string* detail) {
    InjectPreconditions facts{};
    facts.target_session = target_session_;
    facts.active_session = ActiveConsoleSession();
    // 探测失败 → logonui_alive 保持 false → 拒绝（安全侧默认）。
    bool logonui_known = false;
    (void)IsLogonUIRunning(target_session_, &facts.logonui_alive, &logonui_known, nullptr);
    facts.desktop_name = DesktopName(desktop_);
    const InjectRefusal refusal = EvaluateInjectPreconditions(facts);
    if (refusal != InjectRefusal::None) {
      // 拒绝路径必须留一行机读日志：没有它，下次还是查不出「谁在往哪打字」。
      std::fprintf(stderr,
                   "inject_refused reason=%s target_session=%d active_session=%d desktop=%s logonui=%d known=%d\n",
                   InjectRefusalReason(refusal), facts.target_session, facts.active_session,
                   facts.desktop_name.empty() ? "?" : facts.desktop_name.c_str(),
                   facts.logonui_alive ? 1 : 0, logonui_known ? 1 : 0);
      std::fflush(stderr);
      SetDetail(detail, InjectRefusalMessage(refusal));
    }
    return refusal;
  }

  Status SwitchToActiveDesktop(std::string* detail) override {
    if (desktop_ != nullptr) {
      // 桌面缓存只省 OpenInputDesktop 的系统调用，不省闸门。
      if (CheckPreconditions(detail) != InjectRefusal::None) {
        ResetDesktop();
        return Status::NotSupported;
      }
      return Status::Ok;
    }
    // 访问掩码必须给全（0x000F01FF = DESKTOP_ALL_ACCESS；MinGW 的 winuser.h 不导出这个名字，
    // 所以写字面量并注明）：用 READOBJECTS|WRITEOBJECTS|SWITCHDESKTOP 时
    // SetThreadDesktop 会成功，但随后 SendInput 返回 0 + ERROR_ACCESS_DENIED（本机实测，
    // 同一进程同一会话，见报告里的 masktest 三行对照）。这一条不写在注释里下次必然再踩。
    const HDESK desktop = ::OpenInputDesktop(0, FALSE, 0x000F01FFu);
    if (desktop == nullptr) {
      SetDetail(detail, detail::Win32Text("OpenInputDesktop 失败", ::GetLastError()));
      return Status::NotSupported;
    }
    if (!::SetThreadDesktop(desktop)) {
      SetDetail(detail, detail::Win32Text("SetThreadDesktop 失败", ::GetLastError()));
      ::CloseDesktop(desktop);
      return Status::NotSupported;
    }
    desktop_ = desktop;
    if (CheckPreconditions(detail) != InjectRefusal::None) {
      ResetDesktop();
      return Status::NotSupported;
    }
    return Status::Ok;
  }

  Status InjectKey(const KeyEvent& event, std::string* detail) override {
    if (!slot_.TryAcquire()) {
      RefuseBusy(detail);
      return Status::NotSupported;
    }
    const auto release_slot = [this]() { slot_.Release(); };
    struct SlotGuard {
      std::function<void()> fn;
      ~SlotGuard() { fn(); }
    } slot_guard{release_slot};
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0;
    input.ki.wScan = event.scan_code;
    input.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (event.extended) {
      input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!event.down) {
      input.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
    if (::SendInput(1, &input, sizeof(INPUT)) != 1) {
      // 返回值 0 时 GetLastError 也可能是 ERROR_SUCCESS（UIPI 静默丢弃）；把两者都带上。
      SetDetail(detail, detail::Win32Text("SendInput(键盘) 未生效", ::GetLastError()));
      ResetDesktop();
      return Status::IoError;
    }
    return Status::Ok;
  }

  Status InjectMouse(const MouseEvent& event, std::string* detail) override {
    if (!slot_.TryAcquire()) {
      RefuseBusy(detail);
      return Status::NotSupported;
    }
    struct SlotGuard {
      std::function<void()> fn;
      ~SlotGuard() { fn(); }
    } slot_guard{[this]() { slot_.Release(); }};
    INPUT inputs[2]{};
    UINT count = 0;
    if (event.absolute) {
      inputs[count].type = INPUT_MOUSE;
      inputs[count].mi.dx = ToAbsolute(event.x_norm);
      inputs[count].mi.dy = ToAbsolute(event.y_norm);
      inputs[count].mi.dwFlags =
          MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
      ++count;
    }
    if (event.action == MouseEvent::Action::Button) {
      DWORD flags = 0;
      switch (event.button) {
        case 0:
          flags = event.down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
          break;
        case 1:
          flags = event.down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
          break;
        case 2:
          flags = event.down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
          break;
        case 3:
          flags = event.down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
          inputs[count].mi.mouseData = XBUTTON1;
          break;
        case 4:
          flags = event.down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
          inputs[count].mi.mouseData = XBUTTON2;
          break;
        default:
          SetDetail(detail, "未知鼠标按键编号");
          return Status::InvalidArgument;
      }
      inputs[count].type = INPUT_MOUSE;
      inputs[count].mi.dwFlags = flags;
      ++count;
    } else if (event.action == MouseEvent::Action::Wheel) {
      inputs[count].type = INPUT_MOUSE;
      inputs[count].mi.mouseData = static_cast<DWORD>(event.wheel);
      inputs[count].mi.dwFlags = event.horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
      ++count;
    }
    if (count == 0) {
      SetDetail(detail, "鼠标事件没有可注入的动作");
      return Status::InvalidArgument;
    }
    if (::SendInput(count, inputs, sizeof(INPUT)) != count) {
      SetDetail(detail, detail::Win32Text("SendInput(鼠标) 未生效", ::GetLastError()));
      ResetDesktop();
      return Status::IoError;
    }
    return Status::Ok;
  }

  // 解锁是**跨会话**的能力：服务在会话 0，锁屏界面在会话 N。本进程自己到不了那个桌面，
  // 所以把助手进程投放进目标会话（见 helper_win.cpp），由它去 OpenInputDesktop。
  UnlockOutcome Unlock(const std::string& password, std::string* detail) override {
    // 解锁是"替用户打字"，同样要有闸门：未锁屏时的口令字符会直接落进用户窗口。
    // 但判据与键鼠注入不同 —— 真正的执行者是会话内助手，它能显式打开并切到 Winlogon 桌面，
    // 所以这里只判「有没有安全桌面 / 是不是活动会话」（见 EvaluateUnlockPreconditions）。
    UnlockPreconditions facts{};
    facts.target_session = target_session_;
    facts.active_session = ActiveConsoleSession();
    std::string probe_detail;
    (void)IsLogonUIRunning(target_session_, &facts.logonui_alive, &facts.logonui_known,
                          &probe_detail);
    const InjectRefusal refusal = EvaluateUnlockPreconditions(facts);
    if (refusal != InjectRefusal::None) {
      // 机读一行：没有它，下次还是查不出「谁在往哪打字」。
      std::fprintf(stderr,
                   "unlock_refused reason=%s target_session=%d active_session=%d logonui=%d known=%d\n",
                   InjectRefusalReason(refusal), facts.target_session, facts.active_session,
                   facts.logonui_alive ? 1 : 0, facts.logonui_known ? 1 : 0);
      std::fflush(stderr);
      if (refusal == InjectRefusal::SessionNotLocked && !facts.logonui_known) {
        // 「读不到」不是「没锁」：如实说不可判定，不把用户打发去本机键盘。
        SetDetail(detail, "无法确认目标会话的锁屏态（LogonUI 探测未给出结论）：" + probe_detail);
        return UnlockOutcome::Unavailable;
      }
      SetDetail(detail, InjectRefusalMessage(refusal));
      return refusal == InjectRefusal::SessionNotLocked ? UnlockOutcome::NotLocked
                                                      : UnlockOutcome::Unavailable;
    }
    if (!slot_.TryAcquire()) {
      RefuseBusy(detail);
      return UnlockOutcome::Unavailable;
    }
    struct SlotGuard {
      std::function<void()> fn;
      ~SlotGuard() { fn(); }
    } slot_guard{[this]() { slot_.Release(); }};
    const int code =
        LaunchUnlockHelper(target_session_, CurrentProcessImagePath(), password, 25000);
    switch (code) {
      case 0:
        return UnlockOutcome::Ok;
      case 2:
        SetDetail(detail, "口令被拒绝，或输入没有到达登录框（安全桌面上无法区分这两者）");
        return UnlockOutcome::WrongPassword;
      case 3:
        SetDetail(detail, "目标会话此刻不是锁屏态，已拒绝注入");
        return UnlockOutcome::NotLocked;
      case 6:
        // 与 3 分开：这不是「不需要解锁」，是「该解锁但我到不了那个桌面」（助手日志有原因）。
        SetDetail(detail, "锁屏安全桌面不可达：助手打不开或切不到 Winlogon 桌面"
                              "（见被控端 helper-<会话>.log）");
        return UnlockOutcome::Unavailable;
      case -2:
        SetDetail(detail, "助手进程超时未返回");
        return UnlockOutcome::Unavailable;
      default:
        SetDetail(detail, std::string("助手进程不可用（退出码 ") + std::to_string(code) +
                              "）：需要以 SYSTEM 运行的服务");
        return UnlockOutcome::Unavailable;
    }
  }

  // 锁屏画面共享：服务的角色只是建对象 + 投放 SYSTEM 助手；画面/输入都不经过服务进程。
  Status StartLockScreen(const LockScreenStart& target, std::string* token,
                         std::string* detail) override {
    return lock_screen_.Start(target_session_, target, token, detail);
  }
  Status StopLockScreen(std::string* detail) override { return lock_screen_.Stop(detail); }
  void Shutdown() override {
    std::string ignored;
    lock_screen_.Stop(&ignored);
  }

 private:
  void RefuseBusy(std::string* detail) {
    std::fprintf(stderr, "inject_refused reason=%s target_session=%d\n", InjectRefusalReason(InjectRefusal::InjectorBusy),
                 target_session_);
    std::fflush(stderr);
    SetDetail(detail, InjectRefusalMessage(InjectRefusal::InjectorBusy));
  }

  int target_session_{-1};
  InjectorSlot slot_;
  SystemLockScreenHost lock_screen_;

  // 失败后丢掉桌面缓存：下一次请求重新 OpenInputDesktop，能跟上「桌面刚切走/切回」。
  void ResetDesktop() {
    if (desktop_ != nullptr) {
      ::CloseDesktop(desktop_);
      desktop_ = nullptr;
    }
  }

  HDESK desktop_{nullptr};
};

}  // namespace

std::unique_ptr<RequestHandler::Sink> CreateSystemInputSink(int target_session) {
  return std::unique_ptr<RequestHandler::Sink>(new SystemInputSink(target_session));
}

}  // namespace unlock
}  // namespace nycdesk
