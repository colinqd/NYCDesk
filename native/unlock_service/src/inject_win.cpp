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

#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <cstdio>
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

class SystemInputSink : public RequestHandler::Sink {
 public:
  explicit SystemInputSink(int target_session) : target_session_(target_session) {}
  ~SystemInputSink() override {
    if (desktop_ != nullptr) {
      ::CloseDesktop(desktop_);
    }
  }

  Status SwitchToActiveDesktop(std::string* detail) override {
    if (desktop_ != nullptr) {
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
    return Status::Ok;
  }

  Status InjectKey(const KeyEvent& event, std::string* detail) override {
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
      case -2:
        SetDetail(detail, "助手进程超时未返回");
        return UnlockOutcome::Unavailable;
      default:
        SetDetail(detail, std::string("助手进程不可用（退出码 ") + std::to_string(code) +
                              "）：需要以 SYSTEM 运行的服务");
        return UnlockOutcome::Unavailable;
    }
  }

 private:
  int target_session_{-1};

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
