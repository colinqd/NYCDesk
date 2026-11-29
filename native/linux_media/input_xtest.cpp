// XTest 注入实现。所有 X 头只经 x11_internal.hpp（宏污染隔离，理由见该文件）。

#include "input_xtest.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "display_enum.hpp"
#include "x11_display_opener.hpp"
#include "keymap_evdev.hpp"
#include "x11_internal.hpp"

#include "nycdesk/input/keymap.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

// X 的 keycode 与 Linux evdev 键码相差固定 8：XKB 的 evdev 驱动就是这么建的映射
// （keycode 9 = KEY_ESC = evdev 1）。这个 8 是**协议事实**，不是巧合，所以写在这里
// 而不是每次调用处现算。
constexpr int kXKeycodeOffset = 8;
// X 的 keycode 是 8 位量（XKB 的 keycode 上限 255）。
constexpr int kXKeycodeMax = 255;

// 协议滚轮的单位：一格 = 120（与 Windows 的 WHEEL_DELTA 同口径，Android 侧也按这个发）。
constexpr std::int16_t kWireNotch = 120;

// 一个 notches 值都没有的微小增量也要**动一格**：宁可多滚一格，也不要让用户觉得
// 「滚了但没反应」。Windows 的 SendInput 会把这个小数累计起来，X11 没有累计口，
// 所以在这里向上取整到 1 格。
int NotchesFromWire(std::int16_t wire) noexcept {
  if (wire == 0) {
    return 0;
  }
  const int magnitude = (std::abs(static_cast<int>(wire)) + kWireNotch - 1) / kWireNotch;
  return wire > 0 ? magnitude : -magnitude;
}

// 协议鼠标键 → X 的按钮号。X11 的 1/2/3 是左/中/右（不是左/右/中），
// 侧键固定为 8/9（X 的 4..7 留给滚轮四向）。
int XButtonFromWire(protocol::MouseButton button) noexcept {
  switch (button) {
    case protocol::MouseButton::Left:
      return 1;
    case protocol::MouseButton::Middle:
      return 2;
    case protocol::MouseButton::Right:
      return 3;
    case protocol::MouseButton::X1:
      return 8;
    case protocol::MouseButton::X2:
      return 9;
    case protocol::MouseButton::None:
      break;
  }
  return 0;
}

// 滚轮四向：4/5 = 纵向（上/下），6/7 = 横向（左/右）。
constexpr int kWheelUp = 4;
constexpr int kWheelDown = 5;
constexpr int kWheelLeft = 6;
constexpr int kWheelRight = 7;

}  // namespace

struct XTestInputBackend::Impl {
  Display* display{nullptr};
  int screen{0};
  int root_width{0};
  int root_height{0};
  // 主屏在**根坐标**里的原点：DisplayMap 用的是「主屏 = (0,0)」的平移坐标系，
  // 注入前必须平移回来，否则主屏不在 (0,0) 的多屏布局会整体偏一个屏宽。
  std::int32_t primary_root_x{0};
  std::int32_t primary_root_y{0};
  std::vector<MonitorGeometry> monitors;
  DisplayMap map;
  std::vector<int> pressed_keys;
  std::vector<int> pressed_buttons;
  Status open_status{Status::NotFound};
  char detail[160]{"not initialized"};

  void Note(const char* text) noexcept {
    std::snprintf(detail, sizeof(detail), "%s", text == nullptr ? "" : text);
  }

  bool usable() const noexcept { return display != nullptr; }

  Status EnsureOpen() noexcept {
    if (usable()) {
      return Status::Ok;
    }
    // 未 Init 时返回 Init 的结果（而不是再去连一次）：宿主已经在启动时报过原因了，
    // 这里再连一次只会让「没有 X」变成一条每次输入都刷屏的日志。
    return open_status == Status::Ok ? Status::IoError : open_status;
  }

  // 把事件立刻送到服务端：XTest 的调用只是排队，不 flush 的话事件会等下一次
  // 协议往返才生效，表现为「鼠标动一下停一下」。
  Status Flush() noexcept {
    XFlush(display);
    if (XSync(display, False) == 0) {
      Note("XSync failed");
      return Status::IoError;
    }
    return Status::Ok;
  }

  Status FakeKey(int keycode, bool down) noexcept {
    if (XTestFakeKeyEvent(display, static_cast<unsigned int>(keycode), down ? True : False,
                          CurrentTime) == 0) {
      Note("XTestFakeKeyEvent failed");
      return Status::IoError;
    }
    return Status::Ok;
  }

  Status FakeButton(int button, bool down) noexcept {
    if (XTestFakeButtonEvent(display, static_cast<unsigned int>(button), down ? True : False,
                             CurrentTime) == 0) {
      Note("XTestFakeButtonEvent failed");
      return Status::IoError;
    }
    return Status::Ok;
  }

  // 一格滚轮 = 按下 + 抬起。X11 没有「滚轮量」，只有按钮事件。
  Status WheelNotches(int button, int notches) noexcept {
    const int count = std::abs(notches);
    for (int index = 0; index < count; ++index) {
      const Status down = FakeButton(button, true);
      if (!IsOk(down)) {
        return down;
      }
      const Status up = FakeButton(button, false);
      if (!IsOk(up)) {
        return up;
      }
    }
    return Status::Ok;
  }

  bool ButtonHeld(int button) const noexcept {
    return std::find(pressed_buttons.begin(), pressed_buttons.end(), button) != pressed_buttons.end();
  }

  bool KeyHeld(int keycode) const noexcept {
    return std::find(pressed_keys.begin(), pressed_keys.end(), keycode) != pressed_keys.end();
  }
};

XTestInputBackend::XTestInputBackend() : impl_(std::make_unique<Impl>()) {}

XTestInputBackend::~XTestInputBackend() {
  if (impl_ != nullptr && impl_->display != nullptr) {
    // 进程退出前把自己按下的键抬起来：否则用户会带着一个卡住的 Ctrl 回到桌面。
    ReleaseAll();
    XCloseDisplay(impl_->display);
    impl_->display = nullptr;
  }
}

Status XTestInputBackend::Init() {
  Impl& state = *impl_;
  if (state.display != nullptr) {
    return Status::Ok;
  }

  // 与捕获同一条入口：X server 在连接那一瞬间偶发拒绝（实测 300 次里 2 次），
  // 一次瞬时失败不该等于「这台机器不能注入」。
  Display* display = OpenDisplayWithEnvRetry();
  if (display == nullptr) {
    state.open_status = Status::IoError;
    state.Note("XOpenDisplay failed (DISPLAY 未设置或被服务端拒绝)");
    return state.open_status;
  }

  int event_base = 0;
  int error_base = 0;
  int major = 0;
  int minor = 0;
  if (XTestQueryExtension(display, &event_base, &error_base, &major, &minor) == 0) {
    XCloseDisplay(display);
    state.open_status = Status::NotSupported;
    state.Note("XTest extension missing");
    return state.open_status;
  }

  state.display = display;
  state.screen = DefaultScreen(display);
  state.root_width = DisplayWidth(display, state.screen);
  state.root_height = DisplayHeight(display, state.screen);

  state.monitors = EnumerateMonitors();
  const std::vector<DisplayInfo> displays = ToDisplayInfos(state.monitors);
  const Status mapped = state.map.SetDisplays(displays);
  if (!IsOk(mapped)) {
    state.Note("DisplayMap rejected the RandR screen table");
    XCloseDisplay(display);
    state.display = nullptr;
    state.open_status = mapped;
    return state.open_status;
  }
  for (const MonitorGeometry& monitor : state.monitors) {
    if (monitor.primary) {
      state.primary_root_x = monitor.x;
      state.primary_root_y = monitor.y;
      break;
    }
  }

  state.open_status = Status::Ok;
  char text[96] = {0};
  std::snprintf(text, sizeof(text), "xtest ok (%d.%d) root=%dx%d monitors=%zu", major, minor,
                state.root_width, state.root_height, state.monitors.size());
  state.Note(text);
  return Status::Ok;
}

bool XTestInputBackend::ready() const noexcept { return impl_ != nullptr && impl_->usable(); }

const char* XTestInputBackend::detail() const noexcept {
  return impl_ == nullptr ? "" : impl_->detail;
}

Status XTestInputBackend::MouseAbsolute(NormPoint point, std::uint32_t display_id) {
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }

  // 屏必须真实存在：请求一块不存在的屏时报 NotFound，而不是「夹到主屏」——
  // 静默回退会让「主控端选了第 2 块屏、光标却落在第 1 块」变成一个看不见的缺陷。
  if (FindMonitor(state.monitors, display_id) == nullptr) {
    return Status::NotFound;
  }
  const DisplayInfo* target = state.map.Find(display_id);
  if (target == nullptr) {
    return Status::NotFound;
  }

  const AbsPoint physical = state.map.ToPhysical(*target, point);
  int root_x = static_cast<int>(physical.x + state.primary_root_x);
  int root_y = static_cast<int>(physical.y + state.primary_root_y);
  root_x = std::clamp(root_x, 0, state.root_width > 0 ? state.root_width - 1 : 0);
  root_y = std::clamp(root_y, 0, state.root_height > 0 ? state.root_height - 1 : 0);

  if (XTestFakeMotionEvent(state.display, state.screen, root_x, root_y, CurrentTime) == 0) {
    state.Note("XTestFakeMotionEvent failed");
    return Status::IoError;
  }
  return state.Flush();
}

Status XTestInputBackend::MouseRelative(RelDelta delta) {
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }
  // 相对位移也过 DisplayMap 的换算：X11 的 scale 恒为 1.0，所以这里等价于恒等，
  // 但它保证「换一个平台有缩放时这条路径不用重写」—— 数学只有一处实现。
  const RelDelta scaled = state.map.ScaleRelative(delta.dx, delta.dy, 1.0f);
  if (XTestFakeRelativeMotionEvent(state.display, scaled.dx, scaled.dy, CurrentTime) == 0) {
    state.Note("XTestFakeRelativeMotionEvent failed");
    return Status::IoError;
  }
  return state.Flush();
}

Status XTestInputBackend::MouseButton(protocol::MouseButton button, bool down) {
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }
  const int x_button = XButtonFromWire(button);
  if (x_button == 0) {
    return Status::InvalidArgument;
  }
  // 重复按下/重复抬起不重复注入：X 会把第二次按下当成「双击的第二次按下」，
  // 而协议层已经把同一键的按下合并过了，重复只可能来自链路重放。
  if (down && state.ButtonHeld(x_button)) {
    return Status::Ok;
  }
  if (!down && !state.ButtonHeld(x_button)) {
    return Status::Ok;
  }
  const Status injected = state.FakeButton(x_button, down);
  if (!IsOk(injected)) {
    return injected;
  }
  if (down) {
    state.pressed_buttons.push_back(x_button);
  } else {
    state.pressed_buttons.erase(
        std::remove(state.pressed_buttons.begin(), state.pressed_buttons.end(), x_button),
        state.pressed_buttons.end());
  }
  return state.Flush();
}

Status XTestInputBackend::MouseWheel(std::int16_t delta) {
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }
  const int notches = NotchesFromWire(delta);
  if (notches == 0) {
    return Status::Ok;
  }
  // 协议口径：正值 = 内容下移。X 的按钮 5 是「向下滚」（内容下移），4 是向上。
  const Status injected = state.WheelNotches(notches > 0 ? kWheelDown : kWheelUp, notches);
  if (!IsOk(injected)) {
    return injected;
  }
  return state.Flush();
}

Status XTestInputBackend::MouseWheelX(std::int16_t delta) {
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }
  const int notches = NotchesFromWire(delta);
  if (notches == 0) {
    return Status::Ok;
  }
  // 协议口径：正值 = 内容右移。X 的 7 是「向右滚」（内容右移），6 是向左。
  const Status injected = state.WheelNotches(notches > 0 ? kWheelRight : kWheelLeft, notches);
  if (!IsOk(injected)) {
    return injected;
  }
  return state.Flush();
}

Status XTestInputBackend::Key(ScanCode code, bool down, Modifiers modifiers) {
  (void)modifiers;
  // 修饰键状态在这里没有用武之地：本后端只释放**自己按下**的键（pressed_keys），
  // 用户手按着的键不在表里，也就不会被误抬。这是「只抬自己按下的」那条纪律的实现。
  Impl& state = *impl_;
  const Status open = state.EnsureOpen();
  if (!IsOk(open)) {
    return open;
  }

  std::uint16_t evdev = 0;
  const Status mapped = TryScanCodeToEvdev(code, &evdev);
  if (!IsOk(mapped)) {
    return mapped;  // InvalidArgument（非法扫描码）/ NotFound（表里没有这个键）
  }
  const int keycode = static_cast<int>(evdev) + kXKeycodeOffset;
  if (keycode <= 0 || keycode > kXKeycodeMax) {
    return Status::NotSupported;
  }

  if (down && state.KeyHeld(keycode)) {
    return Status::Ok;
  }
  if (!down && !state.KeyHeld(keycode)) {
    return Status::Ok;
  }
  const Status injected = state.FakeKey(keycode, down);
  if (!IsOk(injected)) {
    return injected;
  }
  if (down) {
    state.pressed_keys.push_back(keycode);
  } else {
    state.pressed_keys.erase(std::remove(state.pressed_keys.begin(), state.pressed_keys.end(), keycode),
                             state.pressed_keys.end());
  }
  return state.Flush();
}

Status XTestInputBackend::ReleaseAll() {
  Impl& state = *impl_;
  if (state.display == nullptr) {
    // 从未建连 = 从未按下过任何键，没有残留可释放。返回 Ok 是事实而不是宽容
    // （返回 NotSupported 会让正常退出路径报「关停失败」）。
    return Status::Ok;
  }
  // 逆序释放：与按下顺序相反，组合键（Ctrl+C）松开时不会先松开 Ctrl 再送 C。
  for (auto key = state.pressed_keys.rbegin(); key != state.pressed_keys.rend(); ++key) {
    if (XTestFakeKeyEvent(state.display, static_cast<unsigned int>(*key), False, CurrentTime) == 0) {
      state.Note("ReleaseAll: XTestFakeKeyEvent failed");
      state.pressed_keys.clear();
      state.pressed_buttons.clear();
      return Status::IoError;
    }
  }
  state.pressed_keys.clear();
  for (auto button = state.pressed_buttons.rbegin(); button != state.pressed_buttons.rend(); ++button) {
    if (XTestFakeButtonEvent(state.display, static_cast<unsigned int>(*button), False, CurrentTime) == 0) {
      state.Note("ReleaseAll: XTestFakeButtonEvent failed");
      state.pressed_buttons.clear();
      return Status::IoError;
    }
  }
  state.pressed_buttons.clear();
  return state.Flush();
}

}  // namespace linux_media
}  // namespace nycdesk
