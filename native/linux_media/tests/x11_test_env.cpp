// X11 夹具实现（Xlib/RandR 只出现在这里，见 x11_test_env.hpp 的隔离理由）。

#include "x11_test_env.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "mini_test.hpp"
#include "x11_display_opener.hpp"
#include "x11_internal.hpp"

namespace nycdesk {
namespace linux_media {
namespace x11_test {

namespace {

// 夹具的连接是**搭环境**，不是断言：X 偶发拒绝连接时重试几次是合理的，
// 否则量到的是 WSLg 的稳定性，不是产品行为。断言层一条都不许重试 ——
// 产品 Init 该返回 IoError 的场景仍然一次调用一次结论。
// 夹具的窗口比产品侧短：X 真的没了时没人愿意为「搭环境」等 1.5s。
constexpr int kFixtureOpenAttempts = 3;
constexpr int kFixtureOpenDelayMs = 200;

Display* OpenForFixture() {
  return OpenDisplayWithRetry(kFixtureOpenAttempts, kFixtureOpenDelayMs,
                              []() { return XOpenDisplay(nullptr); });
}

}  // namespace

Display* OpenDisplayWithDeadFd() {
  Display* display = XOpenDisplay(nullptr);
  if (display != nullptr) {
    ::close(ConnectionNumber(display));
  }
  return display;
}

bool RequireDisplay(const char* suite) {
  const char* display = std::getenv("DISPLAY");
  const bool configured = display != nullptr && display[0] != '\0';
  bool reachable = false;
  if (configured) {
    Display* connection = OpenForFixture();
    if (connection != nullptr) {
      reachable = true;
      XCloseDisplay(connection);
    }
  }
  if (reachable) {
    return true;
  }
  if (std::getenv("NYCDESK_REQUIRE_X11") != nullptr) {
    ::nycdesk::test::Fail(__FILE__, __LINE__,
                          std::string("NYCDESK_REQUIRE_X11 已设置但 X 不可用（DISPLAY=") +
                              (configured ? display : "(未设置)") + "）");
    return false;
  }
  std::fprintf(stdout, "  SKIP %s：没有可用的 X server（DISPLAY=%s），本用例只在 X 下有意义\n", suite,
               configured ? display : "(未设置)");
  return false;
}

ScreenSize QueryScreenSize() {
  ScreenSize size;
  Display* display = OpenForFixture();
  if (display == nullptr) {
    // 这里**不许**静默返回 0×0：那会让调用方拿着"0 宽的屏"去和真实几何比较，
    // 断言的报错变成 `实际 1280，期望 0`，指向完全错误的方向（实测踩过）。
    ::nycdesk::test::Fail(__FILE__, __LINE__,
                          "QueryScreenSize：XOpenDisplay 失败（DISPLAY 不可用），几何无法取得");
    return size;
  }
  size.width = static_cast<unsigned>(DisplayWidth(display, DefaultScreen(display)));
  size.height = static_cast<unsigned>(DisplayHeight(display, DefaultScreen(display)));
  XCloseDisplay(display);
  return size;
}

bool KeycodeIsUnmapped(unsigned keycode) {
  Display* display = OpenForFixture();
  if (display == nullptr) {
    return false;
  }
  int per_code = 0;
  KeySym* row = XGetKeyboardMapping(display, static_cast<KeyCode>(keycode), 1, &per_code);
  bool unmapped = row != nullptr && per_code > 0;
  if (row != nullptr) {
    for (int index = 0; index < per_code; ++index) {
      if (row[index] != NoSymbol) {
        unmapped = false;
        break;
      }
    }
    XFree(row);
  }
  XCloseDisplay(display);
  return unmapped;
}

void PointerPosition(int* root_x, int* root_y) {
  if (root_x != nullptr) {
    *root_x = -1;
  }
  if (root_y != nullptr) {
    *root_y = -1;
  }
  Display* display = OpenForFixture();
  if (display == nullptr) {
    return;
  }
  Window root = RootWindow(display, DefaultScreen(display));
  Window returned_root = 0;
  Window child = 0;
  int window_x = 0;
  int window_y = 0;
  int x = 0;
  int y = 0;
  unsigned mask = 0;
  if (XQueryPointer(display, root, &returned_root, &child, &x, &y, &window_x, &window_y, &mask) != 0) {
    if (root_x != nullptr) {
      *root_x = x;
    }
    if (root_y != nullptr) {
      *root_y = y;
    }
  }
  XCloseDisplay(display);
}

struct EventWindow::Impl {
  Display* display{nullptr};
  Window window{0};
  unsigned width{0};
  unsigned height{0};

  ~Impl() {
    if (display == nullptr) {
      return;
    }
    if (window != 0) {
      XDestroyWindow(display, window);
      XSync(display, False);
    }
    XCloseDisplay(display);
  }

  // 取下一个事件；没有就等 10ms 再试，直到超时。返回 false = 超时。
  bool NextEvent(XEvent* out, int timeout_ms) {
    const int step_ms = 10;
    int waited = 0;
    while (waited <= timeout_ms) {
      if (XPending(display) > 0) {
        XNextEvent(display, out);
        return true;
      }
      ::usleep(static_cast<useconds_t>(step_ms) * 1000);
      waited += step_ms;
    }
    return false;
  }
};

EventWindow::EventWindow(unsigned width, unsigned height) : impl_(new Impl()) {
  Impl& state = *impl_;
  state.display = OpenForFixture();
  if (state.display == nullptr || width < 2 || height < 2) {
    return;
  }
  state.width = width;
  state.height = height;
  const int screen = DefaultScreen(state.display);
  state.window = XCreateSimpleWindow(state.display, RootWindow(state.display, screen), 0, 0, width, height,
                                     0, 0, 0);
  if (state.window == 0) {
    return;
  }
  XSetWindowAttributes attributes;
  std::memset(&attributes, 0, sizeof(attributes));
  attributes.override_redirect = True;
  attributes.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask | KeyReleaseMask;
  XChangeWindowAttributes(state.display, state.window, CWOverrideRedirect | CWEventMask, &attributes);
  XMapWindow(state.display, state.window);
  XSync(state.display, False);
}

EventWindow::~EventWindow() = default;

bool EventWindow::ok() const {
  return impl_ != nullptr && impl_->display != nullptr && impl_->window != 0;
}

void EventWindow::FocusAndCenter() {
  if (!ok()) {
    return;
  }
  Impl& state = *impl_;
  XSetInputFocus(state.display, state.window, RevertToParent, CurrentTime);
  XWarpPointer(state.display, 0, state.window, 0, 0, 0, 0, static_cast<int>(state.width / 2),
               static_cast<int>(state.height / 2));
  XSync(state.display, False);
}

bool EventWindow::WaitForButtonPress(int button, int timeout_ms) {
  if (!ok()) {
    return false;
  }
  XEvent event;
  while (impl_->NextEvent(&event, timeout_ms)) {
    if (event.type == ButtonPress && static_cast<int>(event.xbutton.button) == button) {
      return true;
    }
  }
  return false;
}

bool EventWindow::WaitForKeyPress(unsigned* keycode, char* text, std::size_t capacity, int timeout_ms) {
  if (!ok()) {
    return false;
  }
  XEvent event;
  while (impl_->NextEvent(&event, timeout_ms)) {
    if (event.type != KeyPress) {
      continue;
    }
    if (keycode != nullptr) {
      *keycode = event.xkey.keycode;
    }
    if (text != nullptr && capacity > 0) {
      char buffer[16] = {0};
      KeySym symbol = 0;
      const int written = XLookupString(&event.xkey, buffer, sizeof(buffer), &symbol, nullptr);
      const std::size_t length = written > 0 ? static_cast<std::size_t>(written) : 0;
      const std::size_t copy = length < capacity - 1 ? length : capacity - 1;
      std::memcpy(text, buffer, copy);
      text[copy] = 0;
    }
    return true;
  }
  return false;
}

bool EventWindow::KeyIsDown(unsigned keycode) {
  if (!ok() || keycode >= 256) {
    return false;
  }
  char keys[32] = {0};
  XQueryKeymap(impl_->display, keys);
  return (keys[keycode / 8] & (1 << (keycode % 8))) != 0;
}

unsigned EventWindow::width() const { return impl_ == nullptr ? 0 : impl_->width; }

unsigned EventWindow::height() const { return impl_ == nullptr ? 0 : impl_->height; }

struct PatternWindow::Impl {
  Display* display{nullptr};
  Window window{0};

  ~Impl() {
    if (display == nullptr) {
      return;
    }
    if (window != 0) {
      XDestroyWindow(display, window);
      XSync(display, False);
    }
    XCloseDisplay(display);
  }
};

PatternWindow::PatternWindow(int x, int y, unsigned width, unsigned height, unsigned long top_left,
                             unsigned long top_right, unsigned long bottom_left, unsigned long bottom_right)
    : impl_(new Impl()) {
  Impl& state = *impl_;
  state.display = OpenForFixture();
  if (state.display == nullptr || width < 2 || height < 2) {
    return;
  }
  const int screen = DefaultScreen(state.display);
  state.window = XCreateSimpleWindow(state.display, RootWindow(state.display, screen), x, y, width, height, 0, 0, 0);
  if (state.window == 0) {
    return;
  }
  XSetWindowAttributes attributes;
  std::memset(&attributes, 0, sizeof(attributes));
  attributes.override_redirect = True;
  XChangeWindowAttributes(state.display, state.window, CWOverrideRedirect, &attributes);
  XMapWindow(state.display, state.window);

  GC context = XCreateGC(state.display, state.window, 0, nullptr);
  const unsigned half_width = width / 2;
  const unsigned half_height = height / 2;
  XSetForeground(state.display, context, top_left);
  XFillRectangle(state.display, state.window, context, 0, 0, half_width, half_height);
  XSetForeground(state.display, context, top_right);
  XFillRectangle(state.display, state.window, context, static_cast<int>(half_width), 0, width - half_width,
                 half_height);
  XSetForeground(state.display, context, bottom_left);
  XFillRectangle(state.display, state.window, context, 0, static_cast<int>(half_height), half_width,
                 height - half_height);
  XSetForeground(state.display, context, bottom_right);
  XFillRectangle(state.display, state.window, context, static_cast<int>(half_width),
                 static_cast<int>(half_height), width - half_width, height - half_height);
  XFreeGC(state.display, context);

  // 图案画完必须真的落到服务端：XGetImage 之前少这一次同步，读到的是旧内容。
  XSync(state.display, False);
  usleep(50000);
}

PatternWindow::~PatternWindow() = default;

bool PatternWindow::ok() const { return impl_ != nullptr && impl_->display != nullptr && impl_->window != 0; }

struct TwoMonitorFixture::Impl {
  Display* display{nullptr};
  XRRScreenResources* resources{nullptr};
  Window root{0};
  Atom claimed_output{0};
  XRRMonitorInfo left{};
  XRRMonitorInfo right{};
  unsigned half{0};
  bool applied{false};

  ~Impl() {
    if (display == nullptr) {
      return;
    }
    if (applied) {
      XRRDeleteMonitor(display, root, left.name);
      XRRDeleteMonitor(display, root, right.name);
      XSync(display, False);
    }
    if (resources != nullptr) {
      XRRFreeScreenResources(resources);
    }
    XCloseDisplay(display);
  }
};

TwoMonitorFixture::TwoMonitorFixture(unsigned screen_width, unsigned screen_height, bool primary_on_right)
    : impl_(new Impl()) {
  Impl& state = *impl_;
  state.half = screen_width / 2;
  if (state.half == 0) {
    return;
  }
  state.display = OpenForFixture();
  if (state.display == nullptr) {
    return;
  }
  state.root = RootWindow(state.display, DefaultScreen(state.display));
  state.resources = XRRGetScreenResourcesCurrent(state.display, state.root);
  if (state.resources == nullptr || state.resources->noutput == 0) {
    return;
  }

  // 把唯一的 output 挂到主屏那块上：挂了之后服务端就不再合成「整屏 monitor」。
  state.claimed_output = state.resources->outputs[0];
  Atom* claimed = &state.claimed_output;

  state.left.name = XInternAtom(state.display, "NYCDESK-TEST-LEFT", False);
  state.left.primary = primary_on_right ? 0 : 1;
  state.left.automatic = False;
  state.left.x = 0;
  state.left.y = 0;
  state.left.width = static_cast<int>(state.half);
  state.left.height = static_cast<int>(screen_height);
  state.left.mwidth = 1;
  state.left.mheight = 1;
  state.left.noutput = primary_on_right ? 0 : 1;
  state.left.outputs = primary_on_right ? nullptr : claimed;

  state.right.name = XInternAtom(state.display, "NYCDESK-TEST-RIGHT", False);
  state.right.primary = primary_on_right ? 1 : 0;
  state.right.automatic = False;
  state.right.x = static_cast<int>(state.half);
  state.right.y = 0;
  state.right.width = static_cast<int>(state.half);
  state.right.height = static_cast<int>(screen_height);
  state.right.mwidth = 1;
  state.right.mheight = 1;
  state.right.noutput = primary_on_right ? 1 : 0;
  state.right.outputs = primary_on_right ? claimed : nullptr;

  XRRSetMonitor(state.display, state.root, &state.left);
  XRRSetMonitor(state.display, state.root, &state.right);
  XSync(state.display, False);
  state.applied = true;
}

TwoMonitorFixture::~TwoMonitorFixture() = default;

bool TwoMonitorFixture::ok() const { return impl_ != nullptr && impl_->applied; }

unsigned TwoMonitorFixture::half() const { return impl_ != nullptr ? impl_->half : 0; }

ScopedEnv::ScopedEnv(const char* name, const char* value) : name_(name == nullptr ? "" : name) {
  if (name_.empty()) {
    return;
  }
  const char* previous = std::getenv(name_.c_str());
  if (previous != nullptr) {
    saved_ = previous;
    had_value_ = true;
  }
  if (value == nullptr) {
    unsetenv(name_.c_str());
  } else {
    setenv(name_.c_str(), value, 1);
  }
}

ScopedEnv::~ScopedEnv() {
  if (name_.empty()) {
    return;
  }
  // 只还原自己动过的变量：调用方在作用域里再改同一变量时，这里仍按进入时的值还原。
  if (had_value_) {
    setenv(name_.c_str(), saved_.c_str(), 1);
  } else {
    unsetenv(name_.c_str());
  }
}

}  // namespace x11_test
}  // namespace linux_media
}  // namespace nycdesk
