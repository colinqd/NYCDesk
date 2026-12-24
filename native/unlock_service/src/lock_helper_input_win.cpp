// 锁屏共享助手的输入注入与桌面推进：输入环消费、SendInput 计数、掀幕布/推进凭据面。
//
// 从 lock_helper_win.cpp 拆出（NYCD-372）：这一整块只做「把宿主的输入落到安全桌面」与
// 「把登录界面推到口令框那一屏」，主循环留在 lock_helper_win.cpp。

#include "lock_helper_internal.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>

#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/secure_window_win.hpp"
#include "win_detail.hpp"

namespace nycdesk {
namespace unlock {
namespace lock_helper_detail {

// `SendInput` 的返回值是唯一能区分「系统拒收」与「窗口忽略」的证据。共享助手这条路
// 一直把返回值丢掉了（`(void)::SendInput`），所以「用户手动打字能落地」这条成功路径
// 从来没有留下过 ret —— 与解锁助手那条路（helper_win.cpp 的 `注入对照 path=unlock`）
// 并排打出来，差异才看得见。
struct SendTally {
  UINT sent{0};
  UINT count{0};
  DWORD error{0};
};

void TallySend(UINT count, UINT sent, SendTally* tally) {
  if (tally == nullptr) {
    return;
  }
  tally->sent += sent;
  tally->count += count;
  if (sent != count) {
    tally->error = ::GetLastError();
  }
}

void SendKey(std::uint16_t scan_code, bool down, bool extended, SendTally* tally) {
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = 0;
  input.ki.wScan = scan_code;
  input.ki.dwFlags = KEYEVENTF_SCANCODE;
  if (extended) {
    input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  }
  if (!down) {
    input.ki.dwFlags |= KEYEVENTF_KEYUP;
  }
  const UINT sent = ::SendInput(1, &input, sizeof(INPUT));
  TallySend(1, sent, tally);
}

void SendText(const std::uint16_t* text, std::size_t units, SendTally* tally) {
  INPUT batch[32]{};
  UINT count = 0;
  for (std::size_t index = 0; index < units; ++index) {
    batch[count].type = INPUT_KEYBOARD;
    batch[count].ki.wScan = text[index];
    batch[count].ki.dwFlags = KEYEVENTF_UNICODE;
    ++count;
    batch[count] = batch[count - 1];
    batch[count].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    ++count;
    if (count + 2 > 32) {
      TallySend(count, ::SendInput(count, batch, sizeof(INPUT)), tally);
      count = 0;
    }
  }
  if (count > 0) {
    TallySend(count, ::SendInput(count, batch, sizeof(INPUT)), tally);
  }
}

void SendMouseAbsolute(const Share* share, std::int32_t x_norm, std::int32_t y_norm,
                       SendTally* tally) {
  std::int32_t source_x = 0;
  std::int32_t source_y = 0;
  if (!IsOk(MapLockScreenPoint(x_norm, y_norm, share->header->width, share->header->height,
                               share->header->src_x, share->header->src_y,
                               share->header->src_w, share->header->src_h, &source_x,
                               &source_y))) {
    return;
  }
  const std::int32_t virtual_x = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
  const std::int32_t virtual_y = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
  const std::uint32_t virtual_w = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXVIRTUALSCREEN));
  const std::uint32_t virtual_h = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYVIRTUALSCREEN));
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = ToSendInputAbsolute(source_x, virtual_x, virtual_w);
  input.mi.dy = ToSendInputAbsolute(source_y, virtual_y, virtual_h);
  input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  TallySend(1, ::SendInput(1, &input, sizeof(INPUT)), tally);
}

void SendMouseButton(std::uint8_t button, bool down, SendTally* tally) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  switch (button) {
    case 0:
      input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
      break;
    case 1:
      input.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
      break;
    case 2:
      input.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
      break;
    case 3:
      input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
      input.mi.mouseData = XBUTTON1;
      break;
    case 4:
      input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
      input.mi.mouseData = XBUTTON2;
      break;
    default:
      return;
  }
  TallySend(1, ::SendInput(1, &input, sizeof(INPUT)), tally);
}

// inject=false：这一批一条都不打出去，但**照旧推进尾指针**（丢掉，不是攒着以后补打）。
// 攒着的问题很具体：跨进程互斥被自动解锁占着的这一批，等它释放时已经是几秒前的手指动作，
// 补打出去的口令字符与用户当前输入对不上，比丢掉更糟 —— 丢一次用户会重按，串一次只会
// 以为密码输错。skip 只用于退出时打一行「跳过了多少条」，口令人不看内容。
// 当前线程桌面上有几个可见顶层窗口。安全桌面上如果连一个可见窗口都没有，
// 「第一帧全黑」就不是取画面的问题，而是那个桌面本来就没东西可画。
int CountVisibleWindows() {
  int count = 0;
  ::EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        if (::IsWindowVisible(window) != FALSE) {
          ++*reinterpret_cast<int*>(param);
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&count));
  return count;
}

// 一帧的亮度均值与标准差：实现见 nycdesk/unlock/frame_stats.hpp（纯逻辑，MinGW 单测直接钉住）。
// 这里不再保留第二份判据。

// 掀幕布：锁屏先显示壁纸幕布，点一下/按个键才露出登录界面。
//
// 用户 2026-12-21 的产品要求：「锁屏后，先发送按钮切换到登录界面才好进行下一步。」
// 远程场景下不该让用户先手动点一下。这一步必须在**能看到幕布的那个桌面**上做
// （实测是 Default，`luma=35.3`），所以由共享助手负责；`Activate`/`Type` 在 Winlogon 上，
// 由注入助手负责 —— 两步分属两个桌面，别混在一个进程里做。
//
// 输入序列本身与解锁助手那条路（`RevealLockScreen`）完全一样，所以只有一份实现：
// 两边各写一遍时，改一处漏一处就会出现「同一个动作在两个助手里行为不同」。
bool RevealCurtain(std::string* detail) { return RevealLockScreen(detail); }

// 在 **Winlogon 桌面**上把登录界面推进一次 —— 直接投递到 LogonUI 的窗口句柄。
//
// 为什么不用全局 `SendInput`：2026-12-22 d6 在 Winlogon 上发点击 + Enter（`ret=5`）之后
// 仍然 `spread_max=0.000000`，而那次日志里是
// `foreground=?GetForegroundWindow 没有窗口 (win32=18)` —— **全局注入没有落点**。
// 改成直接 `PostMessage` 到 `LogonUI Logon Window` 的句柄，不依赖前台是谁。
//
// 为什么需要它：真机日志里 5/5 成功都在首帧前 3–6 秒有一次 `幕布已掀 ok=1 desktop=Default`
// （输入桌面本来就是 Default，attach 上去掀幕布 → 系统切到 Winlogon → 渲染正常）；
// 3/3 失败都是 `幕布已掀 ok=skip`（输入桌面已经是 Winlogon，跳过掀幕布）→ 一路纯黑。
// 所以「已经在 Winlogon」这条分支缺的不是标志位，是**那一下推进**。
bool ClickLogonUIWindow(std::string* detail) {
  const HWND window = FindLogonUIWindow();
  if (window == nullptr) {
    if (detail != nullptr) {
      *detail = "找不到 LogonUI 窗口";
    }
    return false;
  }
  ::SetForegroundWindow(window);
  RECT rect{};
  if (::GetWindowRect(window, &rect) == FALSE) {
    if (detail != nullptr) {
      *detail = "GetWindowRect 失败";
    }
    return false;
  }
  const LPARAM at = MAKELPARAM((rect.right - rect.left) / 2, (rect.bottom - rect.top) / 2);
  ::PostMessageW(window, WM_MOUSEMOVE, 0, at);
  ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, at);
  ::PostMessageW(window, WM_LBUTTONUP, 0, at);
  if (detail != nullptr) {
    *detail = "hwnd=" + std::to_string(reinterpret_cast<std::uintptr_t>(window)) +
              " at=" + std::to_string((rect.right - rect.left) / 2) + "x" +
              std::to_string((rect.bottom - rect.top) / 2);
  }
  return true;
}

// 把登录界面从「壁纸 + 时钟」推进到「密码框」那一屏。
//
// 2026-12-22 真机（321 四张截图）：掀幕布之后 `.7` 上只有壁纸 + 大时钟（v1），
// **点一下**才出现头像 + 密码框（v2）；放置约 4 分钟又退回壁纸屏（v3），再点一下才回来（v4）。
// 用户 09:14 早就说过「锁屏后先发送按钮切换到登录界面才好进行下一步」—— 我们当时只掀了
// 幕布，没把界面推进到密码框那一屏。
//
// 为什么是「再点一次」而不是「点一次就够」：RevealCurtain 那一下被系统用来**掀幕布**了，
// 同一下不会同时推进到密码框。所以掀完等它画完，再点一次。
bool AdvanceToPasswordScreen(std::string* detail) {
  const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
  const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
  if (screen_w <= 1 || screen_h <= 1) {
    if (detail != nullptr) {
      *detail = "屏幕尺寸非法";
    }
    return false;
  }
  ::Sleep(kAdvanceSettleMs);
  // 只检查一次「线程桌面 == 输入桌面」，不再空等 2 秒：线程桌面只有主循环的桌面跟随
  // 才会变，在函数里等它永远不会变 —— 旧实现每次都等满 2 秒再 SendInput 失败（err=5），
  // 心跳跟着停摆 2.6 秒（2026-12-23 每 ~30 秒断一次共享）。桌面还没跟上就直接返回，
  // 下一拍主循环会重新绑桌面再重试。
  const std::string thread_desktop =
      detail::DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
  HDESK input_desk = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  const std::string input_desktop = detail::DesktopNameOf(input_desk);
  if (input_desk != nullptr) {
    ::CloseDesktop(input_desk);
  }
  if (DecideAdvancePasswordScreen(thread_desktop, input_desktop) != AdvanceAction::kAdvance) {
    if (detail != nullptr) {
      *detail = "桌面未就绪 thread=" + (thread_desktop.empty() ? "?" : thread_desktop) +
                " input=" + (input_desktop.empty() ? "?" : input_desktop);
    }
    return false;
  }
  // 点屏幕中央：锁屏界面上点空白处等于「唤醒」，不会误触任何按钮（按钮在下方偏左）。
  INPUT inputs[3]{};
  for (INPUT& input : inputs) {
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE;
    input.mi.dx = 32767;
    input.mi.dy = 32767;
  }
  inputs[1].mi.dwFlags |= MOUSEEVENTF_LEFTDOWN;
  inputs[2].mi.dwFlags |= MOUSEEVENTF_LEFTUP;
  const UINT sent = ::SendInput(3, inputs, sizeof(INPUT));
  if (sent != 3 && detail != nullptr) {
    // `ret=0 err=5` 的典型含义：本线程还绑在旧桌面上，而输入桌面已经切走了 ——
    // 掀幕布那一下会让系统切桌面，所以推进必须放到**下一拍**（见调用点）。
    *detail = "SendInput ret=" + std::to_string(sent) +
              " err=" + std::to_string(::GetLastError());
  }
  return sent == 3;
}

// 抑制锁屏界面的空闲超时：Windows 在**无输入约 4 分钟**后退回壁纸 + 时钟那一屏。
// 用**相对移动 0 位移**而不是点击：它重置空闲计时器，却不改变界面状态（不点按钮、
// 光标也不动）—— 点击会误触，按键会进输入框，都不行。
bool NudgeIdle() {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = MOUSEEVENTF_MOVE;
  input.mi.dx = 0;
  input.mi.dy = 0;
  return ::SendInput(1, &input, sizeof(INPUT)) == 1;
}

void DrainInput(Share* share, bool inject, std::uint32_t* skipped, int session_id) {
  if (share == nullptr || share->header == nullptr || share->ring == nullptr ||
      share->input_capacity == 0) {
    return;
  }
  // capacity 只用 OpenShare 时校验过的缓存值：共享内存里的 input_capacity 同会话可写，
  // 每次重读等于把除零/巨量循环的开关交给对方（NYCD-352 F-07）。
  const std::uint32_t capacity = share->input_capacity;
  const std::uint32_t head = share->header->input_head;
  const std::uint32_t tail = share->header->input_tail;
  const LockInputBatch batch = PlanInputDrain(head, tail, capacity);
  if (batch.tail != tail) {
    // 积压超过容量（伪造/损坏的头）：丢弃并重同步，不重放可能被篡改的旧记录。
    share->header->input_tail = batch.tail;
  }
  SendTally tally;
  for (std::uint32_t index = 0; index < batch.count; ++index) {
    const std::uint32_t position = batch.tail + index;
    const LockInputRecord& record = share->ring[position % capacity];
    if (!inject) {
      if (skipped != nullptr) {
        ++*skipped;
      }
      share->header->input_tail = position + 1;
      continue;
    }
    switch (static_cast<LockInputKind>(record.kind)) {
      case LockInputKind::Key:
        SendKey(record.scan_code, (record.flags & kLockInputDown) != 0,
                (record.flags & kLockInputExtended) != 0, &tally);
        break;
      case LockInputKind::MouseAbsolute:
        SendMouseAbsolute(share, record.x_norm, record.y_norm, &tally);
        break;
      case LockInputKind::MouseRelative: {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dx = record.dx;
        input.mi.dy = record.dy;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        TallySend(1, ::SendInput(1, &input, sizeof(INPUT)), &tally);
        break;
      }
      case LockInputKind::MouseButton:
        SendMouseButton(record.button, (record.flags & kLockInputDown) != 0, &tally);
        break;
      case LockInputKind::MouseWheel: {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.mouseData = static_cast<DWORD>(record.wheel);
        input.mi.dwFlags =
            (record.flags & kLockInputHorizontal) != 0 ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
        TallySend(1, ::SendInput(1, &input, sizeof(INPUT)), &tally);
        break;
      }
      case LockInputKind::Text: {
        const std::size_t units =
            std::min<std::size_t>(record.text_len, kLockTextUnits);
        SendText(record.text, units, &tally);
        break;
      }
      default:
        break;
    }
    share->header->input_tail = position + 1;
  }
  // 一批一条：逐事件打会把日志淹掉，而「这一批系统收了几条」正是要对比的那个数。
  if (tally.count > 0) {
    LogHelper(session_id, "注入对照 path=share api=SendInput ret=" + std::to_string(tally.sent) +
                              " err=" + std::to_string(tally.error) +
                              " events=" + std::to_string(tally.count));
  }
}

}  // namespace lock_helper_detail
}  // namespace unlock
}  // namespace nycdesk
