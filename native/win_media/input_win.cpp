// 输入注入后端（SendInput）。纯执行层：不认识的按键组合一律拒绝，不做「猜意图」。
//
// 四个必须踩准的点（每一个都对应一种「远端鼠标乱跑/键盘卡键」的真实故障）：
//   1. 绝对坐标分两步：先按**目标屏**把归一坐标落到该屏的物理像素（屏矩形 + 该屏尺寸），
//      再按**整块虚拟桌面**归一成 SendInput 的 0..65535。两步缺一不可：
//      * 少了第一步，被控端选第 2 块屏、主控端点内容区中间，光标会落到第 1 块屏 ——
//        因为归一坐标被摊到了整块虚拟桌面；
//      * 少了第二步（或漏了 MOUSEEVENTF_VIRTUALDESK），系统只按主屏解释 0..65535，
//        副屏在主屏左侧时虚拟原点为负，点击会整体偏移一个屏宽。
//      坐标数学在 common 的 DisplayMap（ToPhysical / ToSendInputAbsolute），本层只调用；
//   2. 相对位移不能归一化：那是「移动了多少」而不是「移到哪里」，带上 ABSOLUTE 就等于
//      把鼠标瞬移到屏幕左上角再偏移几个像素；
//   3. 键盘用扫描码（KEYEVENTF_SCANCODE）而不是虚拟键码：VK 在 AltGr/IME/键盘布局切换时
//      语义会变，扫描码是物理键位，远端看到的字符才和本地一致。扩展键（方向键/右 Ctrl/
//      Insert 等 E0 前缀键）必须加 KEYEVENTF_EXTENDEDKEY，否则方向键会被识别成小键盘数字；
//   4. 只抬自己按下的键：用户手按着 Ctrl 时，远端一个「无修饰键的字符」事件不能把本地 Ctrl
//      强制抬起 —— 所以修饰键状态只跟踪「我们自己按下的」，ReleaseAll 也只释放这批。
//
// 已知限制：UIPI。前台窗口以更高完整性级别运行时 SendInput 会被静默丢弃（返回 0，
// GetLastError 可能为 ERROR_SUCCESS）。本层把它翻成 IoError，不重试不伪装成功。

#include "win_internal.hpp"

#include "wheel_axis.hpp"

#include <imm.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "nycdesk/media/scancode.hpp"
#include "nycdesk/session/inject_gate.hpp"

namespace nycdesk {
namespace media {
namespace win {
namespace {

// ---------------------------------------------------------------------------
// 注入诊断（默认关闭，NYCDESK_INPUT_DIAG=1 打开）
// ---------------------------------------------------------------------------
// 为什么需要：SendInput 的返回值只说明「这批 INPUT 被系统收下了」，不说明它落到了
// 用户眼前的桌面上。实测里出现过「applied 计数在涨、光标一动不动、目标窗口一个字符
// 没收到」——返回 Ok 却什么也没发生。返回值本身分不出是哪一种原因，只能把注入那一刻
// 的现场一起记下来，否则只能停在「未定论」：
//   * 返回值 + GetLastError：0 = 被拒（UIPI / 输入被阻塞），非 0 = 事件已入队；
//   * 前台窗口 hwnd/pid/标题：事件去了哪个窗口（Unicode/扫描码注入走的是**焦点**窗口）；
//   * 焦点窗口 hwnd：前台窗口把焦点给了哪个子控件；
//   * 光标位置前后：鼠标事件到底有没有落到桌面上；
//   * 线程所在桌面 vs 当前输入桌面：两者不一致时 SendInput 会成功，但事件落在看不见的桌面。
// 这五项缺一项就分不清「前台不对 / 桌面不对 / 被拒」，所以一次打全。
// 开关走环境变量而不是命令行参数：这条日志每次注入一行，接进 CLI 会变成产品接口的一部分，
// 而它只是排障用的临时观测点。
constexpr int kDiagTitleBytes = 256;
constexpr int kDiagClassBytes = 128;
constexpr int kDiagDesktopBytes = 128;

bool DiagEnabled() noexcept {
  static const bool enabled = [] {
    char value[32] = "";
    const DWORD length = ::GetEnvironmentVariableA("NYCDESK_INPUT_DIAG", value,
                                                  static_cast<DWORD>(sizeof(value)));
    return length > 0 && value[0] != '\0' && value[0] != '0';
  }();
  return enabled;
}

void WideToUtf8(const wchar_t* wide, char* out, int out_size) noexcept {
  if (out == nullptr || out_size <= 0) {
    return;
  }
  out[0] = '\0';
  if (wide == nullptr) {
    return;
  }
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, out_size, nullptr, nullptr);
  if (written <= 0) {
    out[0] = '\0';
  }
}

// 窗口工作站与桌面都是「用户对象」，取名字的 API 是同一个；但 HWINSTA/HDESK 是两个不同的
// 句柄类型，所以这里收 HANDLE，调用点各自 reinterpret_cast。
void CopyUserObjectName(HANDLE object, char* out, int out_size) noexcept {
  if (out == nullptr || out_size <= 0) {
    return;
  }
  out[0] = '\0';
  if (object == nullptr) {
    return;
  }
  wchar_t wide[128] = L"";
  DWORD needed = 0;
  if (!::GetUserObjectInformationW(object, UOI_NAME, wide, sizeof(wide), &needed)) {
    return;
  }
  WideToUtf8(wide, out, out_size);
}

// 一条 INPUT 的摘要：鼠标看 dx/dy/flags，键盘看 vk/scan/flags，文本注入会一次带很多条，
// 所以只摘第一条 + count，够分辨「这是哪一次注入」。
void DescribeInput(const INPUT* inputs, UINT count, char* out, int out_size) noexcept {
  if (out == nullptr || out_size <= 0) {
    return;
  }
  if (inputs == nullptr || count == 0) {
    std::snprintf(out, static_cast<std::size_t>(out_size), "none");
    return;
  }
  const INPUT& first = inputs[0];
  if (first.type == INPUT_MOUSE) {
    std::snprintf(out, static_cast<std::size_t>(out_size), "mouse flags=0x%lX dx=%ld dy=%ld",
                  first.mi.dwFlags, first.mi.dx, first.mi.dy);
  } else if (first.type == INPUT_KEYBOARD) {
    std::snprintf(out, static_cast<std::size_t>(out_size), "key vk=0x%X scan=0x%X flags=0x%lX",
                  first.ki.wVk, first.ki.wScan, first.ki.dwFlags);
  } else {
    std::snprintf(out, static_cast<std::size_t>(out_size), "type=%lu", first.type);
  }
}

// 每次注入一行。线程桌面不会变，只在第一次打一条 banner；输入桌面会随锁屏/切换变化，
// 所以每行都打——「锁屏导致注入落在 Winlogon 桌面」正是要靠它抓的。
void LogInjection(const POINT& cursor_before, const INPUT* inputs, UINT count, UINT returned,
                  DWORD last_error) noexcept {
  POINT cursor_after{};
  ::GetCursorPos(&cursor_after);

  const HWND foreground = ::GetForegroundWindow();
  DWORD foreground_pid = 0;
  char title[kDiagTitleBytes] = "";
  char klass[kDiagClassBytes] = "";
  HWND focus = nullptr;
  if (foreground != nullptr) {
    ::GetWindowThreadProcessId(foreground, &foreground_pid);
    wchar_t wide[128] = L"";
    if (::GetWindowTextW(foreground, wide, 128) > 0) {
      WideToUtf8(wide, title, kDiagTitleBytes);
    }
    if (::GetClassNameW(foreground, wide, 128) > 0) {
      WideToUtf8(wide, klass, kDiagClassBytes);
    }
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (::GetGUIThreadInfo(0, &info)) {
      focus = info.hwndFocus;
    }
  }

  static bool banner_printed = false;
  if (!banner_printed) {
    banner_printed = true;
    char station[kDiagDesktopBytes] = "";
    char desktop[kDiagDesktopBytes] = "";
    CopyUserObjectName(reinterpret_cast<HANDLE>(::GetProcessWindowStation()), station,
                     kDiagDesktopBytes);
    CopyUserObjectName(reinterpret_cast<HANDLE>(::GetThreadDesktop(::GetCurrentThreadId())),
                     desktop, kDiagDesktopBytes);
    DWORD session = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &session);
    std::fprintf(stderr, "input_diag enabled station=\"%s\" desktop=\"%s\" session=%lu pid=%lu\n",
                 station, desktop, session, ::GetCurrentProcessId());
  }

  char input_desktop[kDiagDesktopBytes] = "";
  const HDESK opened = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (opened != nullptr) {
    CopyUserObjectName(reinterpret_cast<HANDLE>(opened), input_desktop, kDiagDesktopBytes);
    ::CloseDesktop(opened);
  } else {
    std::snprintf(input_desktop, sizeof(input_desktop), "<open_failed err=%lu>", ::GetLastError());
  }

  char event[192] = "";
  DescribeInput(inputs, count, event, sizeof(event));

  std::fprintf(stderr,
               "input_diag ev=%s count=%u ret=%u err=%lu fg=%p fg_pid=%lu fg_class=\"%s\" "
               "fg_title=\"%s\" focus=%p cursor=%ld,%ld->%ld,%ld input_desktop=\"%s\"\n",
               event, count, returned, last_error, static_cast<void*>(foreground), foreground_pid,
               klass, title, static_cast<void*>(focus), cursor_before.x, cursor_before.y,
               cursor_after.x, cursor_after.y, input_desktop);
}

// 相对位移的边界：LONG 范围内都能塞下，但超过 ±32767 的「一帧位移」一定是上层算错了
// （正常鼠标一帧最多几十像素），夹住而不是原样注入，避免光标瞬间飞出屏幕。
constexpr std::int32_t kMaxRelativeDelta = 32767;

// 屏表缓存时长。显示器布局几乎不变，但热插拔要能跟上；命中失败时还会立刻刷新一次，
// 所以这个值只决定「布局变了但 id 没变」这种情形最多晚多久生效。
constexpr std::uint64_t kDisplayRefreshIntervalMs = 2000;

std::int32_t ClampDelta(std::int32_t value) noexcept {
  if (value > kMaxRelativeDelta) {
    return kMaxRelativeDelta;
  }
  if (value < -kMaxRelativeDelta) {
    return -kMaxRelativeDelta;
  }
  return value;
}

// 只读核对（GetAsyncKeyState 不改变任何状态）：这个虚拟键现在是否仍处于按下状态。
// virtual_key == 0 表示无法核对，保守地当作「仍按下」，保证 ReleaseAll 不会漏放。
bool IsVirtualKeyStillDown(WORD virtual_key) noexcept {
  if (virtual_key == 0) {
    return true;
  }
  return (::GetAsyncKeyState(static_cast<int>(virtual_key)) & 0x8000) != 0;
}

// 扫描码 → VK 的翻译交给 MapVirtualKey：0xE000 是 MapVirtualKey 对扩展键的参数约定，
// 与协议里「bit8 = E0」是两套体系，不能混用；位规则仍只走 scancode.hpp。
bool IsScanCodeStillDown(ScanCode code) noexcept {
  UINT virtual_scancode = ScanCodeByte(code);
  if (IsExtendedScanCode(code)) {
    virtual_scancode |= 0xE000u;
  }
  const UINT virtual_key = ::MapVirtualKeyW(virtual_scancode, MAPVK_VSC_TO_VK_EX);
  return IsVirtualKeyStillDown(static_cast<WORD>(virtual_key));
}

// 注入的键落在**焦点窗口**，所以翻译字符时要用那个窗口所属线程的布局：本线程的布局是
// 进程创建时继承来的，用户切过输入法之后它就不再等于前台的实际布局。取不到就退回本线程。
HKL ForegroundKeyboardLayout() noexcept {
  const HWND foreground = ::GetForegroundWindow();
  if (foreground != nullptr) {
    const DWORD thread = ::GetWindowThreadProcessId(foreground, nullptr);
    if (thread != 0) {
      const HKL layout = ::GetKeyboardLayout(thread);
      if (layout != nullptr) {
        return layout;
      }
    }
  }
  return ::GetKeyboardLayout(0);
}

}  // namespace

WinInput::WinInput() noexcept = default;

WinInput::~WinInput() {
  // 析构必须兜底：会话异常结束时若还有按下的键，本地会一直「粘住」某个键
  // （用户表现为键盘失灵，只能重新插拔）。这里静默释放，错误已经无法上报。
  const Status status = ReleaseAll();
  (void)status;
}

// 注入环境闸门（2026-11-30 事故后定）：Windows 平台层的**任何**注入都必须显式 NYCDESK_ALLOW_INJECT=1。
//
// 为什么闸门放在这个最底层函数：host、各测试夹具、将来任何调用方都从这一点过；放在 CLI 层
// 只保护一条入口，而事故恰恰是「我以为那个入口没开注入」。事故经过：本机跑压测时宿主带着
// 真实注入后端起来，客户端发的一条输入落进了用户当时的焦点窗口（Chrome），他看到屏幕上
// 自己冒出一个 a。压测不该有注入能力。
//
// 判定本身在 common（`session::AllowInjectEnv`）：这里只调用它，不另写一份判断。
// 宿主与客户端的回放路径 2026-12-01 起不再判它（只认 --allow-input）；客户端那条
// `--input-selftest` 也同一天整条删除（它才是往真实前台窗口打 `A` 的入口）。

Status WinInput::Send(const INPUT* inputs, UINT count) noexcept {
  if (inputs == nullptr || count == 0) {
    return Status::InvalidArgument;
  }
  if (!nycdesk::session::AllowInjectEnv()) {
    // 只报一次：注入热路径上逐次刷屏会把真正的首因埋掉。
    static bool reported = false;
    if (!reported) {
      reported = true;
      std::fprintf(stderr,
                   "input_injection=gated reason=no-allow-inject-env（需要 NYCDESK_ALLOW_INJECT=1）\n");
      std::fflush(stderr);
    }
    return Status::NotSupported;
  }
  // 诊断关闭时只多一次静态 bool 判断：这条路径是输入热路径，不能为了日志改变行为。
  const bool diag = DiagEnabled();
  POINT cursor_before{};
  if (diag) {
    ::GetCursorPos(&cursor_before);
    // SendInput 成功时不写 GetLastError，先清零才能把「被拒」和「上一条调用的旧错误」分开。
    ::SetLastError(ERROR_SUCCESS);
  }
  const UINT sent = ::SendInput(count, const_cast<INPUT*>(inputs), sizeof(INPUT));
  if (diag) {
    LogInjection(cursor_before, inputs, count, sent, ::GetLastError());
  }
  if (sent != count) {
    return Status::IoError;
  }
  return Status::Ok;
}

Status WinInput::SyncModifier(bool want, bool* held, WORD virtual_key) noexcept {
  if (held == nullptr) {
    return Status::InvalidArgument;
  }
  if (want == *held) {
    return Status::Ok;
  }
  if (!want && !IsVirtualKeyStillDown(virtual_key)) {
    // 只读核对：系统已经认为这个修饰键不在按下（注入被 UIPI 丢弃，或已被别的路径释放），
    // 就不再补一个多余的 KEYUP；本地记录照样清掉。这里绝不碰「用户自己按着、我们没按过」的键。
    *held = false;
    return Status::Ok;
  }
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = virtual_key;
  input.ki.wScan = 0;
  input.ki.dwFlags = want ? 0 : KEYEVENTF_KEYUP;
  const Status status = Send(&input, 1);
  if (IsOk(status)) {
    *held = want;
  }
  return status;
}

void WinInput::RefreshDisplays() {
  displays_refreshed_at_ms_ = ::GetTickCount64();
  const std::vector<DisplayInfo> displays = ToDisplayInfos(EnumerateMonitors());

  // 镜像（复制显示）下两块屏矩形完全相同，DisplayMap 会以「重叠」拒绝整张表。
  // 先按矩形去重：镜像的两块屏像素完全一致，保留哪块都指向同一区域。
  std::vector<DisplayInfo> unique;
  unique.reserve(displays.size());
  for (const DisplayInfo& display : displays) {
    bool duplicate = false;
    for (const DisplayInfo& kept : unique) {
      if (kept.x == display.x && kept.y == display.y && kept.width == display.width &&
          kept.height == display.height) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      unique.push_back(display);
    }
  }
  if (!unique.empty() && display_map_.SetDisplays(unique) == Status::Ok) {
    return;
  }

  // 枚举失败或布局异常（重叠）→ 退化成「整块虚拟桌面当作一块屏」：
  // 这是接多屏映射之前的行为，宁可粗也不能注入不出去。
  DisplayInfo whole{};
  whole.id = 0;
  whole.primary = true;
  whole.x = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
  whole.y = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
  whole.width = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXVIRTUALSCREEN));
  whole.height = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYVIRTUALSCREEN));
  display_map_.SetDisplays({whole});
}

Status WinInput::MouseAbsolute(NormPoint point, std::uint32_t display_id) {
  const std::uint64_t now_ms = ::GetTickCount64();
  if (display_map_.size() == 0 || now_ms - displays_refreshed_at_ms_ >= kDisplayRefreshIntervalMs) {
    RefreshDisplays();
  }
  if (display_map_.size() == 0) {
    return Status::Internal;  // 没有任何桌面（无会话/无显示器）
  }

  const DisplayInfo* target = display_map_.Find(display_id);
  if (target == nullptr) {
    // 表里没有这块屏：可能是刚插上的屏，刷新一次再试；仍没有就交给策略层回退。
    RefreshDisplays();
    target = display_map_.Find(display_id);
    if (target == nullptr) {
      return Status::NotFound;
    }
  }

  // 归一坐标 → 该屏的物理像素 → 虚拟桌面归一（SendInput 的 0..65535）。
  // 分两步而不是一步：中间那步是物理像素，负坐标屏（左侧副屏）只有先落到像素
  // 才能算出正确的虚拟桌面比例。
  const AbsPoint pixel = display_map_.ToPhysical(*target, point);
  const NormPoint absolute = display_map_.ToSendInputAbsolute(pixel);

  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = static_cast<LONG>(absolute.u);
  input.mi.dy = static_cast<LONG>(absolute.v);
  // 三个 flag 缺一不可：MOVE 是动作，ABSOLUTE 表示坐标是比例值，VIRTUALDESK 表示
  // 这块 0..65535 的坐标系是**整个虚拟桌面**（含负坐标副屏）。
  input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  input.mi.mouseData = 0;
  return Send(&input, 1);
}

Status WinInput::MouseRelative(RelDelta delta) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = static_cast<LONG>(ClampDelta(delta.dx));
  input.mi.dy = static_cast<LONG>(ClampDelta(delta.dy));
  // 只用 MOUSEEVENTF_MOVE：相对模式绝不能带 ABSOLUTE/VIRTUALDESK（见文件头第 2 条）。
  // ⚠ 此处不做 DPI 换算：物理像素增量 → 96dpi 逻辑增量的换算在
  //   native/common/display_map.cpp 的 ScaleRelative（带误差扩散），本层只负责注入。
  input.mi.dwFlags = MOUSEEVENTF_MOVE;
  input.mi.mouseData = 0;
  return Send(&input, 1);
}

Status WinInput::MouseButton(protocol::MouseButton button, bool down) {
  DWORD flag = 0;
  DWORD extra = 0;
  bool* state = nullptr;

  switch (button) {
    case MouseButton::Left:
      flag = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
      state = &left_down_;
      break;
    case MouseButton::Right:
      flag = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
      state = &right_down_;
      break;
    case MouseButton::Middle:
      flag = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
      state = &middle_down_;
      break;
    case MouseButton::X1:
      flag = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
      extra = XBUTTON1;
      state = &x1_down_;
      break;
    case MouseButton::X2:
      flag = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
      extra = XBUTTON2;
      state = &x2_down_;
      break;
    default:
      return Status::InvalidArgument;
  }

  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = flag;
  input.mi.mouseData = extra;
  const Status status = Send(&input, 1);
  if (IsOk(status) && state != nullptr) {
    *state = down;
  }
  return status;
}

Status WinInput::MouseWheel(std::int16_t delta) {
  if (delta == 0) {
    return Status::InvalidArgument;  // 0 滚动等于没滚，但会白占一次注入，直接拒绝
  }
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = MOUSEEVENTF_WHEEL;
  // mouseData 是 DWORD 但语义是 **有符号** 的 WHEEL_DELTA 倍数：
  // 负数必须先符号扩展到 LONG 再转 DWORD，否则向上滚动会被当成 +65280。
  // 符号换算本身在 wheel_axis.hpp（纵向同向、横向取反），这里只负责注入。
  input.mi.mouseData = static_cast<DWORD>(static_cast<LONG>(WheelMouseDataFromWire(delta)));
  return Send(&input, 1);
}

Status WinInput::MouseWheelX(std::int16_t delta) {
  if (delta == 0) {
    return Status::InvalidArgument;
  }
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = MOUSEEVENTF_HWHEEL;
  // 横向必须取反：协议正值 = 内容右移，而 HWHEEL 的 mouseData 正值 = 向右滚 = 内容左移。
  // 这一处取反是**唯一**的一次，Android 侧发的是手指位移方向，不要再反。
  input.mi.mouseData = static_cast<DWORD>(static_cast<LONG>(HWheelMouseDataFromWire(delta)));
  return Send(&input, 1);
}

Status WinInput::Key(ScanCode code, bool down, Modifiers modifiers) {
  // 约定见 docs/contracts.md §4，规则的唯一实现在 nycdesk/media/scancode.hpp：
  //   低字节 = PC 扫描码（set 1），bit8 = E0 前缀标志，其余位必须为 0。
  //   Left = 0x4B | kScancodeExtendedBit = 0x014B（**不是** 0xE04B：E0 是前缀字节，这里折叠成一位）。
  // 收下 0xE04B / 0xE11C / 0x024B 这类「按 E0 前缀字节编码」或高位乱填的值，会把它们静默注入成
  // 小键盘 4 / 小键盘回车 / 另一个键 —— 宁可拒收（裁决 C：宁可拒收也不要静默注入）。
  if (!IsValidScanCode(code)) {
    return Status::InvalidArgument;
  }
  const WORD scan = static_cast<WORD>(ScanCodeByte(code));
  const bool extended = IsExtendedScanCode(code);

  // 先把修饰键状态同步成对端声明的样子，再发键本身：
  // 顺序反了会出一帧「大写字母没有 Shift」的抖动（远端看到小写，随后才变大写）。
  Status status = SyncModifier(modifiers.ctrl, &ctrl_held_, VK_LCONTROL);
  if (!IsOk(status)) {
    return status;
  }
  status = SyncModifier(modifiers.shift, &shift_held_, VK_LSHIFT);
  if (!IsOk(status)) {
    return status;
  }
  status = SyncModifier(modifiers.alt, &alt_held_, VK_LMENU);
  if (!IsOk(status)) {
    return status;
  }
  status = SyncModifier(modifiers.meta, &meta_held_, VK_LWIN);
  if (!IsOk(status)) {
    return status;
  }

  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = 0;  // 用扫描码注入时 wVk 必须留空，否则系统优先按虚拟键解释
  input.ki.wScan = scan;
  input.ki.dwFlags = KEYEVENTF_SCANCODE;
  if (extended) {
    input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  }
  if (!down) {
    input.ki.dwFlags |= KEYEVENTF_KEYUP;
  }

  status = Send(&input, 1);
  if (!IsOk(status)) {
    return status;
  }

  if (down) {
    if (std::find(pressed_keys_.begin(), pressed_keys_.end(), code) == pressed_keys_.end()) {
      pressed_keys_.push_back(code);
    }
  } else {
    pressed_keys_.erase(std::remove(pressed_keys_.begin(), pressed_keys_.end(), code), pressed_keys_.end());
  }
  return Status::Ok;
}

bool WinInput::KeyProducesCharacter(ScanCode code, Modifiers modifiers) {
  if (!IsValidScanCode(code)) {
    return false;
  }
  UINT virtual_scancode = ScanCodeByte(code);
  if (IsExtendedScanCode(code)) {
    virtual_scancode |= 0xE000u;
  }
  const UINT virtual_key = ::MapVirtualKeyW(virtual_scancode, MAPVK_VSC_TO_VK_EX);
  if (virtual_key == 0) {
    return false;  // 这个布局里没有这个扫描码：注入出去也不会出字符
  }

  const HKL layout = ForegroundKeyboardLayout();
  // 前台挂着输入法时一律按「说不准」处理：注入的键会先被 IME 的组合缓冲接走，此刻不出
  // WM_CHAR，字符要等用户选词时才上屏。这时若把文本那一份判成重复丢掉，就是吞用户的字。
  if (::ImmIsIME(layout) != FALSE) {
    return false;
  }

  // 修饰键按**本次事件声明**的状态置位；锁定键（CapsLock/NumLock）与其余位沿用本线程
  // 当前状态 —— ToUnicodeEx 的翻译受它们影响，而协议不携带它们。
  BYTE key_state[256] = {};
  ::GetKeyboardState(key_state);
  const auto set = [&key_state](int virtual_key_state, bool down) {
    key_state[virtual_key_state] = down ? 0x80 : 0;
  };
  set(VK_SHIFT, modifiers.shift);
  set(VK_CONTROL, modifiers.ctrl);
  set(VK_MENU, modifiers.alt);
  // 左右分开的那几项也要跟着走：某些布局按 VK_LSHIFT/VK_RCONTROL 判断状态。
  set(VK_LSHIFT, modifiers.shift);
  set(VK_RSHIFT, false);
  set(VK_LCONTROL, modifiers.ctrl);
  set(VK_RCONTROL, false);
  set(VK_LMENU, modifiers.alt);
  set(VK_RMENU, false);
  set(VK_LWIN, modifiers.meta);
  set(VK_RWIN, false);

  wchar_t produced[8] = {};
  // 返回值 < 0 是死键（在等第二个键），0 是「不产字符」。两者都按「还没产出字符」处理：
  // 死键组合出来的那个字符只存在文本通道里，丢掉那一份就等于吞字。
  //
  // 副作用：ToUnicodeEx 会改写**本线程**的死键缓冲。宿主 worker 线程自己从不打字，
  // 而注入落在前台窗口的输入队列里，所以这条副作用碰不到用户。
  const int count = ::ToUnicodeEx(virtual_key, static_cast<UINT>(ScanCodeByte(code)), key_state,
                                  produced, static_cast<int>(std::size(produced)), 0, layout);
  return count > 0;
}

Status WinInput::Text(std::string_view utf8) {
  if (utf8.empty()) {
    return Status::InvalidArgument;  // 空串等于没输入，但要占一次注入，直接拒绝
  }

  // UTF-8 → UTF-16：SendInput 的 KEYEVENTF_UNICODE 只认 UTF-16 码元，
  // 且**必须逐个码元成对发送**（每个码元一个 down + 一个 up）。
  // 代理对（emoji、扩展区汉字，如 U+20000 以上）在 UTF-16 里占两个码元，
  // 不能当成一个字符合并——合并后 wScan 溢出成低 16 位，远端会看到乱码。
  // 也不能把代理对拆到两次 Text() 调用里：这里一次性转换，保证成对。
  const int needed = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) {
    // MB_ERR_INVALID_CHARS：非法 UTF-8 字节序列直接拒收，不猜、不替换成 U+FFFD。
    // 静默替换会让用户看到一串问号却不知道是编码坏了，比失败更糟（裁决 C 同款思路）。
    return Status::InvalidArgument;
  }
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  const int converted = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                             static_cast<int>(utf8.size()), wide.data(), needed);
  if (converted != needed) {
    return Status::Internal;
  }

  // 逐码元构造 INPUT。一次性 SendInput 整批发送的原因：
  //   分批发送会在两次调用之间被其他线程的输入插入，导致字符顺序错乱
  //   （典型症状：打「你好」出现「好你」）。整批发送由系统保证原子顺序。
  // 内存上限：max_message_bytes 是 1 MiB，UTF-8 最坏 4 字节/字符 → 最多 1M 码元，
  // 每码元 2 条 INPUT（down+up），每条 INPUT 在 x64 上是 40 字节 → 最多约 80 MB。
  // 为避免恶意/异常大包撑爆内存，这里设一个显式上限：
  constexpr std::size_t kMaxCodeUnits = 4096;  // 4096 码元 ≈ 一屏文本，足够正常输入
  if (wide.size() > kMaxCodeUnits) {
    return Status::InvalidArgument;
  }

  std::vector<INPUT> inputs;
  inputs.resize(wide.size() * 2);
  for (std::size_t index = 0; index < wide.size(); ++index) {
    const wchar_t unit = wide[index];
    // down
    INPUT& down_input = inputs[index * 2];
    down_input.type = INPUT_KEYBOARD;
    down_input.ki.wVk = 0;  // Unicode 模式下 wVk 必须留空
    down_input.ki.wScan = static_cast<WORD>(unit);
    down_input.ki.dwFlags = KEYEVENTF_UNICODE;
    // up
    INPUT& up_input = inputs[index * 2 + 1];
    up_input.type = INPUT_KEYBOARD;
    up_input.ki.wVk = 0;
    up_input.ki.wScan = static_cast<WORD>(unit);
    up_input.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
  }

  return Send(inputs.data(), static_cast<UINT>(inputs.size()));
}

Status WinInput::ReleaseAll() {
  Status result = Status::Ok;

  // 1) 松开所有按键（倒序：后按的先松，避免「同时按下 A、Shift 再松 Shift」这类顺序问题）
  for (auto it = pressed_keys_.rbegin(); it != pressed_keys_.rend(); ++it) {
    const ScanCode code = *it;
    // 只读核对：按下状态已不存在（注入没生效 / 已被释放）就不再补 KEYUP。
    // 队列里只有「本实例按下过」的键，用户自己按着而我们从没按过的键不会被释放。
    if (!IsScanCodeStillDown(code)) {
      continue;
    }
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0;
    // 这里不再自己做位运算：用 scancode.hpp 的同一个取字节/判扩展函数，
    // 免得「Key 与 ReleaseAll 的位规则各写一遍」——松键时用错位规则会留下卡键。
    input.ki.wScan = static_cast<WORD>(ScanCodeByte(code));
    input.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    if (IsExtendedScanCode(code)) {
      input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    const Status status = Send(&input, 1);
    if (!IsOk(status) && IsOk(result)) {
      result = status;
    }
  }
  pressed_keys_.clear();

  // 2) 松开鼠标按键（同上：只释放本实例按下过的，注入状态已抬起的跳过）
  const protocol::MouseButton buttons[] = {protocol::MouseButton::Left, protocol::MouseButton::Right,
                                          protocol::MouseButton::Middle, protocol::MouseButton::X1,
                                          protocol::MouseButton::X2};
  const WORD button_keys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
  bool* states[] = {&left_down_, &right_down_, &middle_down_, &x1_down_, &x2_down_};
  for (std::size_t index = 0; index < std::size(buttons); ++index) {
    if (states[index] != nullptr && *states[index]) {
      if (!IsVirtualKeyStillDown(button_keys[index])) {
        *states[index] = false;  // 系统已认为抬起：同步记录，不发多余事件
        continue;
      }
      const Status status = MouseButton(buttons[index], false);
      if (!IsOk(status) && IsOk(result)) {
        result = status;
      }
    }
  }

  // 3) 松开我们自己按下的修饰键
  const Status ctrl = SyncModifier(false, &ctrl_held_, VK_LCONTROL);
  const Status shift = SyncModifier(false, &shift_held_, VK_LSHIFT);
  const Status alt = SyncModifier(false, &alt_held_, VK_LMENU);
  const Status meta = SyncModifier(false, &meta_held_, VK_LWIN);
  if (IsOk(result)) {
    if (!IsOk(ctrl)) {
      result = ctrl;
    } else if (!IsOk(shift)) {
      result = shift;
    } else if (!IsOk(alt)) {
      result = alt;
    } else if (!IsOk(meta)) {
      result = meta;
    }
  }
  return result;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
