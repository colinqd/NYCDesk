// xtest 套件：XTest 注入后端的「事件真的到窗口了吗」。
//
// 口径（与本仓库 NYCD-18 的教训一致）：
//   * 断言看的是 **X 服务端状态**（XQueryPointer / XQueryKeymap）与 **目标窗口收到的事件**，
//     不是 XTestFake* 的返回值 —— 后者只说明请求被服务端收下；
//   * 键盘断言必须落到**字符**（XLookupString），不能只看 keycode：keymap 不同时
//     keycode 对、字符错，只看 keycode 会得到假绿；
//   * 滚轮没有「状态」，只能用按钮事件验（4/5 = 纵向上下，6/7 = 横向左右）。

#include "mini_test.hpp"
#include "x11_test_env.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "input_xtest.hpp"
#include "platform_caps.hpp"

namespace {

using nycdesk::Modifiers;
using nycdesk::NormPoint;
using nycdesk::RelDelta;
using nycdesk::ScanCode;
using nycdesk::Status;
using nycdesk::linux_media::ProbeDetail;
using nycdesk::linux_media::ProbeXTestInjection;
using nycdesk::linux_media::XTestInputBackend;
using nycdesk::linux_media::x11_test::EventWindow;
using nycdesk::linux_media::x11_test::PointerPosition;
using nycdesk::linux_media::x11_test::QueryScreenSize;
using nycdesk::linux_media::x11_test::RequireDisplay;
using nycdesk::linux_media::x11_test::ScreenSize;
using nycdesk::protocol::MouseButton;

// set-1 扫描码（与 docs/contracts.md §4 同口径）：A=0x1E，LeftCtrl=0x1D。
constexpr ScanCode kScanA = 0x001E;
constexpr ScanCode kScanLeftCtrl = 0x001D;
// X 的 keycode = evdev + 8；A 的 evdev 是 30。
constexpr unsigned kKeycodeA = 30 + 8;
constexpr unsigned kKeycodeLeftCtrl = 29 + 8;

void RestoreDisplay(const char* value) {
  if (value == nullptr) {
    unsetenv("DISPLAY");
  } else {
    setenv("DISPLAY", value, 1);
  }
}

TEST(xtest_probe_reports_extension_and_reason) {
  if (!RequireDisplay("xtest_probe_reports_extension_and_reason")) {
    return;
  }
  CHECK_EQ(ProbeXTestInjection(), Status::Ok);
  const std::string detail = ProbeDetail();
  std::fprintf(stdout, "  probe detail: %s\n", detail.c_str());
  CHECK(detail.find("xtest") != std::string::npos);
}

TEST(xtest_absolute_motion_lands_on_requested_pixel) {
  if (!RequireDisplay("xtest_absolute_motion_lands_on_requested_pixel")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  std::fprintf(stdout, "  detail: %s\n", backend.detail());

  // 左上角：归一 (0,0) 必须落在根坐标 (0,0)（单屏布局，主屏原点就是根原点）。
  CHECK_EQ(backend.MouseAbsolute(NormPoint{0.0f, 0.0f}, 1), Status::Ok);
  int x = -1;
  int y = -1;
  PointerPosition(&x, &y);
  std::fprintf(stdout, "  (0,0) -> (%d,%d)\n", x, y);
  CHECK_EQ(x, 0);
  CHECK_EQ(y, 0);

  // 右下角：(1,1) 必须落在最后一个像素 (w-1, h-1)，不是屏外一格。
  CHECK_EQ(backend.MouseAbsolute(NormPoint{1.0f, 1.0f}, 1), Status::Ok);
  PointerPosition(&x, &y);
  std::fprintf(stdout, "  (1,1) -> (%d,%d) screen=%ux%u\n", x, y, screen.width, screen.height);
  CHECK_EQ(x, static_cast<int>(screen.width) - 1);
  CHECK_EQ(y, static_cast<int>(screen.height) - 1);

  // 中心：DisplayMap 用 (w-1) 取整，允许 ±1 的舍入差（不在这里复制一份取整实现）。
  CHECK_EQ(backend.MouseAbsolute(NormPoint{0.5f, 0.5f}, 1), Status::Ok);
  PointerPosition(&x, &y);
  const int expected_x = static_cast<int>(screen.width / 2);
  const int expected_y = static_cast<int>(screen.height / 2);
  std::fprintf(stdout, "  (0.5,0.5) -> (%d,%d) expected ~(%d,%d)\n", x, y, expected_x, expected_y);
  CHECK(std::abs(x - expected_x) <= 1);
  CHECK(std::abs(y - expected_y) <= 1);
}

TEST(xtest_relative_motion_moves_pointer_by_delta) {
  if (!RequireDisplay("xtest_relative_motion_moves_pointer_by_delta")) {
    return;
  }
  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  // 先回到屏幕中心，避免起点贴着边缘被夹住（夹住会让「位移变小」看起来像实现错误）。
  CHECK_EQ(backend.MouseAbsolute(NormPoint{0.5f, 0.5f}, 1), Status::Ok);
  int before_x = -1;
  int before_y = -1;
  PointerPosition(&before_x, &before_y);

  CHECK_EQ(backend.MouseRelative(RelDelta{40, -25}), Status::Ok);
  int after_x = -1;
  int after_y = -1;
  PointerPosition(&after_x, &after_y);
  std::fprintf(stdout, "  before=(%d,%d) after=(%d,%d)\n", before_x, before_y, after_x, after_y);
  CHECK_EQ(after_x - before_x, 40);
  CHECK_EQ(after_y - before_y, -25);
}

TEST(xtest_button_press_reaches_target_window) {
  if (!RequireDisplay("xtest_button_press_reaches_target_window")) {
    return;
  }
  EventWindow window(240, 160);
  CHECK(window.ok());
  window.FocusAndCenter();

  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  CHECK_EQ(backend.MouseButton(MouseButton::Left, true), Status::Ok);
  const bool pressed = window.WaitForButtonPress(1, 1000);
  CHECK(pressed);
  CHECK_EQ(backend.MouseButton(MouseButton::Left, false), Status::Ok);

  // 中键与右键各来一次：X 的按钮号是 1/2/3 = 左/中/右，不是 1/2/3 = 左/右/中。
  CHECK_EQ(backend.MouseButton(MouseButton::Middle, true), Status::Ok);
  CHECK(window.WaitForButtonPress(2, 1000));
  CHECK_EQ(backend.MouseButton(MouseButton::Middle, false), Status::Ok);
  CHECK_EQ(backend.MouseButton(MouseButton::Right, true), Status::Ok);
  CHECK(window.WaitForButtonPress(3, 1000));
  CHECK_EQ(backend.MouseButton(MouseButton::Right, false), Status::Ok);
}

TEST(xtest_wheel_notches_map_to_x_buttons) {
  if (!RequireDisplay("xtest_wheel_notches_map_to_x_buttons")) {
    return;
  }
  EventWindow window(240, 160);
  CHECK(window.ok());
  window.FocusAndCenter();

  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);

  // 协议正值 = 内容下移 → X 的按钮 5（向下滚）。
  CHECK_EQ(backend.MouseWheel(120), Status::Ok);
  CHECK(window.WaitForButtonPress(5, 1000));
  // 协议负值 = 内容上移 → 按钮 4。
  CHECK_EQ(backend.MouseWheel(-120), Status::Ok);
  CHECK(window.WaitForButtonPress(4, 1000));
  // 横向：正值 = 内容右移 → 按钮 7；负值 → 6。
  CHECK_EQ(backend.MouseWheelX(120), Status::Ok);
  CHECK(window.WaitForButtonPress(7, 1000));
  CHECK_EQ(backend.MouseWheelX(-120), Status::Ok);
  CHECK(window.WaitForButtonPress(6, 1000));
  // 两格 = 两个事件：一次 240 必须产生两次 ButtonPress，而不是一次。
  CHECK_EQ(backend.MouseWheel(240), Status::Ok);
  CHECK(window.WaitForButtonPress(5, 1000));
  CHECK(window.WaitForButtonPress(5, 1000));
}

TEST(xtest_key_press_delivers_character) {
  if (!RequireDisplay("xtest_key_press_delivers_character")) {
    return;
  }
  EventWindow window(240, 160);
  CHECK(window.ok());
  window.FocusAndCenter();

  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  CHECK_EQ(backend.Key(kScanA, true, Modifiers{}), Status::Ok);
  unsigned keycode = 0;
  char text[16] = {0};
  const bool arrived = window.WaitForKeyPress(&keycode, text, sizeof(text), 1000);
  CHECK(arrived);
  std::fprintf(stdout, "  keycode=%u text=\"%s\"\n", keycode, text);
  CHECK_EQ(keycode, kKeycodeA);
  // 字符才是用户看到的东西：keycode 对、字符错（布局不同）是最难查的一种。
  CHECK(std::string(text) == "a");
  CHECK_EQ(backend.Key(kScanA, false, Modifiers{}), Status::Ok);
}

TEST(xtest_release_all_lifts_pressed_keys) {
  if (!RequireDisplay("xtest_release_all_lifts_pressed_keys")) {
    return;
  }
  EventWindow window(240, 160);
  CHECK(window.ok());
  window.FocusAndCenter();

  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  CHECK_EQ(backend.Key(kScanLeftCtrl, true, Modifiers{}), Status::Ok);
  CHECK_EQ(backend.Key(kScanA, true, Modifiers{}), Status::Ok);
  CHECK(window.KeyIsDown(kKeycodeLeftCtrl));
  CHECK(window.KeyIsDown(kKeycodeA));

  CHECK_EQ(backend.ReleaseAll(), Status::Ok);
  // 服务端视角：两个键都必须已经抬起。这是「远端断开后本地卡键」的唯一判据。
  CHECK(!window.KeyIsDown(kKeycodeLeftCtrl));
  CHECK(!window.KeyIsDown(kKeycodeA));
}

TEST(xtest_rejects_invalid_and_unknown_scancodes) {
  if (!RequireDisplay("xtest_rejects_invalid_and_unknown_scancodes")) {
    return;
  }
  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  // 0xE04B 是「把 E0 前缀当高字节」的错误记法：必须拒收，不能静默注入成小键盘 4。
  CHECK_EQ(backend.Key(static_cast<ScanCode>(0xE04B), true, Modifiers{}), Status::InvalidArgument);
  // 0x0000 没有扫描码本体。
  CHECK_EQ(backend.Key(static_cast<ScanCode>(0x0000), true, Modifiers{}), Status::InvalidArgument);
  // 合法的鼠标键之外的值。
  CHECK_EQ(backend.MouseButton(MouseButton::None, true), Status::InvalidArgument);
}

TEST(xtest_unknown_display_returns_not_found) {
  if (!RequireDisplay("xtest_unknown_display_returns_not_found")) {
    return;
  }
  XTestInputBackend backend;
  CHECK_EQ(backend.Init(), Status::Ok);
  // 不存在的屏必须报 NotFound，而不是夹到主屏：静默回退会变成「选了第 2 块屏却点在第 1 块」。
  CHECK_EQ(backend.MouseAbsolute(NormPoint{0.5f, 0.5f}, 9), Status::NotFound);
}

TEST(xtest_without_display_reports_io_error) {
  const char* saved = std::getenv("DISPLAY");
  const std::string saved_copy = saved == nullptr ? std::string() : std::string(saved);
  unsetenv("DISPLAY");
  // 重试窗口压到 1 次 × 1ms：这条用例验的是「连不上就是 IoError」，不该为它白等 1.5s。
  setenv("NYCDESK_X11_OPEN_ATTEMPTS", "1", 1);
  setenv("NYCDESK_X11_OPEN_DELAY_MS", "1", 1);
  XTestInputBackend backend;
  const Status initialized = backend.Init();
  RestoreDisplay(saved == nullptr ? nullptr : saved_copy.c_str());
  unsetenv("NYCDESK_X11_OPEN_ATTEMPTS");
  unsetenv("NYCDESK_X11_OPEN_DELAY_MS");
  CHECK_EQ(initialized, Status::IoError);
  CHECK(!backend.ready());
  // 未建连时注入必须返回同一个错误，不能「报告成功但什么也没做」。
  CHECK_EQ(backend.MouseRelative(RelDelta{1, 1}), Status::IoError);
  // 没有连接就没有按下过任何键：ReleaseAll 是 Ok（事实），不是 NotSupported。
  CHECK_EQ(backend.ReleaseAll(), Status::Ok);
}

}  // namespace
