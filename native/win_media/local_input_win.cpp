// W2.2 Windows 本地输入采集（Raw Input → LocalInputEvent）。
//
// 为什么用 Raw Input 而不是低级钩子（WH_MOUSE_LL/WH_KEYBOARD_LL）：
//   * 低级钩子要求消息泵在**调用线程**里运行，而且回调在系统的输入线程上下文里，
//     一旦我们处理慢了就会拖慢全局输入（用户会感觉鼠标发涩）；
//   * Raw Input 走 `WM_INPUT`，投递到我们自己的消息窗口，且 `RIDEV_INPUTSINK`
//     可以在窗口非前台时继续收（远程控制必须这样）。
//
// 三条纪律（对应真实故障）：
//   1. 坐标只上报 0..10000 归一化值，像素/DPI 换算不在平台层做（local_input.hpp 纪律 1）；
//   2. 扫描码一律走 set-1 编码 + E0 折叠成 bit 0x0100（`media/scancode.hpp` 的唯一实现），
//      **绝不**把 0xE0 当前缀字节拼进高字节 —— 那会被注入方静默理解成另一个键；
//   3. `Stop`/`ReleaseAll` 幂等，且都会先停线程、再抬起本端按下的键，最后回到未捕获态。

#include "win_internal.hpp"

#include <atomic>
#include <cstdint>
#include <future>
#include <mutex>
#include <new>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "nycdesk/input/input_pipeline.hpp"
#include "nycdesk/input/local_input.hpp"

#include "wheel_axis.hpp"
#include "nycdesk/media/scancode.hpp"

namespace nycdesk {
namespace media {
namespace detail {

namespace {

constexpr wchar_t kWindowClass[] = L"NYCDeskLocalInputRaw";
constexpr USHORT kMouseUsage = 0x02;
constexpr USHORT kKeyboardUsage = 0x06;

// 0..65535 的绝对轴 → 0..10000：四舍五入，越界夹紧。
// 注意原点：Raw Input 的绝对坐标以虚拟桌面左上角为 0（MOUSE_VIRTUAL_DESKTOP 时）。
std::uint16_t NormalizeAbsoluteAxis(std::int32_t raw_value) noexcept {
  if (raw_value <= 0) {
    return 0;
  }
  if (raw_value >= 0xFFFF) {
    return static_cast<std::uint16_t>(input::kAbsoluteNormScale);
  }
  const std::int64_t scaled = static_cast<std::int64_t>(raw_value) * input::kAbsoluteNormScale;
  return static_cast<std::uint16_t>((scaled + 0x7FFF) / 0xFFFF);
}

bool IsVirtualKeyDown(int virtual_key) noexcept {
  return (::GetAsyncKeyState(virtual_key) & 0x8000) != 0;
}

}  // namespace

class WinLocalInput final : public LocalInputSource {
 public:
  ~WinLocalInput() override { Stop(); }

  Status Start(Sink sink, void* ctx) override {
    if (sink == nullptr) {
      return Status::InvalidArgument;
    }
    if (capturing_.load(std::memory_order_acquire)) {
      return Status::Busy;  // 不得静默装第二套钩子
    }
    {
      const std::lock_guard<std::mutex> lock(sink_mutex_);
      sink_ = sink;
      ctx_ = ctx;
    }
    std::promise<Status> ready;
    std::future<Status> future = ready.get_future();
    try {
      thread_ = std::thread(&WinLocalInput::ThreadMain, this, &ready);
    } catch (...) {
      const std::lock_guard<std::mutex> lock(sink_mutex_);
      sink_ = nullptr;
      ctx_ = nullptr;
      return Status::Internal;
    }
    const Status status = future.get();
    if (!IsOk(status)) {
      if (thread_.joinable()) {
        thread_.join();
      }
      const std::lock_guard<std::mutex> lock(sink_mutex_);
      sink_ = nullptr;
      ctx_ = nullptr;
      return status;
    }
    capturing_.store(true, std::memory_order_release);
    return Status::Ok;
  }

  void Stop() override {
    if (!capturing_.exchange(false, std::memory_order_acq_rel)) {
      return;  // 幂等
    }
    StopThread();
    EmitReleaseAll();
    const std::lock_guard<std::mutex> lock(sink_mutex_);
    sink_ = nullptr;
    ctx_ = nullptr;
  }

  // 契约要求：ReleaseAll 后必须回到未捕获态，所以语义上等同 Stop + 逐个抬起。
  Status ReleaseAll() override {
    Stop();
    return Status::Ok;
  }

  bool capturing() const override { return capturing_.load(std::memory_order_acquire); }

  void OnRawInput(LPARAM lparam) {
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    const UINT got = ::GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size,
                                       sizeof(RAWINPUTHEADER));
    if (got == static_cast<UINT>(-1) || got == 0u) {
      return;
    }
    if (raw.header.dwType == RIM_TYPEMOUSE) {
      HandleMouse(raw.data.mouse);
    } else if (raw.header.dwType == RIM_TYPEKEYBOARD) {
      HandleKeyboard(raw.data.keyboard);
    }
  }

  // 测试探针入口（不经过 WM_INPUT）：见 win_internal.hpp 的说明。
  void FeedRawMouse(const RAWMOUSE& mouse) { HandleMouse(mouse); }
  void FeedRawKeyboard(const RAWKEYBOARD& keyboard) { HandleKeyboard(keyboard); }

 private:
  static void EnsureWindowClass() {
    static std::once_flag once;
    std::call_once(once, [] {
      WNDCLASSEXW wc{};
      wc.cbSize = sizeof(wc);
      wc.lpfnWndProc = &WinLocalInput::WindowProc;
      wc.hInstance = ::GetModuleHandleW(nullptr);
      wc.lpszClassName = kWindowClass;
      ::RegisterClassExW(&wc);  // 已注册（返回 0 且 ERROR_CLASS_ALREADY_EXISTS）不影响使用
    });
  }

  static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    WinLocalInput* self = nullptr;
    if (msg == WM_NCCREATE) {
      auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
      self = static_cast<WinLocalInput*>(create->lpCreateParams);
      ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
      self = reinterpret_cast<WinLocalInput*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) {
      if (msg == WM_INPUT) {
        self->OnRawInput(lparam);
      } else if (msg == WM_CLOSE) {
        ::DestroyWindow(hwnd);
        return 0;
      } else if (msg == WM_DESTROY) {
        ::PostQuitMessage(0);
        return 0;
      }
    }
    (void)wparam;
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
  }

  void ThreadMain(std::promise<Status>* ready) {
    EnsureWindowClass();
    // 必须是**顶层**隐藏窗口（WS_POPUP，从不 ShowWindow），不能是 HWND_MESSAGE 消息窗口：
    // 实测（本机 Win11 26200）消息窗口能注册成功但收不到任何 WM_INPUT，
    // 顶层窗口 + RIDEV_INPUTSINK 才能拿到全局原始输入。
    HWND hwnd = ::CreateWindowExW(0, kWindowClass, L"NYCDeskLocalInput", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), this);
    if (hwnd == nullptr) {
      ready->set_value(win::StatusFromHr(HRESULT_FROM_WIN32(::GetLastError())));
      return;
    }
    hwnd_ = hwnd;

    RAWINPUTDEVICE devices[2]{};
    devices[0].usUsagePage = 0x01;
    devices[0].usUsage = kMouseUsage;
    devices[0].dwFlags = RIDEV_INPUTSINK;
    devices[0].hwndTarget = hwnd;
    devices[1].usUsagePage = 0x01;
    devices[1].usUsage = kKeyboardUsage;
    devices[1].dwFlags = RIDEV_INPUTSINK;
    devices[1].hwndTarget = hwnd;
    if (::RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)) == FALSE) {
      const HRESULT hr = HRESULT_FROM_WIN32(::GetLastError());
      ::DestroyWindow(hwnd);
      hwnd_ = nullptr;
      ready->set_value(win::StatusFromHr(hr));
      return;
    }

    ready->set_value(Status::Ok);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
      ::TranslateMessage(&msg);
      ::DispatchMessageW(&msg);
    }

    // 注销：hwndTarget 置空 + RIDEV_REMOVE，避免窗口销毁后系统还往无效句柄投递。
    RAWINPUTDEVICE remove[2]{};
    remove[0].usUsagePage = 0x01;
    remove[0].usUsage = kMouseUsage;
    remove[0].dwFlags = RIDEV_REMOVE;
    remove[0].hwndTarget = nullptr;
    remove[1].usUsagePage = 0x01;
    remove[1].usUsage = kKeyboardUsage;
    remove[1].dwFlags = RIDEV_REMOVE;
    remove[1].hwndTarget = nullptr;
    ::RegisterRawInputDevices(remove, 2, sizeof(RAWINPUTDEVICE));
    hwnd_ = nullptr;
  }

  void StopThread() {
    if (hwnd_ != nullptr) {
      ::PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
    if (thread_.joinable()) {
      if (std::this_thread::get_id() == thread_.get_id()) {
        // 从 sink 回调里调 Stop 会走到这里：自己 join 自己必死锁，改为 detach；
        // 线程随后处理 WM_CLOSE 退出，sink 已被置空，不会再回调。
        thread_.detach();
      } else {
        thread_.join();
      }
    }
  }

  void HandleMouse(const RAWMOUSE& mouse) {
    const std::uint16_t modifiers = CurrentModifiers();

    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
      if (mouse.lLastX != 0 || mouse.lLastY != 0) {
        LocalInputEvent event{};
        event.kind = protocol::InputKind::MouseMove;
        event.x_norm = NormalizeAbsoluteAxis(static_cast<std::int32_t>(mouse.lLastX));
        event.y_norm = NormalizeAbsoluteAxis(static_cast<std::int32_t>(mouse.lLastY));
        event.modifiers = modifiers;
        event.timestamp_us = win::NowMicros();
        Emit(event);
      }
    } else if (mouse.lLastX != 0 || mouse.lLastY != 0) {
      LocalInputEvent event{};
      event.kind = protocol::InputKind::MouseMove;
      event.dx = static_cast<std::int32_t>(mouse.lLastX);
      event.dy = static_cast<std::int32_t>(mouse.lLastY);
      event.modifiers = modifiers;
      event.timestamp_us = win::NowMicros();
      Emit(event);
    }

    const USHORT flags = mouse.usButtonFlags;
    if ((flags & RI_MOUSE_LEFT_BUTTON_DOWN) != 0) {
      EmitButton(protocol::MouseButton::Left, true, modifiers);
    }
    if ((flags & RI_MOUSE_LEFT_BUTTON_UP) != 0) {
      EmitButton(protocol::MouseButton::Left, false, modifiers);
    }
    if ((flags & RI_MOUSE_RIGHT_BUTTON_DOWN) != 0) {
      EmitButton(protocol::MouseButton::Right, true, modifiers);
    }
    if ((flags & RI_MOUSE_RIGHT_BUTTON_UP) != 0) {
      EmitButton(protocol::MouseButton::Right, false, modifiers);
    }
    if ((flags & RI_MOUSE_MIDDLE_BUTTON_DOWN) != 0) {
      EmitButton(protocol::MouseButton::Middle, true, modifiers);
    }
    if ((flags & RI_MOUSE_MIDDLE_BUTTON_UP) != 0) {
      EmitButton(protocol::MouseButton::Middle, false, modifiers);
    }
    if ((flags & RI_MOUSE_BUTTON_4_DOWN) != 0) {
      EmitButton(protocol::MouseButton::X1, true, modifiers);
    }
    if ((flags & RI_MOUSE_BUTTON_4_UP) != 0) {
      EmitButton(protocol::MouseButton::X1, false, modifiers);
    }
    if ((flags & RI_MOUSE_BUTTON_5_DOWN) != 0) {
      EmitButton(protocol::MouseButton::X2, true, modifiers);
    }
    if ((flags & RI_MOUSE_BUTTON_5_UP) != 0) {
      EmitButton(protocol::MouseButton::X2, false, modifiers);
    }
    // 滚轮两轴（schema_rev 11 起横向也有字段了）。共用 kind=MouseWheel，
    // **一帧只表达一个轴**：另一个字段留 0，协议侧对「两轴同时非零」按非法帧拒收。
    // 换算（横向取反）在 wheel_axis.hpp，与注入方向共用同一条规则。
    if ((flags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)) != 0) {
      const bool horizontal = (flags & RI_MOUSE_HWHEEL) != 0;
      // usButtonData 是 USHORT 存的有符号增量；WHEEL_DELTA=120 的整数倍。
      const SHORT raw = static_cast<SHORT>(mouse.usButtonData);
      LocalInputEvent event{};
      event.kind = protocol::InputKind::MouseWheel;
      if (horizontal) {
        event.hwheel = win::HWheelWireFromRaw(raw);
      } else {
        event.wheel = win::WheelWireFromRaw(raw);
      }
      event.modifiers = modifiers;
      event.timestamp_us = win::NowMicros();
      Emit(event);
    }
  }

  void EmitButton(protocol::MouseButton button, bool down, std::uint16_t modifiers) {
    {
      const std::lock_guard<std::mutex> lock(held_mutex_);
      const int value = static_cast<int>(button);
      if (down) {
        held_buttons_.insert(value);
      } else {
        held_buttons_.erase(value);
      }
    }
    LocalInputEvent event{};
    event.kind = protocol::InputKind::MouseButton;
    event.button = button;
    event.down = down;
    event.modifiers = modifiers;
    event.timestamp_us = win::NowMicros();
    Emit(event);
  }

  void HandleKeyboard(const RAWKEYBOARD& keyboard) {
    if (keyboard.VKey == 0xFF) {
      return;  // 伪键（VK_PACKET 注入），没有物理扫描码
    }
    if ((keyboard.Flags & RI_KEY_E1) != 0) {
      return;  // E1 前缀（Pause）无法用 set-1 单字节表示，宁可不上报
    }
    ScanCode code = keyboard.MakeCode;
    if ((keyboard.Flags & RI_KEY_E0) != 0) {
      code = static_cast<ScanCode>(code | kScanCodeExtendedFlag);
    }
    if (!IsValidScanCode(code)) {
      return;
    }
    const bool down = (keyboard.Flags & RI_KEY_BREAK) == 0;
    {
      const std::lock_guard<std::mutex> lock(held_mutex_);
      if (down) {
        held_keys_.insert(code);
      } else {
        held_keys_.erase(code);
      }
    }
    LocalInputEvent event{};
    event.kind = protocol::InputKind::Key;
    event.scan_code = code;
    event.down = down;
    event.modifiers = CurrentModifiers();
    event.timestamp_us = win::NowMicros();
    Emit(event);
  }

  std::uint16_t CurrentModifiers() const {
    std::uint16_t bits = 0;
    if (IsVirtualKeyDown(VK_CONTROL)) {
      bits = static_cast<std::uint16_t>(bits | input::kInputModifierCtrl);
    }
    if (IsVirtualKeyDown(VK_SHIFT)) {
      bits = static_cast<std::uint16_t>(bits | input::kInputModifierShift);
    }
    if (IsVirtualKeyDown(VK_MENU)) {
      bits = static_cast<std::uint16_t>(bits | input::kInputModifierAlt);
    }
    if (IsVirtualKeyDown(VK_LWIN) || IsVirtualKeyDown(VK_RWIN)) {
      bits = static_cast<std::uint16_t>(bits | input::kInputModifierMeta);
    }
    return bits;
  }

  void Emit(const LocalInputEvent& event) {
    Sink sink = nullptr;
    void* ctx = nullptr;
    {
      const std::lock_guard<std::mutex> lock(sink_mutex_);
      sink = sink_;
      ctx = ctx_;
    }
    if (sink != nullptr) {
      sink(ctx, event);
    }
  }

  // 先逐个抬起本端仍按着的键/按钮，再发一条 ReleaseAll 终止标记。
  // 两种形态都保留：逐键抬起让对端状态精确，终止标记给会话层一个明确的「到此为止」。
  void EmitReleaseAll() {
    std::vector<ScanCode> keys;
    std::vector<int> buttons;
    {
      const std::lock_guard<std::mutex> lock(held_mutex_);
      keys.assign(held_keys_.begin(), held_keys_.end());
      buttons.assign(held_buttons_.begin(), held_buttons_.end());
      held_keys_.clear();
      held_buttons_.clear();
    }
    for (const ScanCode code : keys) {
      LocalInputEvent event{};
      event.kind = protocol::InputKind::Key;
      event.scan_code = code;
      event.down = false;
      event.timestamp_us = win::NowMicros();
      Emit(event);
    }
    for (const int value : buttons) {
      LocalInputEvent event{};
      event.kind = protocol::InputKind::MouseButton;
      event.button = static_cast<protocol::MouseButton>(value);
      event.down = false;
      event.timestamp_us = win::NowMicros();
      Emit(event);
    }
    LocalInputEvent marker{};
    marker.kind = protocol::InputKind::ReleaseAll;
    marker.timestamp_us = win::NowMicros();
    Emit(marker);
  }

  Sink sink_{nullptr};
  void* ctx_{nullptr};
  std::mutex sink_mutex_;
  std::atomic<bool> capturing_{false};
  HWND hwnd_{nullptr};
  std::thread thread_;
  std::mutex held_mutex_;
  std::set<ScanCode> held_keys_;
  std::set<int> held_buttons_;
};

}  // namespace detail

Status CreateLocalInputSource(LocalInputSource** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto* source = new (std::nothrow) detail::WinLocalInput();
  if (source == nullptr) {
    return Status::Internal;
  }
  *out = source;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk

// 测试探针：绝对轴归一化是纯函数，单独暴露给 ctest 覆盖（不依赖真实绝对设备）。
namespace nycdesk {
namespace media {
namespace win {

std::uint16_t NormalizeAbsoluteAxisForTest(std::int32_t raw_value) noexcept {
  return detail::NormalizeAbsoluteAxis(raw_value);
}

bool FeedRawMouseForTest(LocalInputSource* source, const RAWMOUSE& mouse) noexcept {
  auto* impl = dynamic_cast<detail::WinLocalInput*>(source);
  if (impl == nullptr) {
    return false;
  }
  impl->FeedRawMouse(mouse);
  return true;
}

bool FeedRawKeyboardForTest(LocalInputSource* source, const RAWKEYBOARD& keyboard) noexcept {
  auto* impl = dynamic_cast<detail::WinLocalInput*>(source);
  if (impl == nullptr) {
    return false;
  }
  impl->FeedRawKeyboard(keyboard);
  return true;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
