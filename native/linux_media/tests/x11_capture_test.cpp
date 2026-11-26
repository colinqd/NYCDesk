// x11_capture 套件：抓帧的像素值、区域偏移、SHM/直读两条路径与失败语义。
//
// 关键点：断言的是**具体像素值**，不是「抓到了 N 字节」。四象限四色让行/列翻转、
// 通道顺序错、抓错屏都能被三个通道同时抓出来；「不是全黑」那种断言对以上三种错全都会绿。

#include "mini_test.hpp"
#include "x11_test_env.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "x11_capture.hpp"
#include "x11_display_opener.hpp"

namespace {

using nycdesk::PixelFmt;
using nycdesk::Status;
using nycdesk::linux_media::X11CaptureBackend;
using nycdesk::linux_media::x11_test::PatternWindow;
using nycdesk::linux_media::x11_test::QueryScreenSize;
using nycdesk::linux_media::x11_test::RequireDisplay;
using nycdesk::linux_media::x11_test::ScreenSize;
using nycdesk::linux_media::x11_test::TwoMonitorFixture;
using nycdesk::media::CaptureRequest;
using nycdesk::media::FrameBuffer;

struct Rgb {
  int r;
  int g;
  int b;
};

// BGRA8：字节序 B,G,R,X（X11 的 X 通道是未使用的填充字节，不参与断言）。
Rgb ReadPixel(const FrameBuffer& frame, unsigned x, unsigned y) {
  const std::uint8_t* pixel =
      frame.data + static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4u;
  return Rgb{pixel[2], pixel[1], pixel[0]};
}

bool FrameCoversWholeScreen(const FrameBuffer& frame, const ScreenSize& screen) {
  return frame.data != nullptr && frame.width == screen.width && frame.height == screen.height &&
         frame.stride == screen.width * 4u &&
         frame.size >= static_cast<std::size_t>(frame.stride) * frame.height;
}

void CheckQuadrants(const FrameBuffer& frame, unsigned origin_x, unsigned origin_y) {
  // 图案窗口 200×100，四象限各 100×50，取每块中心（相对窗口左上角）。
  const Rgb top_left = ReadPixel(frame, origin_x + 50, origin_y + 25);
  const Rgb top_right = ReadPixel(frame, origin_x + 150, origin_y + 25);
  const Rgb bottom_left = ReadPixel(frame, origin_x + 50, origin_y + 75);
  const Rgb bottom_right = ReadPixel(frame, origin_x + 150, origin_y + 75);
  std::fprintf(stdout, "  TL=(%d,%d,%d) TR=(%d,%d,%d) BL=(%d,%d,%d) BR=(%d,%d,%d)\n", top_left.r,
               top_left.g, top_left.b, top_right.r, top_right.g, top_right.b, bottom_left.r,
               bottom_left.g, bottom_left.b, bottom_right.r, bottom_right.g, bottom_right.b);
  CHECK_EQ(top_left.r, 0xFF);
  CHECK_EQ(top_left.g, 0x00);
  CHECK_EQ(top_left.b, 0x00);
  CHECK_EQ(top_right.r, 0x00);
  CHECK_EQ(top_right.g, 0xFF);
  CHECK_EQ(top_right.b, 0x00);
  CHECK_EQ(bottom_left.r, 0x00);
  CHECK_EQ(bottom_left.g, 0x00);
  CHECK_EQ(bottom_left.b, 0xFF);
  CHECK_EQ(bottom_right.r, 0xFF);
  CHECK_EQ(bottom_right.g, 0xFF);
  CHECK_EQ(bottom_right.b, 0x00);
}

}  // namespace

TEST(x11_capture_reads_painted_pattern_via_shm) {
  if (!RequireDisplay("x11_capture_reads_painted_pattern_via_shm")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  PatternWindow window(40, 20, 200, 100, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00);
  CHECK(window.ok());
  if (!window.ok()) {
    return;
  }

  X11CaptureBackend backend(true);
  CaptureRequest request;
  request.display_id = 0;  // 0 = 主屏
  CHECK_EQ(backend.Init(request), Status::Ok);
  // Xvfb 给了 MIT-SHM，所以这条断言成立，也说明下面断的确实是 SHM 路径。
  CHECK(backend.shm_active());

  FrameBuffer frame{};
  CHECK_EQ(backend.Acquire(&frame), Status::Ok);
  std::fprintf(stdout, "  frame %ux%u stride=%u size=%zu display_id=%u\n", frame.width, frame.height,
               frame.stride, frame.size, frame.display_id);
  CHECK_EQ(frame.display_id, 1u);
  CHECK_EQ(static_cast<int>(frame.format), static_cast<int>(PixelFmt::BGRA8));
  CHECK(FrameCoversWholeScreen(frame, screen));
  if (FrameCoversWholeScreen(frame, screen)) {
    CheckQuadrants(frame, 40, 20);
  }
  // 时间戳口径是「进程内单调微秒」（common/clock.hpp），不是绝对时间：
  // 进程刚起来时它合法地等于 0，所以断言的是**两帧之间不倒退**，不是 > 0。
  const std::uint64_t first_timestamp = frame.timestamp_us;
  backend.Release(&frame);
  CHECK_EQ(frame.size, 0u);

  FrameBuffer second{};
  CHECK_EQ(backend.Acquire(&second), Status::Ok);
  std::fprintf(stdout, "  timestamp 第一帧=%llu 第二帧=%llu\n",
               static_cast<unsigned long long>(first_timestamp),
               static_cast<unsigned long long>(second.timestamp_us));
  CHECK(second.timestamp_us >= first_timestamp);
  backend.Shutdown();
}

TEST(x11_capture_fallback_without_shm_matches_shm) {
  if (!RequireDisplay("x11_capture_fallback_without_shm_matches_shm")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  PatternWindow window(40, 20, 200, 100, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00);
  CHECK(window.ok());
  if (!window.ok()) {
    return;
  }

  X11CaptureBackend backend(false);  // 强制走 XGetImage 直读
  CaptureRequest request;
  request.display_id = 0;
  CHECK_EQ(backend.Init(request), Status::Ok);
  // 退路必须真的被走到：否则这条用例和上一条跑的是同一段代码，退化路径等于没测。
  CHECK(!backend.shm_active());

  FrameBuffer frame{};
  CHECK_EQ(backend.Acquire(&frame), Status::Ok);
  CHECK(FrameCoversWholeScreen(frame, screen));
  if (FrameCoversWholeScreen(frame, screen)) {
    CheckQuadrants(frame, 40, 20);
  }
  backend.Shutdown();
}

TEST(x11_capture_reads_requested_second_monitor_region) {
  if (!RequireDisplay("x11_capture_reads_requested_second_monitor_region")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  TwoMonitorFixture fixture(screen.width, screen.height, false);
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  // 图案画在右半（第二块屏）内部；抓错屏时这块颜色不会出现在帧里。
  const int window_x = static_cast<int>(fixture.half()) + 20;
  PatternWindow window(window_x, 30, 100, 60, 0x00FFFF, 0x00FFFF, 0x00FFFF, 0x00FFFF);
  CHECK(window.ok());
  if (!window.ok()) {
    return;
  }

  X11CaptureBackend backend(true);
  CaptureRequest request;
  request.display_id = 2;
  CHECK_EQ(backend.Init(request), Status::Ok);

  FrameBuffer frame{};
  CHECK_EQ(backend.Acquire(&frame), Status::Ok);
  // 帧只覆盖第二块屏：宽度是半屏，且帧内坐标 (30,45) 对应根窗口 (half+20+10, 30+15)。
  CHECK_EQ(frame.width, fixture.half());
  CHECK_EQ(frame.height, screen.height);
  CHECK_EQ(frame.display_id, 2u);
  if (frame.data != nullptr && frame.size >= static_cast<std::size_t>(frame.stride) * frame.height) {
    const Rgb sample = ReadPixel(frame, 30, 45);
    std::fprintf(stdout, "  sample=(%d,%d,%d) 期望 (0,255,255)\n", sample.r, sample.g, sample.b);
    CHECK_EQ(sample.r, 0x00);
    CHECK_EQ(sample.g, 0xFF);
    CHECK_EQ(sample.b, 0xFF);
  }
  backend.Shutdown();
}

TEST(x11_capture_unknown_display_is_not_found) {
  if (!RequireDisplay("x11_capture_unknown_display_is_not_found")) {
    return;
  }
  X11CaptureBackend backend(true);
  CaptureRequest request;
  request.display_id = 99;  // 表里只有 1..N
  CHECK_EQ(backend.Init(request), Status::NotFound);
  CHECK(!backend.shm_active());
}

TEST(x11_capture_acquire_before_init_is_not_found) {
  // 没 Init 就 Acquire 必须是明确错误，不能返回一块 0 字节的「黑帧」让上层以为抓到了。
  X11CaptureBackend backend(true);
  FrameBuffer frame{};
  CHECK_EQ(backend.Acquire(&frame), Status::NotFound);
  CHECK_EQ(backend.Acquire(nullptr), Status::InvalidArgument);
}

TEST(x11_capture_without_display_is_io_error) {
  const char* previous = std::getenv("DISPLAY");
  const std::string saved = previous != nullptr ? std::string(previous) : std::string();
  // 负向用例要的是「真的不可用」，不是「偶发不可用」：DISPLAY 直接取消设置。
  // 同时把重试间隔压到 1ms —— 这条断言的是「最终返回 IoError」，没必要真等 1.5s。
  const char* previous_delay = std::getenv("NYCDESK_X11_OPEN_DELAY_MS");
  const std::string saved_delay = previous_delay != nullptr ? std::string(previous_delay) : std::string();
  unsetenv("DISPLAY");
  setenv("NYCDESK_X11_OPEN_DELAY_MS", "1", 1);

  X11CaptureBackend backend(true);
  CaptureRequest request;
  request.display_id = 0;
  CHECK_EQ(backend.Init(request), Status::IoError);
  CHECK(!backend.shm_active());
  backend.Shutdown();

  if (!saved.empty()) {
    setenv("DISPLAY", saved.c_str(), 1);
  }
  if (!saved_delay.empty()) {
    setenv("NYCDESK_X11_OPEN_DELAY_MS", saved_delay.c_str(), 1);
  } else {
    unsetenv("NYCDESK_X11_OPEN_DELAY_MS");
  }
}

namespace {

int g_open_calls = 0;

// 只用来判非空：OpenDisplayWithRetry 不去解引用它。
Display* FakeDisplay() { return reinterpret_cast<Display*>(static_cast<std::uintptr_t>(1)); }

// 前一次失败、之后成功 —— 模拟「登录窗口期」那种瞬时故障。
Display* OpenFailThenSucceed() { return ++g_open_calls >= 2 ? FakeDisplay() : nullptr; }

Display* OpenAlwaysFail() {
  ++g_open_calls;
  return nullptr;
}

}  // namespace

TEST(x11_capture_retries_transient_connect_failure) {
  // 「第一次失败、之后成功」在真实环境里只能靠 flake 撞上，实测 12 轮完整 CI 一次都没出现。
  // 不被执行的代码路径等于不存在，所以这里用可替换的 opener 确定性地走一遍成功分支。
  g_open_calls = 0;
  Display* display = nycdesk::linux_media::OpenDisplayWithRetry(3, 1, OpenFailThenSucceed);
  CHECK_EQ(g_open_calls, 2);
  CHECK(display != nullptr);
}

TEST(x11_capture_gives_up_after_retry_window) {
  // 每次都失败时必须停在 attempts 次并返回空（Init 据此返回 IoError），不能无限等。
  g_open_calls = 0;
  const auto start = std::chrono::steady_clock::now();
  Display* display = nycdesk::linux_media::OpenDisplayWithRetry(4, 20, OpenAlwaysFail);
  const long elapsed = static_cast<long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
          .count());
  CHECK(display == nullptr);
  CHECK_EQ(g_open_calls, 4);
  CHECK(elapsed >= 60);  // 3 个间隔 × 20ms，留调度抖动余量
}
