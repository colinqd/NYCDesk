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
//      跳过时打印 `REAL_RAW_INPUT=SKIPPED`，证据 README 会如实记录，不算通过。

#include "win_internal.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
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
  input.scan_code = event.scan_code;
  input.modifiers = event.modifiers;
  return input;
}

bool SameEvent(const LocalInputEvent& a, const LocalInputEvent& b) {
  // timestamp 不参与比较：wire 不携带时间戳，回放时刻是 0（见 local_input_stub.cpp）。
  return a.kind == b.kind && a.x_norm == b.x_norm && a.y_norm == b.y_norm && a.dx == b.dx && a.dy == b.dy &&
         a.button == b.button && a.down == b.down && a.wheel == b.wheel && a.scan_code == b.scan_code &&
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
  //    收到部分事件却不是期望集合 = 映射错误，判失败；一个都没收到 = 环境不投递，打印跳过。
  {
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

  if (g_failures == 0) {
    std::printf("PASS: local_input\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
