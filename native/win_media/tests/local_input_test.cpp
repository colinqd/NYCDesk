// W2.2：Windows 本地输入采集 ctest 用例。
//
// 分两层，理由见下：
//   A. **确定性层**（默认跑，必须绿）：把 RAWMOUSE / RAWKEYBOARD 结构直接喂进映射逻辑
//      （win::FeedRawMouseForTest / FeedRawKeyboardForTest），覆盖绝对轴、相对轴、
//      五个按钮、滚轮 120、set-1 扫描码 + E0 折叠、非法键拒收、按下集合与 ReleaseAll。
//      这一层不依赖系统投递，所以在任何会话里都可复现。
//   B. **真实投递层**（尽力而为）：用 SendInput 注入真实事件，经系统 Raw Input 收回。
//      为什么允许跳过的：受管/沙箱会话里 `RegisterRawInputDevices` 会成功但**收不到任何
//      WM_INPUT**（本机实测：WM_CREATE/WM_SIZE 都有、就是没有 msg=255）。这属于环境能力，
//      不是代码缺陷；一旦收到**部分**事件就立即判失败（说明映射有错，而不是环境没有投递）。
//      跳过时打印 `REAL_RAW_INPUT=SKIPPED`，且整个二进制以 77 退出（ctest 记 Skipped）；
//      打印了 SKIP 却 exit 0 等于把没验过的东西算成通过，这条口径与本文件第 0 步一致。
//
//      **这一层默认不跑**：注入是运维动作，不是单测动作。跑之前必须显式设
//      `NYCDESK_ALLOW_INJECT=1`，且前台窗口必须属于本进程（详见 InjectionGate 的注释）；
//      否则 `SendInput` 一次都不发，直接记 77。原因很具体：探测本身就会真注入一条滚轮 +
//      一对 Left Shift，而 ctest 是**在用户自己的工作机上**跑的。
//
// 注入能力本身也要先探测（第 0 步），判据两条：桌面身份（`OpenInputDesktop` 拿到的是不是本线程
// 所在桌面、前台是不是锁屏进程）＋ 逐类试注入（移动/滚轮/键盘各一条，第 4 层断言的就是这三类）。
// 锁屏的 LockApp 阶段 `SendInput` 返回成功却没人收，只测一类会漏判；实测 GetLastError=5 的现场
// 是安全桌面接管输入。这是会话属性，不是映射实现的缺陷，所以探测失败时整个二进制以 77 退出
// （ctest 记 **Skipped**），不许当通过；探测成功则第 4 层一条断言都不放宽。

// MSVC /W4 /WX 下 std::getenv 是 C4996（"unsafe" CRT 函数）。本 TU 只用它读一个开关，
// 读完立刻与 "1" 比较，不做任何字符串操作 —— 与 native/unlock_service/src/keyfile.cpp 同一做法。
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "win_internal.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/input/local_input.hpp"
#include "nycdesk/media/scancode.hpp"
#include "nycdesk/protocol_codec_gen.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::kScanCodeExtendedFlag;
using nycdesk::Status;
using nycdesk::media::CreateLocalInputSource;
using nycdesk::media::CreateScriptLocalInputSource;
using nycdesk::media::LocalInputEvent;
using nycdesk::media::LocalInputSource;
using nycdesk::media::win::FeedRawKeyboardForTest;
using nycdesk::media::win::FeedRawMouseForTest;
using nycdesk::media::win::NormalizeAbsoluteAxisForTest;
using nycdesk::protocol::Input;
using nycdesk::protocol::InputKind;

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

struct Recorder {
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<LocalInputEvent> events;
};

void RecordSink(void* ctx, const LocalInputEvent& event) {
  auto* recorder = static_cast<Recorder*>(ctx);
  {
    const std::lock_guard<std::mutex> lock(recorder->mutex);
    recorder->events.push_back(event);
  }
  recorder->cv.notify_all();
}

template <typename Pred>
bool WaitUntil(Recorder* recorder, Pred pred, int timeout_ms) {
  std::unique_lock<std::mutex> lock(recorder->mutex);
  return recorder->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return pred(recorder->events); });
}

std::vector<LocalInputEvent> Snapshot(Recorder* recorder) {
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  return recorder->events;
}

void Clear(Recorder* recorder) {
  const std::lock_guard<std::mutex> lock(recorder->mutex);
  recorder->events.clear();
}

bool HasMove(const std::vector<LocalInputEvent>& events, std::int32_t dx, std::int32_t dy) {
  for (const LocalInputEvent& event : events) {
    if (event.kind == InputKind::MouseMove && event.dx == dx && event.dy == dy) {
      return true;
    }
  }
  return false;
}

bool HasAbsolute(const std::vector<LocalInputEvent>& events, std::uint16_t x_norm, std::uint16_t y_norm) {
  for (const LocalInputEvent& event : events) {
    if (event.kind == InputKind::MouseMove && event.x_norm == x_norm && event.y_norm == y_norm) {
      return true;
    }
  }
  return false;
}

bool HasHWheel(const std::vector<LocalInputEvent>& events, std::int16_t hwheel) {
  for (const LocalInputEvent& event : events) {
    // 两轴各自成帧：横向事件必须带 hwheel，且 wheel 保持 0（一帧只表达一个轴）。
    if (event.kind == InputKind::MouseWheel && event.hwheel == hwheel && event.wheel == 0) {
      return true;
    }
  }
  return false;
}

bool HasWheel(const std::vector<LocalInputEvent>& events, std::int16_t wheel) {
  for (const LocalInputEvent& event : events) {
    if (event.kind == InputKind::MouseWheel && event.wheel == wheel) {
      return true;
    }
  }
  return false;
}

bool HasKey(const std::vector<LocalInputEvent>& events, std::uint16_t scan_code, bool down) {
  for (const LocalInputEvent& event : events) {
    if (event.kind == InputKind::Key && event.scan_code == scan_code && event.down == down) {
      return true;
    }
  }
  return false;
}

bool HasButton(const std::vector<LocalInputEvent>& events, nycdesk::protocol::MouseButton button, bool down) {
  for (const LocalInputEvent& event : events) {
    if (event.kind == InputKind::MouseButton && event.button == button && event.down == down) {
      return true;
    }
  }
  return false;
}

// ---- 造 RAWMOUSE / RAWKEYBOARD（喂给确定性层） ----

RAWMOUSE MakeRelativeMouse(LONG dx, LONG dy) {
  RAWMOUSE mouse{};
  mouse.usFlags = MOUSE_MOVE_RELATIVE;
  mouse.lLastX = dx;
  mouse.lLastY = dy;
  return mouse;
}

RAWMOUSE MakeAbsoluteMouse(LONG x, LONG y) {
  RAWMOUSE mouse{};
  mouse.usFlags = static_cast<USHORT>(MOUSE_MOVE_ABSOLUTE | MOUSE_VIRTUAL_DESKTOP);
  mouse.lLastX = x;
  mouse.lLastY = y;
  return mouse;
}

RAWMOUSE MakeMouseButtons(USHORT flags, USHORT data = 0) {
  RAWMOUSE mouse{};
  mouse.usFlags = MOUSE_MOVE_RELATIVE;
  mouse.usButtonFlags = flags;
  mouse.usButtonData = data;
  return mouse;
}

RAWKEYBOARD MakeKeyboard(USHORT make_code, USHORT flags, USHORT vkey) {
  RAWKEYBOARD keyboard{};
  keyboard.MakeCode = make_code;
  keyboard.Flags = flags;
  keyboard.VKey = vkey;
  keyboard.Message = 0;
  return keyboard;
}

// ---- 真实投递层用的 SendInput ----

// ---- 会话能力探测（第 4 层的前置条件，两层判据） ----
// 注入权限是**会话属性**，不是被测代码的属性；判它要两条腿，缺一条就会漏：
//   ① 桌面身份。锁屏有两段：LockApp 还在 Default 桌面上时 SendInput **返回成功**（本机实测
//      inserted=1、err=0），事件却没人收；Winlogon 安全桌面接管输入后 SendInput 整批被拒
//      （err=5 EACCES），连 OpenInputDesktop 都打不开。只看「发一个事件试试」会把第一段当
//      成可注入——这正是 NYCD-38 在锁屏现场看到 CHECK(injected) 硬失败的原因。
//   ② 逐类试注入（移动 / 滚轮 / 键盘各一条）。第 4 层断言的是这**三类**事件，探测只要少覆盖
//      一类，被放行的那些就会把被拒的那类盖住。任一类失败即不可注入，并报出是哪一类。
// 探测在会话开头做一次，结果决定第 4 层跑不跑——不在用例中途重试，重试到绿等于把偶发环境
// 问题伪装成通过。
struct SessionProbe {
  bool input_desktop_open = false;             // OpenInputDesktop 是否成功
  DWORD input_desktop_error = ERROR_SUCCESS;   // 失败时的错误码（锁屏/服务会话为 5）
  std::string input_desktop;                   // 当前输入桌面名（Default / Winlogon …）
  std::string thread_desktop;                  // 本线程所在桌面名
  std::string foreground_image;                // 前台窗口的进程映像名（锁屏时 LockApp / LogonUI）
  bool on_input_desktop = false;               // 线程桌面 == 输入桌面
  bool lock_screen_foreground = false;         // 前台属于锁屏进程
};

struct InjectionProbe {
  bool mouse_move = false;
  bool wheel = false;
  bool keyboard = false;
  DWORD mouse_move_error = ERROR_SUCCESS;
  DWORD wheel_error = ERROR_SUCCESS;
  DWORD keyboard_error = ERROR_SUCCESS;

  bool ok() const { return mouse_move && wheel && keyboard; }
};

std::string DesktopName(HDESK desktop) {
  char name[128] = "";
  DWORD needed = 0;
  if (desktop == nullptr || !::GetUserObjectInformationA(desktop, UOI_NAME, name, static_cast<DWORD>(sizeof(name)),
                                                         &needed)) {
    return std::string();
  }
  return std::string(name);
}

std::string ProcessImageName(DWORD pid) {
  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr) {
    return std::string();
  }
  char path[MAX_PATH] = "";
  DWORD size = static_cast<DWORD>(sizeof(path));
  std::string image;
  if (::QueryFullProcessImageNameA(process, 0, path, &size)) {
    image = path;
    const std::size_t slash = image.find_last_of("\\/");
    if (slash != std::string::npos) {
      image = image.substr(slash + 1);
    }
  }
  ::CloseHandle(process);
  return image;
}

// ---- 环境能力门：任何 SendInput 之前的第一道闸 ----
//
// 为什么必须有这道门（2026-11-30 现场）：这份用例的**能力探测本身**就会真注入——一条滚轮
// 加一对 Left Shift。它在无头会话里会被系统拒掉，但在用户自己的工作机上会成功：于是每跑
// 一次 `ctest`，用户当时的前台窗口就可能多出几个按键。当天 15:52:10.664 的
// `INJECTED Shift+A` 与跑 ctest 的时刻对得上，用户把它当成了产品 bug。
//
// 判据两条，任一不满足就整层不跑（连探测也不跑）：
//   ① `NYCDESK_ALLOW_INJECT=1`。注入是**运维动作**：跑测试的人必须显式声明「这台机器现在
//      可以被打字/滚动」。没声明就是零注入。
//   ② 前台窗口属于本进程。`GetForegroundWindow` 的 pid ≠ 本进程 pid 时，说明有人正在用
//      桌面，注入会落进别人的窗口；只有自己占着前台才允许（探针自己建窗口、自己打字）。
struct InjectionGate {
  bool allowed = false;
  std::string reason;  // 机器可读：no_allow_inject / foreground_owned_by_other
  std::string detail;  // 人可读：前台窗口的 pid 与映像名
};

InjectionGate QueryInjectionGate() {
  InjectionGate gate;
  const char* allow = std::getenv("NYCDESK_ALLOW_INJECT");
  if (allow == nullptr || std::string(allow) != "1") {
    gate.reason = "no_allow_inject";
    return gate;
  }
  if (HWND foreground = ::GetForegroundWindow()) {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(foreground, &pid);
    if (pid != ::GetCurrentProcessId()) {
      gate.reason = "foreground_owned_by_other";
      gate.detail = "pid=" + std::to_string(pid) + " image=" + ProcessImageName(pid);
      return gate;
    }
  }
  gate.allowed = true;
  return gate;
}

SessionProbe QuerySessionProbe() {
  SessionProbe session;
  HDESK input = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  session.input_desktop_open = input != nullptr;
  session.input_desktop_error = ::GetLastError();
  if (input != nullptr) {
    session.input_desktop = DesktopName(input);
    ::CloseDesktop(input);
  }
  session.thread_desktop = DesktopName(::GetThreadDesktop(::GetCurrentThreadId()));
  session.on_input_desktop =
      session.input_desktop_open && !session.input_desktop.empty() && session.input_desktop == session.thread_desktop;
  if (HWND foreground = ::GetForegroundWindow()) {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(foreground, &pid);
    session.foreground_image = ProcessImageName(pid);
  }
  // 大小写不敏感：进程名在不同 Windows 版本上大小写不一致（LockApp.exe / LogonUI.exe）。
  const std::string lower = [](std::string value) {
    for (char& c : value) {
      c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    }
    return value;
  }(session.foreground_image);
  session.lock_screen_foreground = lower == "lockapp.exe" || lower == "logonui.exe" || lower == "winlogon.exe";
  return session;
}

// 单条 SendInput：成功时不写 GetLastError，所以先清零，才能把「这次被拒」和上一条调用的旧错误分开。
bool SendOne(const INPUT& input, DWORD* error) {
  ::SetLastError(ERROR_SUCCESS);
  const UINT inserted = ::SendInput(1, const_cast<INPUT*>(&input), static_cast<int>(sizeof(INPUT)));
  *error = ::GetLastError();
  return inserted == 1;
}

InjectionProbe ProbeInjection() {
  InjectionProbe probe;

  INPUT move{};
  move.type = INPUT_MOUSE;
  move.mi.dwFlags = MOUSEEVENTF_MOVE;  // 零位移：不改光标位置，只走注入权限检查
  probe.mouse_move = SendOne(move, &probe.mouse_move_error);

  INPUT wheel{};
  wheel.type = INPUT_MOUSE;
  wheel.mi.dwFlags = MOUSEEVENTF_WHEEL;
  wheel.mi.mouseData = 120;  // 与第 4 层的滚轮断言同量
  probe.wheel = SendOne(wheel, &probe.wheel_error);

  // 键盘用 Left Shift：走的是同一条键盘注入通道，但不产生字符——探测不该往用户前台窗口里打字。
  INPUT keyboard{};
  keyboard.type = INPUT_KEYBOARD;
  keyboard.ki.wScan = 0x2A;
  keyboard.ki.dwFlags = KEYEVENTF_SCANCODE;
  DWORD up_error = ERROR_SUCCESS;
  const bool down = SendOne(keyboard, &probe.keyboard_error);
  keyboard.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
  const bool up = SendOne(keyboard, &up_error);
  if (down && !up) {
    probe.keyboard_error = up_error;
  }
  probe.keyboard = down && up;
  return probe;
}

// 被拒的是哪一类（用于让运维一眼看出「锁屏 / 权限 / 某一类事件被单独拦」）。
const char* RejectedClass(const InjectionProbe& probe) {
  if (!probe.mouse_move) return "mouse-move";
  if (!probe.wheel) return "wheel";
  if (!probe.keyboard) return "keyboard";
  return "none";
}

DWORD RejectedClassError(const InjectionProbe& probe) {
  if (!probe.mouse_move) return probe.mouse_move_error;
  if (!probe.wheel) return probe.wheel_error;
  if (!probe.keyboard) return probe.keyboard_error;
  return ERROR_SUCCESS;
}

const char* ExplainInjectionError(DWORD error) {
  switch (error) {
    case ERROR_SUCCESS:
      return "SendInput 返回 0 但未设错误：被 UIPI 静默丢弃（前台窗口完整性级别更高），"
             "或本线程所在桌面不是当前输入桌面";
    case ERROR_ACCESS_DENIED:
      return "ERROR_ACCESS_DENIED(5)：本会话没有输入注入权限——无交互桌面（Session 0 / 服务会话）、"
             "锁屏安全桌面，或运行在受管/隔离桌面上";
    default:
      return "SendInput 返回 0：本会话的输入注入被系统拒绝，错误码见上";
  }
}

bool SendMouseMoveRelative(int dx, int dy) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = dx;
  input.mi.dy = dy;
  input.mi.dwFlags = MOUSEEVENTF_MOVE;
  return ::SendInput(1, &input, static_cast<int>(sizeof(INPUT))) == 1;
}

bool SendWheel(short delta) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = MOUSEEVENTF_WHEEL;
  input.mi.mouseData = static_cast<DWORD>(static_cast<USHORT>(delta));
  return ::SendInput(1, &input, static_cast<int>(sizeof(INPUT))) == 1;
}

bool SendKeyScan(std::uint16_t scan_code, bool extended, bool down) {
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wScan = scan_code;
  input.ki.dwFlags = KEYEVENTF_SCANCODE;
  if (extended) {
    input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  }
  if (!down) {
    input.ki.dwFlags |= KEYEVENTF_KEYUP;
  }
  return ::SendInput(1, &input, static_cast<int>(sizeof(INPUT))) == 1;
}

Input ToWire(const LocalInputEvent& event, std::uint32_t seq) {
  Input input{};
  input.kind = event.kind;
  input.seq = seq;
  input.x_norm = event.x_norm;
  input.y_norm = event.y_norm;
  input.dx = event.dx;
  input.dy = event.dy;
  input.button = event.button;
  input.down = event.down;
  input.wheel = event.wheel;
  input.hwheel = event.hwheel;
  input.scan_code = event.scan_code;
  input.modifiers = event.modifiers;
  return input;
}

bool SameEvent(const LocalInputEvent& a, const LocalInputEvent& b) {
  // timestamp 不参与比较：wire 不携带时间戳，回放时刻是 0（见 local_input_stub.cpp）。
  return a.kind == b.kind && a.x_norm == b.x_norm && a.y_norm == b.y_norm && a.dx == b.dx && a.dy == b.dy &&
         a.button == b.button && a.down == b.down && a.wheel == b.wheel && a.hwheel == b.hwheel &&
         a.scan_code == b.scan_code &&
         a.modifiers == b.modifiers;
}

// 确定性层：不依赖系统投递的映射断言。
std::vector<LocalInputEvent> RunDeterministicLayer(LocalInputSource* source) {
  using nycdesk::protocol::MouseButton;

  Recorder recorder;
  CHECK(IsOk(source->Start(&RecordSink, &recorder)));
  CHECK(source->capturing());
  CHECK(source->Start(&RecordSink, &recorder) == Status::Busy);  // 不得静默装第二套

  // 相对移动
  const RAWMOUSE rel = MakeRelativeMouse(11, -7);
  CHECK(FeedRawMouseForTest(source, rel));
  // 绝对移动：0x8000 / 0xFFFF → 5000 / 10000
  const RAWMOUSE abs = MakeAbsoluteMouse(32768, 65535);
  CHECK(FeedRawMouseForTest(source, abs));
  // 按钮：左键按下/抬起、右键按下、X1
  const RAWMOUSE left_down = MakeMouseButtons(RI_MOUSE_LEFT_BUTTON_DOWN);
  CHECK(FeedRawMouseForTest(source, left_down));
  const RAWMOUSE left_up = MakeMouseButtons(RI_MOUSE_LEFT_BUTTON_UP);
  CHECK(FeedRawMouseForTest(source, left_up));
  const RAWMOUSE right_down = MakeMouseButtons(RI_MOUSE_RIGHT_BUTTON_DOWN);
  CHECK(FeedRawMouseForTest(source, right_down));
  const RAWMOUSE x1_down = MakeMouseButtons(RI_MOUSE_BUTTON_4_DOWN);
  CHECK(FeedRawMouseForTest(source, x1_down));
  // 滚轮：WHEEL_DELTA=120 必须原样上报
  const RAWMOUSE wheel = MakeMouseButtons(RI_MOUSE_WHEEL, 120);
  CHECK(FeedRawMouseForTest(source, wheel));
  // 横向滚轮（schema_rev 11）：Raw Input 的 usButtonData 正 = 向右转，
  // 换算回协议口径要取反（正 = 内容右移），见 wheel_axis.hpp。
  const RAWMOUSE hwheel = MakeMouseButtons(RI_MOUSE_HWHEEL, 120);
  CHECK(FeedRawMouseForTest(source, hwheel));

  // 键盘：'A'(set-1 0x1E) 按下/抬起；Home(E0 0x47) 按下/抬起；E1(Pause) 与伪键必须被拒收
  const RAWKEYBOARD key_down = MakeKeyboard(0x1E, 0, 'A');
  CHECK(FeedRawKeyboardForTest(source, key_down));
  const RAWKEYBOARD key_up = MakeKeyboard(0x1E, RI_KEY_BREAK, 'A');
  CHECK(FeedRawKeyboardForTest(source, key_up));
  const RAWKEYBOARD home_down = MakeKeyboard(0x47, RI_KEY_E0, VK_HOME);
  CHECK(FeedRawKeyboardForTest(source, home_down));
  const RAWKEYBOARD home_up = MakeKeyboard(0x47, static_cast<USHORT>(RI_KEY_E0 | RI_KEY_BREAK), VK_HOME);
  CHECK(FeedRawKeyboardForTest(source, home_up));
  const RAWKEYBOARD e1 = MakeKeyboard(0x45, RI_KEY_E1, VK_PAUSE);
  CHECK(FeedRawKeyboardForTest(source, e1));
  const RAWKEYBOARD pseudo = MakeKeyboard(0x00, 0, 0xFF);
  CHECK(FeedRawKeyboardForTest(source, pseudo));

  // 留一个键按着，验证 Stop 会把它抬起（按下集合语义）
  const RAWKEYBOARD shift_down = MakeKeyboard(0x2A, 0, VK_SHIFT);
  CHECK(FeedRawKeyboardForTest(source, shift_down));

  const std::vector<LocalInputEvent> events = Snapshot(&recorder);
  const std::uint16_t home_extended = static_cast<std::uint16_t>(0x47u | kScanCodeExtendedFlag);
  CHECK(HasMove(events, 11, -7));
  CHECK(HasAbsolute(events, 5000, 10000));
  CHECK(HasButton(events, MouseButton::Left, true));
  CHECK(HasButton(events, MouseButton::Left, false));
  CHECK(HasButton(events, MouseButton::Right, true));
  CHECK(HasButton(events, MouseButton::X1, true));
  CHECK(HasWheel(events, 120));
  CHECK(HasHWheel(events, -120));
  CHECK(HasKey(events, 0x1E, true));
  CHECK(HasKey(events, 0x1E, false));
  CHECK(HasKey(events, home_extended, true));
  CHECK(HasKey(events, home_extended, false));
  CHECK(!HasKey(events, 0x45, true));   // E1 前缀拒收
  CHECK(!HasKey(events, 0x00, true));   // 伪键拒收
  // 归一化范围：任何事件都不得越界
  for (const LocalInputEvent& event : events) {
    CHECK(event.x_norm <= 10000);
    CHECK(event.y_norm <= 10000);
  }

  // Stop：先抬起仍按着的 Shift，再发 ReleaseAll 终止标记，最后回到未捕获态。
  source->Stop();
  CHECK(!source->capturing());
  const std::vector<LocalInputEvent> after_stop = Snapshot(&recorder);
  CHECK(HasKey(after_stop, 0x2A, false));
  CHECK(!after_stop.empty() && after_stop.back().kind == InputKind::ReleaseAll);

  // Stop 幂等，且停止后再喂事件不得回调（sink 已清空）。
  source->Stop();
  source->Stop();
  const std::size_t count_after_stop = Snapshot(&recorder).size();
  CHECK(FeedRawKeyboardForTest(source, key_down));
  CHECK(Snapshot(&recorder).size() == count_after_stop);

  return events;
}

}  // namespace

int main() {
  using namespace nycdesk;
  using namespace nycdesk::media;

  // 0) 环境能力门（在任何 SendInput 之前）：先问「跑测试的人是否显式允许注入」，再问
  //    「桌面是不是别人在用」。两条都过才往下走；不过就一条事件都不发，后面几层照跑，
  //    最后以 77 退出（ctest 记 Skipped —— 见 CMakeLists 的 SKIP_RETURN_CODE）。
  const InjectionGate gate = QueryInjectionGate();
  if (gate.allowed) {
    std::printf("INJECT_GATE=ALLOWED reason=NYCDESK_ALLOW_INJECT=1 foreground=self\n");
  } else {
    std::printf("INJECT_GATE=BLOCKED reason=%s detail=%s\n", gate.reason.c_str(),
                gate.detail.empty() ? "<none>" : gate.detail.c_str());
  }

  std::string skip_reason;  // 非空 = 第 4 层无法验证
  DWORD skip_error = ERROR_SUCCESS;
  if (!gate.allowed) {
    skip_reason = "注入门未开：" + gate.reason + (gate.detail.empty() ? std::string() : "（" + gate.detail + "）");
    // 机器可读的一行，脚本与钩子日志按它对齐（reason 只有两个取值，见 InjectionGate）。
    std::printf("REAL_RAW_INPUT=SKIPPED reason=%s\n", gate.reason.c_str());
  } else {
    // 1) 会话能力探测：判据两条、顺序不能换（理由见 QuerySessionProbe 上方的注释）：先看桌面
    //    身份，再逐类试注入。锁屏的 LockApp 阶段 SendInput 会返回成功，只靠试注入会把锁屏判成
    //    可注入——NYCD-38 就是这么撞出 CHECK(injected) 硬失败的。
    //    探测失败只跳**投递层**，1~3、5 层照跑——映射/回放/状态机的回归在任何会话里都会红，
    //    不会被 SKIP 吃掉。探测成功则第 4 层一个字都不放宽。
    const SessionProbe session = QuerySessionProbe();
    std::printf("SESSION_STATE input_desktop=%s open_err=%lu thread_desktop=%s foreground=%s\n",
                session.input_desktop_open ? session.input_desktop.c_str() : "<none>", session.input_desktop_error,
                session.thread_desktop.empty() ? "<none>" : session.thread_desktop.c_str(),
                session.foreground_image.empty() ? "<none>" : session.foreground_image.c_str());

    if (!session.input_desktop_open) {
      skip_reason = "打不开当前输入桌面（OpenInputDesktop 失败）：锁屏安全桌面 / 服务会话 / 无交互桌面";
      skip_error = session.input_desktop_error;
    } else if (!session.on_input_desktop) {
      skip_reason = "本线程不在当前输入桌面上：注入会落到看不见的桌面，没人收";
    } else if (session.lock_screen_foreground) {
      skip_reason = "前台是锁屏进程（" + session.foreground_image + "）：工作站已锁屏，注入虽被收下但没人收";
    }
  }

  InjectionProbe injection;
  bool probed = false;
  if (skip_reason.empty()) {
    injection = ProbeInjection();
    probed = true;
    std::printf("INJECTION_PROBE classes mouse_move=%s wheel=%s keyboard=%s\n",
                injection.mouse_move ? "OK" : "REJECTED", injection.wheel ? "OK" : "REJECTED",
                injection.keyboard ? "OK" : "REJECTED");
    if (!injection.ok()) {
      skip_reason = std::string("注入被拒：") + RejectedClass(injection) + " 这一类过不去";
      skip_error = RejectedClassError(injection);
    }
  }
  const bool can_inject = skip_reason.empty();
  if (can_inject) {
    std::printf("INJECTION_PROBE=OK classes=mouse_move,wheel,keyboard\n");
  } else {
    if (probed) {
      std::printf("REAL_RAW_INPUT=SKIPPED reason=injection_rejected\n");
    }
    std::printf("INJECTION_PROBE=UNAVAILABLE reason=%s GetLastError=%lu rejected_class=%s\n",
                skip_reason.c_str(), skip_error, probed ? RejectedClass(injection) : "not-probed");
    if (probed) {
      std::printf("  含义：%s\n", ExplainInjectionError(skip_error));
    }
  }
  // 第 4 层是否真的验证到「注入 → Raw Input 回收」。注入被收下却一条 WM_INPUT 都没回来，
  // 同样等于这一层没验过；它和探测失败一样只影响退出码，不影响前面几层的断言。
  bool raw_input_delivered = false;

  // 1) 绝对轴归一化（纯函数）：越界夹紧、满量程映射到 10000。
  std::printf("absolute: %u %u %u %u %u\n", NormalizeAbsoluteAxisForTest(-5), NormalizeAbsoluteAxisForTest(0),
              NormalizeAbsoluteAxisForTest(32768), NormalizeAbsoluteAxisForTest(65535),
              NormalizeAbsoluteAxisForTest(70000));
  CHECK(NormalizeAbsoluteAxisForTest(-5) == 0);
  CHECK(NormalizeAbsoluteAxisForTest(0) == 0);
  CHECK(NormalizeAbsoluteAxisForTest(32768) == 5000);
  CHECK(NormalizeAbsoluteAxisForTest(65535) == 10000);
  CHECK(NormalizeAbsoluteAxisForTest(70000) == 10000);

  // 2) 确定性映射层。
  LocalInputSource* source = nullptr;
  CHECK(IsOk(CreateLocalInputSource(&source)));
  if (source == nullptr) {
    std::fprintf(stderr, "CreateLocalInputSource 失败，后续用例跳过\n");
    return 1;
  }
  const std::vector<LocalInputEvent> mapped = RunDeterministicLayer(source);

  // 3) 录制 → 回放逐条对比：证明采集到的事件能被确定性重放（wire 不含时间戳）。
  const char* recording_path = "local_input_session.rec";
  {
    std::ofstream out(recording_path, std::ios::binary | std::ios::trunc);
    CHECK(out.good());
    std::uint32_t seq = 0;
    for (const LocalInputEvent& event : mapped) {
      out << protocol::EncodeInput(ToWire(event, seq)) << "\n";
      ++seq;
    }
  }
  std::printf("recording_path=%s events=%zu\n", recording_path, mapped.size());

  LocalInputSource* scripted = nullptr;
  CHECK(IsOk(CreateScriptLocalInputSource(recording_path, &scripted)));
  if (scripted != nullptr) {
    Recorder replay;
    CHECK(IsOk(scripted->Start(&RecordSink, &replay)));
    scripted->Stop();
    const std::vector<LocalInputEvent> replayed = Snapshot(&replay);
    CHECK(replayed.size() == mapped.size());
    if (replayed.size() == mapped.size()) {
      for (std::size_t index = 0; index < replayed.size(); ++index) {
        CHECK(SameEvent(mapped[index], replayed[index]));
      }
    }
    delete scripted;
  }
  delete source;

  // 4) 真实投递层（尽力而为）：SendInput → 系统 Raw Input → 采集器。
  //    收到部分事件却不是期望集合 = 映射错误，判失败；一个都没收到 = 环境不投递，记跳过（77）。
  //    本会话没有注入权限时整层不执行——探测已在第 0 步给出结论，这里不重复试。
  if (!can_inject) {
    // 第 0 步已经打过 REAL_RAW_INPUT=SKIPPED 那一行（reason 要么是 gate 的，要么是 injection_rejected），
    // 这里不再重复，只保持「投递层没跑」这个事实在报告里可见。
  } else {
    LocalInputSource* real = nullptr;
    CHECK(IsOk(CreateLocalInputSource(&real)));
    if (real != nullptr) {
      Recorder recorder;
      CHECK(IsOk(real->Start(&RecordSink, &recorder)));
      ::SetCursorPos(400, 400);  // 避免相对移动撞到桌面边缘被裁掉
      const bool injected = SendMouseMoveRelative(11, -7) && SendWheel(120) &&
                            SendKeyScan(0x1E, false, true) && SendKeyScan(0x1E, false, false);
      CHECK(injected);
      const bool any = WaitUntil(&recorder, [](const std::vector<LocalInputEvent>& events) { return !events.empty(); },
                                 2000);
      if (!any) {
        std::printf("REAL_RAW_INPUT=SKIPPED（本会话未投递 WM_INPUT：注册成功但收不到事件）\n");
      } else {
        const bool full = WaitUntil(
            &recorder,
            [](const std::vector<LocalInputEvent>& events) {
              return HasMove(events, 11, -7) && HasWheel(events, 120) && HasKey(events, 0x1E, true) &&
                     HasKey(events, 0x1E, false);
            },
            3000);
        CHECK(full);
        // 显式打一行「这一层真的跑了」：只有探测 OK 且四条事件全回收才可能出现。
        // 运维只看这一行就能分清 SKIP（环境没给注入权限）与 OK（断言确实执行过）。
        if (full) {
          raw_input_delivered = true;
          std::printf("REAL_RAW_INPUT=OK（移动/滚轮/按键四条事件全部经 Raw Input 回收）\n");
        }
        if (!full) {
          for (const LocalInputEvent& event : Snapshot(&recorder)) {
            std::printf("  seen kind=%u dx=%d dy=%d wheel=%d scan=0x%04x down=%d\n",
                        static_cast<unsigned>(event.kind), event.dx, event.dy, static_cast<int>(event.wheel),
                        event.scan_code, event.down ? 1 : 0);
          }
        }
        real->Stop();
        const std::vector<LocalInputEvent> seen = Snapshot(&recorder);
        CHECK(!seen.empty() && seen.back().kind == InputKind::ReleaseAll);
      }
      if (real->capturing()) {
        real->Stop();
      }
      delete real;
    }
  }

  // 5) 再次 Start → ReleaseAll 的契约（ReleaseAll 必须回到未捕获态）。
  {
    LocalInputSource* again = nullptr;
    CHECK(IsOk(CreateLocalInputSource(&again)));
    if (again != nullptr) {
      Recorder recorder;
      CHECK(IsOk(again->Start(&RecordSink, &recorder)));
      const RAWKEYBOARD ctrl_down = MakeKeyboard(0x2A, 0, VK_SHIFT);
      CHECK(FeedRawKeyboardForTest(again, ctrl_down));
      CHECK(IsOk(again->ReleaseAll()));
      CHECK(!again->capturing());
      const std::vector<LocalInputEvent> after_release = Snapshot(&recorder);
      CHECK(HasKey(after_release, 0x2A, false));
      CHECK(!after_release.empty() && after_release.back().kind == InputKind::ReleaseAll);
      again->Stop();
      again->Stop();
      delete again;
    }
  }

  if (g_failures != 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
    return 1;
  }
  if (!can_inject) {
    // 退出码 77 由 CMakeLists 的 SKIP_RETURN_CODE 认作 Skipped：本会话投不到用户桌面，
    // 第 4 层无法验证；1~3、5 层已经全过（失败会先在上面返回 1，不会被这条吃掉）。
    std::fprintf(stderr,
                 "SKIPPED: local_input（能力层 1~3、5 已全部通过；第 4 层真实投递未验证：%s，"
                 "GetLastError=%lu。环境能力缺失或注入门未开，不是用例失败；要验真实投递层请先"
                 "确认没人用这台机器，再设 NYCDESK_ALLOW_INJECT=1 重跑）\n",
                 skip_reason.c_str(), skip_error);
    return 77;
  }
  if (!raw_input_delivered) {
    // 注入被系统收下、Raw Input 注册也成功，却一条 WM_INPUT 都没回来：第 4 层同样没验证到，
    // 记成 passed 会让看汇总的人以为「注入→回收」真的验过了。
    std::fprintf(stderr,
                 "SKIPPED: local_input（能力层 1~3、5 已全部通过；第 4 层注入被系统收下但本会话未投递 "
                 "WM_INPUT —— Raw Input 注册成功、一条 msg=255 都没有。属会话/桌面归属问题，不是映射缺陷）\n");
    return 77;
  }
  std::printf("PASS: local_input\n");
  return 0;
}
