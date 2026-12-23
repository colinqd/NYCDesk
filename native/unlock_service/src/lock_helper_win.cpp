// 会话内锁屏助手：唯一能看见并操作 Winlogon 安全桌面的进程。
//
// 它由 SYSTEM 服务用 CreateProcessAsUser 投放进交互会话，落地在 winsta0\default，
// 然后自己 OpenInputDesktop 跟到**当前输入桌面**（锁屏壁纸态是 Default、口令框态是
// Winlogon —— 由系统决定，本进程不假设；NYCD-321 的 share=lost 就是假设成 Winlogon
// 之后桌面名一变就退出）。采集走 GDI
// BitBlt（DXGI 的复制会话绑定在创建时的桌面上，切不到安全桌面），输入走 SendInput
// （SendInput 作用在**调用线程**的桌面上，所以采集与注入必须同一条线程）。
//
// 三条不许越过的线：
//   1. **只有锁屏时才注入**：每一批输入之前都复核会话锁状态（session_lock_win.cpp 那一份）。
//      UAC 的安全桌面也叫 Winlogon，但它出现时会话不是锁定态，这一条把它挡在外面。
//   2. **宿主消失就退出**：共享段里有宿主心跳；超过 5s 没更新就收工，绝不留一个在锁屏
//      桌面上持续 BitBlt 的 SYSTEM 进程。
//   3. **不打印任何输入内容**：日志只有桌面名、尺寸、错误码与计数。

#include "win_detail.hpp"

#include "nycdesk/unlock/desktop_dup.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/inject_slot_win.hpp"
#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/secure_capture.hpp"
#include "nycdesk/unlock/secure_window_win.hpp"

#include <windows.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace nycdesk {
namespace unlock {
namespace {

// 合成路径（DDA / PrintWindow）出来的帧低于这个亮度就当「没拿到」，退回下一条路径。
// 与宿主侧 capture_black 的阈值同一口径：真机解锁界面的实测亮度是 35.3，纯黑是 0.0。
constexpr double kMinCompositedLuma = 8.0;

// DDA 初始化失败后的重试间隔：D3D11 设备创建是毫秒级的，每拍重试会把采集循环拖垮。
constexpr ULONGLONG kDupInitRetryMs = 1000;

constexpr DWORD kFrameIntervalMs = 66;  // 15fps：登录界面是静态的，足够跟手又不烧 CPU
// 掀幕布之后等界面画完再点第二下：锁屏界面重绘是本地操作，600ms 够它把密码框画出来。
constexpr DWORD kAdvanceSettleMs = 600;
// 解锁退出后心跳再撑多久：宿主确认解锁要等 3 秒（过滤切桌面造成的假解锁事件），
// 这 3 秒里助手若立刻停心跳，宿主会把正常解锁判成 helper_stale / acquire_fault。
// 5 秒 = 3 秒确认窗口 + 余量；宿主 Stop() 会提前置 stop_event 让助手立刻退出。
constexpr ULONGLONG kUnlockHeartbeatGraceMs = 5000;
// 推进失败后的重试间隔与次数上限：失败一次就放弃会让界面永远停在壁纸屏
// （2026-12-22 11:24 现场：`ok=0 err=5` 之后再也没有第二次推进，`.7` 冻在壁纸上）。
constexpr DWORD kAdvanceRetryMs = 500;
constexpr std::uint32_t kAdvanceMaxAttempts = 20;
// 全黑帧判据：标准差低于这个值就是「整屏一个颜色」。真实锁屏（头像 + 文字 + 按钮）
// 实测标准差在 20 以上，全黑帧接近 0 —— 两者差一个数量级，不会混。
constexpr double kBlackFrameSpread = 3.0;
// 连续多少拍全黑才判定「这条采集路真的拿不到内容」：单拍可能是切换瞬间。
constexpr std::uint32_t kBlackFrameLimit = 10;
// 静止画面下强制发帧的间隔（见 PublishFrame 的 force）。
constexpr ULONGLONG kForcePublishMs = 2000;
// 空闲抑制的间隔。Windows 的锁屏空闲超时约 4 分钟，60 秒一次留足余量。
constexpr ULONGLONG kKeepAliveMs = 60000;
// 「退回壁纸屏」的亮度判据：密码框那一屏与壁纸屏的整屏平均亮度差远超这个值。
constexpr double kStageLumaDelta = 8.0;
constexpr DWORD kDesktopCheckEvery = 8;
constexpr DWORD kLockCheckEvery = 16;
constexpr ULONGLONG kBindTimeoutMs = 6000;

struct Share {
  HANDLE mapping{nullptr};
  LockShareHeader* header{nullptr};
  std::uint8_t* base{nullptr};
  HANDLE frame_event{nullptr};
  HANDLE input_event{nullptr};
  HANDLE stop_event{nullptr};
  HANDLE ready_event{nullptr};
  LockShareLayout layout{};
  LockInputRecord* ring{nullptr};
  std::uint8_t* frames{nullptr};
  std::uint32_t max_width{0};
  std::uint32_t max_height{0};
};

// 两条通道同时写（与 helper_win.cpp 同一口径）：OutputDebugStringA 只在调试器会话里可见，
// 落盘那份才是事后取证用的。**没有这一份时，锁屏画面通道的每一次失败都是隐形的** ——
// NYCD-321 现场 `lock_screen share=on` 之后 24–29ms 就 `share=lost reason=IoError`，
// 而助手侧一行日志都没有，只能靠猜（当时连"它为什么退出"都答不出来）。
void LogHelper(int session_id, const std::string& text) {
  const std::string line = "NYCDeskInput-lockscreen: " + text + "\n";
  ::OutputDebugStringA(line.c_str());
  if (session_id >= 0) {
    AppendHelperLog(session_id, text);  // 会话号非法时不落盘：日志文件名由它拼出来
  }
}

void CloseShare(Share* share) {
  if (share == nullptr) {
    return;
  }
  if (share->ready_event != nullptr) ::CloseHandle(share->ready_event);
  if (share->stop_event != nullptr) ::CloseHandle(share->stop_event);
  if (share->input_event != nullptr) ::CloseHandle(share->input_event);
  if (share->frame_event != nullptr) ::CloseHandle(share->frame_event);
  if (share->base != nullptr) ::UnmapViewOfFile(share->base);
  if (share->mapping != nullptr) ::CloseHandle(share->mapping);
  *share = Share{};
}

bool OpenNamed(const std::string& token, const char* suffix, HANDLE* out, std::string* detail) {
  const std::string name = LockShareObjectName(token, suffix);
  const std::wstring wide = Widen(name);
  *out = ::OpenEventW(EVENT_ALL_ACCESS, FALSE, wide.c_str());
  if (*out == nullptr) {
    if (detail != nullptr) {
      *detail = std::string("打开事件 ") + suffix + " 失败（" +
                std::to_string(static_cast<unsigned>(::GetLastError())) + "）";
    }
    return false;
  }
  return true;
}

bool OpenShare(const LockScreenHelperOptions& options, Share* share, std::string* detail) {
  if (share == nullptr || !IsValidLockShareToken(options.token)) {
    if (detail != nullptr) *detail = "共享令牌非法";
    return false;
  }
  if (options.target.width == 0 || options.target.height == 0) {
    if (detail != nullptr) *detail = "源矩形宽高不能为 0（由宿主显式给出）";
    return false;
  }
  share->max_width = std::min<std::uint32_t>(options.target.width, kLockCaptureMaxWidth);
  share->max_height = std::min<std::uint32_t>(options.target.height, kLockCaptureMaxHeight);
  if (!IsOk(ComputeLockShareLayout(share->max_width, share->max_height, &share->layout))) {
    if (detail != nullptr) *detail = "共享段尺寸非法";
    return false;
  }
  if (!OpenNamed(options.token, "frame", &share->frame_event, detail)) {
    return false;
  }
  if (!OpenNamed(options.token, "input", &share->input_event, detail)) {
    return false;
  }
  if (!OpenNamed(options.token, "stop", &share->stop_event, detail)) {
    return false;
  }
  if (!OpenNamed(options.token, "ready", &share->ready_event, detail)) {
    return false;
  }
  const std::string mapping_name = LockShareObjectName(options.token, "mem");
  const std::wstring wide = Widen(mapping_name);
  share->mapping = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide.c_str());
  if (share->mapping == nullptr) {
    if (detail != nullptr) {
      *detail = "打开共享段失败（" +
                std::to_string(static_cast<unsigned>(::GetLastError())) + "）";
    }
    return false;
  }
  share->base = static_cast<std::uint8_t*>(
      ::MapViewOfFile(share->mapping, FILE_MAP_ALL_ACCESS, 0, 0, share->layout.total_bytes));
  if (share->base == nullptr) {
    if (detail != nullptr) *detail = "映射共享段失败";
    return false;
  }
  share->header = reinterpret_cast<LockShareHeader*>(share->base + share->layout.header_offset);
  if (share->header->magic != kLockShareMagic || share->header->version != kLockShareVersion ||
      share->header->header_bytes != sizeof(LockShareHeader) ||
      share->header->buffer_count != kLockFrameBuffers ||
      share->header->input_capacity != kLockInputCapacity) {
    if (detail != nullptr) *detail = "共享段头与实际布局不一致";
    return false;
  }
  share->ring = reinterpret_cast<LockInputRecord*>(share->base + share->layout.ring_offset);
  share->frames = share->base + share->layout.frames_offset;
  return true;
}

// 活动桌面名：只有它是 "Winlogon" 时才是登录/锁屏界面。
std::string InputDesktopName(HDESK* out_desktop) {
  const HDESK desktop = ::OpenInputDesktop(0, FALSE, 0x000F01FFu);
  if (desktop == nullptr) {
    return std::string();
  }
  wchar_t buffer[128] = {};
  DWORD needed = 0;
  std::string name;
  if (::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed)) {
    name = Narrow(std::wstring(buffer));
  }
  if (out_desktop != nullptr) {
    *out_desktop = desktop;
  } else {
    ::CloseDesktop(desktop);
  }
  return name;
}

void FillHeader(Share* share, const LockScreenStart& target, std::uint32_t width,
                std::uint32_t height) {
  LockShareHeader* header = share->header;
  header->magic = kLockShareMagic;
  header->version = kLockShareVersion;
  header->header_bytes = sizeof(LockShareHeader);
  header->width = width;
  header->height = height;
  header->stride = width * 4u;
  header->buffer_count = kLockFrameBuffers;
  header->latest_index = 0;
  header->capture_alive = 1;
  header->host_alive = 1;
  header->input_head = 0;
  header->input_tail = 0;
  header->input_capacity = kLockInputCapacity;
  header->src_x = target.x;
  header->src_y = target.y;
  header->src_w = target.width;
  header->src_h = target.height;
  header->frame_seq = 0;
  header->heartbeat_ms = ::GetTickCount64();
}

// `force` = 这一帧即使和上一帧一模一样也要发。
//
// 为什么需要：静止画面是**正常使用的主场景**（看文档、视频暂停、不动的网页），
// 而宿主的关键帧要等下一帧提交时才被消费 —— 不产帧，关键帧就永远挂着，
// 主控端一直停在「等待远端 H.264 画面」。所以每 2 秒至少发一帧。
bool PublishFrame(Share* share, const void* pixels, std::uint32_t width, std::uint32_t height,
                  bool force = false) {
  LockShareLayout layout{};
  if (!IsOk(ComputeLockShareLayout(share->max_width, share->max_height, &layout))) {
    return false;
  }
  const std::size_t bytes = static_cast<std::size_t>(width) * height * 4u;
  if (bytes == 0 || bytes > layout.frame_bytes) {
    return false;
  }
  const std::uint32_t latest = share->header->latest_index;
  const std::uint64_t seq = share->header->frame_seq;
  if (!force && seq != 0 && latest < kLockFrameBuffers &&
      std::memcmp(pixels, share->frames + layout.frame_bytes * latest, bytes) == 0) {
    return false;  // 画面没变：不产生新帧，宿主那边按「静止」处理
  }
  const std::uint32_t index = static_cast<std::uint32_t>(seq % kLockFrameBuffers);
  std::memcpy(share->frames + layout.frame_bytes * index, pixels, bytes);
  ::MemoryBarrier();
  share->header->latest_index = index;
  share->header->frame_seq = seq + 1;
  ::SetEvent(share->frame_event);
  return true;
}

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

// 一帧的亮度均值与标准差（子采样 4096 点）。
//
// 为什么不能只看均值：锁屏本身就是暗的 —— `luma=15.9` 在「能看到密码框」和「全黑」
// 两种情况下都出现过（2026-12-22 12:15 好、12:2x 坏，同一个值）。而全黑帧的**标准差
// 接近 0**，真实锁屏有头像、文字、按钮，标准差明显大于 0。
struct FrameStats {
  double mean{0.0};
  double spread{0.0};
};

FrameStats MeasureFrameStats(const std::uint32_t* pixels, std::uint32_t width,
                             std::uint32_t height) {
  FrameStats stats;
  if (pixels == nullptr || width == 0 || height == 0) {
    return stats;
  }
  const std::size_t total = static_cast<std::size_t>(width) * height;
  const std::size_t step = total > 4096 ? total / 4096 : 1;
  double sum = 0.0;
  double sum_sq = 0.0;
  std::size_t samples = 0;
  for (std::size_t index = 0; index < total; index += step) {
    const std::uint32_t pixel = pixels[index];
    const double luma =
        (((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu)) / 3.0;
    sum += luma;
    sum_sq += luma * luma;
    ++samples;
  }
  if (samples == 0) {
    return stats;
  }
  stats.mean = sum / samples;
  const double variance = sum_sq / samples - stats.mean * stats.mean;
  stats.spread = variance > 0.0 ? std::sqrt(variance) : 0.0;
  return stats;
}

// 一个桌面句柄的名字（`GetUserObjectInformation(UOI_NAME)`）。空 = 读不到。
std::string DesktopNameOf(HDESK desktop) {
  if (desktop == nullptr) {
    return std::string();
  }
  wchar_t buffer[128] = L"";
  DWORD needed = 0;
  if (::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed) == FALSE) {
    return std::string();
  }
  std::string name;
  for (const wchar_t* p = buffer; *p != 0; ++p) {
    name.push_back(*p < 128 ? static_cast<char>(*p) : '?');
  }
  return name;
}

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
  const std::string thread_desktop = DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
  HDESK input_desk = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  const std::string input_desktop = DesktopNameOf(input_desk);
  if (input_desk != nullptr) {
    ::CloseDesktop(input_desk);
  }
  if (!IsSecureDesktopName(thread_desktop) || !IsSecureDesktopName(input_desktop)) {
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
  const std::uint32_t head = share->header->input_head;
  std::uint32_t tail = share->header->input_tail;
  SendTally tally;
  while (tail != head) {
    const LockInputRecord& record = share->ring[tail % share->header->input_capacity];
    if (!inject) {
      if (skipped != nullptr) {
        ++*skipped;
      }
      ++tail;
      share->header->input_tail = tail;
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
    ++tail;
    share->header->input_tail = tail;
  }
  // 一批一条：逐事件打会把日志淹掉，而「这一批系统收了几条」正是要对比的那个数。
  if (tally.count > 0) {
    LogHelper(session_id, "注入对照 path=share api=SendInput ret=" + std::to_string(tally.sent) +
                              " err=" + std::to_string(tally.error) +
                              " events=" + std::to_string(tally.count));
  }
}

}  // namespace

int RunLockScreenHelper(const LockScreenHelperOptions& options) {
  if (options.session_id < 0) {
    LogHelper(options.session_id, "缺少 --session");
    return 4;
  }
  Share share;
  std::string detail;
  if (!OpenShare(options, &share, &detail)) {
    LogHelper(options.session_id, detail);
    CloseShare(&share);
    return 4;
  }
  // 尺寸先定下来：服务建段时按 max(width,1080p) 预留，实际采集按源矩形等比缩。
  std::uint32_t capture_w = 0;
  std::uint32_t capture_h = 0;
  if (!IsOk(ComputeLockScreenCaptureSize(options.target.width, options.target.height,
                                         share.max_width, share.max_height, &capture_w,
                                         &capture_h))) {
    LogHelper(options.session_id, "采集尺寸计算失败");
    CloseShare(&share);
    return 4;
  }
  FillHeader(&share, options.target, capture_w, capture_h);

  // 线程级 DPI：不设的话，150% 缩放下 GetDC(NULL) 给的是逻辑桌面，BitBlt 只取左上角一块。
  (void)::SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  BITMAPINFO bitmap{};
  bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bitmap.bmiHeader.biWidth = static_cast<LONG>(capture_w);
  bitmap.bmiHeader.biHeight = -static_cast<LONG>(capture_h);  // top-down：与共享段行序一致
  bitmap.bmiHeader.biPlanes = 1;
  bitmap.bmiHeader.biBitCount = 32;
  bitmap.bmiHeader.biCompression = BI_RGB;
  void* dib_pixels = nullptr;
  HDC memory_dc = ::CreateCompatibleDC(nullptr);
  HBITMAP dib = ::CreateDIBSection(memory_dc, &bitmap, DIB_RGB_COLORS, &dib_pixels, nullptr, 0);
  if (memory_dc == nullptr || dib == nullptr || dib_pixels == nullptr) {
    LogHelper(options.session_id, "CreateDIBSection 失败");
    if (dib != nullptr) ::DeleteObject(dib);
    if (memory_dc != nullptr) ::DeleteDC(memory_dc);
    CloseShare(&share);
    return 4;
  }
  HGDIOBJ previous = ::SelectObject(memory_dc, dib);
  ::SetStretchBltMode(memory_dc, HALFTONE);
  ::SetBrushOrgEx(memory_dc, 0, 0, nullptr);

  HDESK desktop = nullptr;
  HDC screen_dc = nullptr;
  // 当前绑定的输入桌面名：名字变了就跟着换（见循环里的「桌面跟随」）。
  std::string bound_desktop;

  // 安全桌面的取画面：DDA 优先（SYSTEM 下能采安全桌面），PrintWindow 兜底，GDI 只留解锁态。
  DesktopDuplicator duplicator;
  std::string duplicator_detail;
  // DDA 的帧是**整屏原生尺寸**，而目标帧可能被缩放过：先落到这块缓冲，再 StretchDIBits 到
  // 目标 DIB。直接按目标尺寸拷会变成「左上角裁剪」而不是缩放。
  std::vector<std::uint32_t> dup_buffer;
  std::uint32_t dup_width = 0;
  std::uint32_t dup_height = 0;
  // 初始化失败不要每拍重试：D3D11 设备创建是毫秒级的，33ms 一拍重试等于把采集循环拖垮。
  ULONGLONG last_dup_init_ms = 0;

  InjectorSlot input_slot;
  std::uint32_t skipped_inputs = 0;
  ULONGLONG last_lock_check = 0;
  bool locked = false;
  bool lock_known = false;
  bool announced_ready = false;
  bool first_frame_logged = false;
  bool logonui_children_logged = false;
  bool curtain_revealed = false;
  // 幕布掀开之后要再点一次才能到密码框那一屏；这一拍只置位，下一拍（桌面跟随已经
  // 把线程绑到新的输入桌面）才真正点。见 AdvanceToPasswordScreen 的调用点。
  bool advance_pending = false;
  std::uint32_t advance_attempts = 0;
  std::uint32_t black_frames = 0;
  ULONGLONG last_publish_ms = 0;
  ULONGLONG advance_retry_at_ms = 0;
  // 锁屏界面的「保持」状态：上次抑制空闲的时刻、次数、以及密码框那一屏的亮度基线。
  ULONGLONG last_keepalive_ms = 0;
  std::uint32_t keepalive_ticks = 0;
  double password_luma = 0.0;
  bool exited_unlocked = false;
  const ULONGLONG started_ms = ::GetTickCount64();

  // 助手心跳必须独立于主循环：主循环里有阻塞操作（推进前等界面重绘、BitBlt/PrintWindow、
  // 日志落盘），而宿主判「助手没了」只看心跳年龄（kLockHelperAliveWindowMs = 1500ms）。
  // 2026-12-23 现场：Default 上推进阻塞 2.6s → 心跳停摆 → 宿主判 helper_stale → 每 ~30s
  // 断一次共享。心跳的语义是「助手进程还活着」，不是「主循环这一拍没卡住」。
  HANDLE heartbeat_stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::thread heartbeat_thread;
  if (heartbeat_stop != nullptr) {
    heartbeat_thread = std::thread([&share, heartbeat_stop]() {
      do {
        share.header->helper_heartbeat_ms = ::GetTickCount64();
      } while (::WaitForSingleObject(heartbeat_stop,
                                     static_cast<DWORD>(kLockHelperHeartbeatIntervalMs)) ==
               WAIT_TIMEOUT);
    });
  }
  while (true) {
    const HANDLE wait_handles[2] = {share.stop_event, share.input_event};
    const DWORD waited = ::WaitForMultipleObjects(2, wait_handles, FALSE, kFrameIntervalMs);
    if (waited == WAIT_OBJECT_0) {
      // 这条出口以前是**静默**的：宿主 `share=lost` 之后调 Stop()，助手悄悄退出，
      // 日志里只剩「已切到输入桌面」一行 —— 于是「助手为什么退」和「宿主为什么丢帧」
      // 分不开（2026-12-21 现场）。落一行，下次能直接对上时间。
      LogHelper(options.session_id, "宿主要求停止，退出");
      break;
    }
    if (waited == WAIT_FAILED) {
      LogHelper(options.session_id, "等待事件失败");
      break;
    }
    const ULONGLONG now = ::GetTickCount64();
    // 每拍写一次助手心跳：宿主判「助手没了」之前会先看它是否还在跳（见 DecideHelperLiveness）。
    share.header->helper_heartbeat_ms = now;
    if (!announced_ready && now - started_ms > kBindTimeoutMs) {
      // 8 秒内既没看到 Winlogon 也没确认锁定：宿主已经不该等这条通道了。
      // 不置 ready 直接退出，服务会把它报成「助手没有就绪」，宿主保持「锁定+拒绝输入」。
      LogHelper(options.session_id, "等待锁屏态超时（会话未锁定或输入桌面读不到），退出");
      break;
    }
    if (share.header->host_alive == 0 ||
        now - share.header->heartbeat_ms > kLockHeartbeatTimeoutMs) {
      LogHelper(options.session_id, "宿主心跳消失，退出");
      break;
    }

    // 桌面跟随（NYCD-321 第 2 项）：采集的必须是**当前输入桌面**，而不是"名叫 Winlogon 的桌面"。
    //
    // 现场（2026-12-21）：`lock_screen share=on` 之后 24–29ms 就 `share=lost reason=IoError`，
    // 两次复现。原因是本循环原先要求桌面名恒等于 Winlogon：锁屏那一刻输入桌面短暂是
    // Winlogon（助手据此置 ready、宿主据此报 share=on），几十毫秒后系统把输入桌面切回
    // Default（壁纸态，LockApp 画在上面），下一拍读到 Default 就 `break` —— 助手退出、
    // `capture_alive=0`、宿主 Acquire 拿到 IoError。手机端于是停在最后一帧（整屏黑）。
    //
    // 判据改成「会话锁着 + 采集当前输入桌面」：桌面名变了就跟着换（SetThreadDesktop），
    // 只有**会话解锁**或**宿主消失**才退出。锁屏界面在哪个桌面由系统决定，不由本进程假设。
    // 锁状态每 500ms 复核一次：UAC 的安全桌面也叫 Winlogon，但那时会话不是锁定态。
    if (now - last_lock_check >= 500) {
      last_lock_check = now;
      lock_known = IsSessionLocked(options.session_id, &locked, nullptr);
    }
    HDESK candidate = nullptr;
    const std::string desktop_name = InputDesktopName(&candidate);
    const LockDesktopAction action =
        DecideLockDesktop(desktop_name, bound_desktop, lock_known, locked);
    if (action == LockDesktopAction::kExitUnlocked) {
      if (candidate != nullptr) ::CloseDesktop(candidate);
      LogHelper(options.session_id, "会话已解锁，退出");
      exited_unlocked = true;
      break;
    }
    if (action == LockDesktopAction::kWait) {
      if (candidate != nullptr) ::CloseDesktop(candidate);
      continue;  // 这一拍读不到输入桌面（切换中）：下一拍再看
    }
    if (action == LockDesktopAction::kBind) {
      // SetThreadDesktop 在拥有窗口/钩子的线程上会失败；本线程从创建到现在没有任何窗口。
      if (::SetThreadDesktop(candidate)) {
        if (desktop != nullptr) {
          ::CloseDesktop(desktop);  // 换桌面之后旧句柄不再需要
        }
        desktop = candidate;
        bound_desktop = desktop_name;
        if (screen_dc != nullptr) {
          ::ReleaseDC(nullptr, screen_dc);
        }
        screen_dc = ::GetDC(nullptr);
        // 复制会话绑在创建时的桌面上：换桌面必须重建，否则拿到的是旧桌面的帧。
        duplicator.Reset();
        // **绑回 Default 就把「幕布已掀」复位。**
        //
        // 2026-12-22 17:14:20 现场：助手绑回 Default（幕布态，31 秒空闲后系统自己退回去），
        // 但 `curtain_revealed` 还是 true，于是再也没掀过幕布 —— 下一次解锁助手
        // `SwitchDesktop(Winlogon)` 之后整段会话一路纯黑。幕布重新盖上了，标志位必须跟着回去。
        if (!IsSecureDesktopName(desktop_name)) {
          curtain_revealed = false;
        }
        LogHelper(options.session_id, std::string("已切到输入桌面 ") + desktop_name + " " +
                                          std::to_string(capture_w) + "x" +
                                          std::to_string(capture_h));
      } else {
        ::CloseDesktop(candidate);
        continue;
      }
    } else {
      ::CloseDesktop(candidate);
    }
    if (!lock_known || !locked) {
      continue;
    }
    // 掀幕布必须在**幕布所在的那个桌面**上做：2026-12-21 窗口 7g 在 Default 上掀成功
    // （用户确认看到登录界面），7h 挪到 Winlogon 上掀就等于掀了个看不见的桌面 ——
    // 切回 Default 时幕布还在。所以这里只在**非安全桌面**上掀，且只掀一次。
    bool revealed_this_iteration = false;
    if (!curtain_revealed) {
      if (!IsSecureDesktopName(bound_desktop)) {
        curtain_revealed = true;
        std::string reveal_detail;
        const bool revealed = RevealCurtain(&reveal_detail);
        LogHelper(options.session_id, std::string("幕布已掀 ok=") + (revealed ? "1" : "0") +
                                          " desktop=" + bound_desktop + " " + reveal_detail);
        // 推进**不能**在同一拍做：掀幕布那一下会让系统把输入桌面切走，而本线程还绑在
        // 旧桌面上，紧接着的 SendInput 必然失败 —— 2026-12-22 五个窗口里
        // `凭据面推进 ok=0` 五次全中，就是这个形态。放到下一拍，等桌面跟随把线程
        // 绑到新的输入桌面之后再做。
        advance_pending = true;
        advance_attempts = 0;
        advance_retry_at_ms = 0;
        revealed_this_iteration = true;
      } else {
        // 服务在锁屏态重启（2026-12-22 D5 现场：09:21 重启 → 09:22 新助手起来，
        // 再也没打过「幕布已掀」，`.7` 冻在 4 分钟前的旧帧）。
        //
        // 原因不是「没有锁屏事件」—— 这个循环本来就是每拍判一次，不是事件驱动。
        // 真正的原因是**输入桌面已经是安全桌面**：上一轮助手已经把幕布掀开、登录界面
        // 就在眼前，于是 `!IsSecureDesktopName` 永远不成立，`curtain_revealed` 永远是
        // false，后面「推进密码框」与「抑制空闲」两段都不会跑。
        //
        // 所以这里必须把它当成「已掀」：幕布确实已经开了，缺的只是把界面推到密码框那一屏。
        curtain_revealed = true;
        // **跳过掀幕布不等于不用推进。** 真机日志 5/5 成功都有一次
        // `幕布已掀 ok=1 desktop=Default`，3/3 失败都是 `ok=skip` —— 差别就在这一下。
        // 全局 SendInput 在 Winlogon 上没有落点（`foreground=?`），所以直接投递到窗口。
        std::string click_detail;
        const bool clicked = ClickLogonUIWindow(&click_detail);
        LogHelper(options.session_id,
                  std::string("幕布已掀 ok=skip reason=已在登录界面 desktop=") + bound_desktop +
                      " 推进=" + (clicked ? "1" : "0") + " " + click_detail);
        advance_pending = true;
        advance_attempts = 0;
        advance_retry_at_ms = 0;
        revealed_this_iteration = true;
      }
    }
    // 推进到密码框那一屏：等桌面跟随把线程绑到当前输入桌面之后再做（见上面 advance_pending）。
    // **只在安全桌面（Winlogon）上推进**：Default 是幕布态，掀幕布之后系统会自己切到
    // Winlogon；在 Default 上 SendInput 要么点到幕布、要么因为线程桌面已经不是输入桌面
    // 而 err=5（2026-12-23 现场）。等桌面跟随把线程绑到 Winlogon 再推进。
    // **失败要重试**：失败一次就放弃会让界面永远停在壁纸屏 —— 2026-12-22 11:24 现场
    // `ok=0 err=5` 之后再也没有第二次推进，`.7` 冻在壁纸上，而 keepalive 的
    // `re_advance` 又因为亮度基线就是壁纸而永不触发。
    if (advance_pending && !revealed_this_iteration && now >= advance_retry_at_ms &&
        DecideAdvancePasswordScreen(bound_desktop, desktop_name) == AdvanceAction::kAdvance) {
      std::string advance_detail;
      const bool advanced = AdvanceToPasswordScreen(&advance_detail);
      ++advance_attempts;
      LogHelper(options.session_id, std::string("凭据面推进 ok=") + (advanced ? "1" : "0") +
                                        " stage=password desktop=" + bound_desktop +
                                        " attempt=" + std::to_string(advance_attempts) +
                                        (advanced ? std::string()
                                                  : " 推进失败原因=" + advance_detail));
      const ULONGLONG after_advance = ::GetTickCount64();
      if (advanced || advance_attempts >= kAdvanceMaxAttempts) {
        advance_pending = false;
        advance_attempts = 0;
      } else {
        advance_retry_at_ms = after_advance + kAdvanceRetryMs;
      }
      last_keepalive_ms = after_advance;
    }
    if (!announced_ready) {
      // ready 的含义是「已经绑上 Winlogon 且确认会话锁定，可以开始出帧」；
      // 提前置位会让宿主把一条还没有帧的通道当成可用，锁屏画面会一直黑。
      ::SetEvent(share.ready_event);
      announced_ready = true;
    }
    if (screen_dc == nullptr) {
      continue;
    }
    // 先注入再采集：输入事件把等待提前唤醒，这一拍先让按键落到登录框，再花时间 BitBlt。
    //
    // 与自动/手动解锁共用服务那一把跨进程注入槽：解锁助手输入口令期间槽位被占，
    // 这一批画面输入就整批丢掉（不排队、不交错）。这是 NYCD-316/320 人审留下的
    // 唯一一条真实交错路径。
    const bool can_inject = input_slot.TryAcquire();
    DrainInput(&share, can_inject, &skipped_inputs, options.session_id);
    if (can_inject) {
      input_slot.Release();
    }

    // 采集：安全桌面上 GDI 拿不到合成内容（DWM 不合成安全桌面），所以按
    // DDA → PrintWindow → BitBlt 的顺序退让；普通桌面仍走 BitBlt。
    const bool secure_desktop = IsSecureDesktopName(bound_desktop);
    // PrintWindow 的对象必须是 **LogonUI 的登录窗口**：抓「任意整屏窗口」会抓错，
    // 抓错就还是黑的（2026-12-21 窗口 7f 之前的兜底就是这么失效的）。
    const HWND logonui_window = secure_desktop ? FindLogonUIWindow() : nullptr;
    const HWND fullscreen_window =
        secure_desktop ? (logonui_window != nullptr
                              ? logonui_window
                              : FindFullScreenWindow(::GetSystemMetrics(SM_CXSCREEN),
                                                     ::GetSystemMetrics(SM_CYSCREEN)))
                       : nullptr;
    if (secure_desktop && !logonui_children_logged && logonui_window != nullptr) {
      // 只打一次：窗口树是静态的，每拍打会把日志刷爆。
      logonui_children_logged = true;
      for (const std::string& line : DescribeLogonUIChildren(logonui_window, 32)) {
        LogHelper(options.session_id, line);
      }
    }
    if (secure_desktop && !duplicator.ready() && now - last_dup_init_ms >= kDupInitRetryMs) {
      // 初始化失败不致命：这一拍退 PrintWindow，隔一会儿再试（DDA 可能只是还没就绪）。
      last_dup_init_ms = now;
      (void)duplicator.Init(&duplicator_detail);
    }
    const SecureCapturePath path =
        ChooseSecureCapturePath(secure_desktop, duplicator.ready(), fullscreen_window != nullptr);
    bool captured = false;
    SecureCapturePath used = path;
    if (path == SecureCapturePath::kDesktopDup) {
      std::uint32_t frame_w = 0;
      std::uint32_t frame_h = 0;
      // 先按整屏原生尺寸落缓冲（尺寸变了就重建），再缩放到目标帧。
      if (dup_buffer.empty() || dup_width != static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXSCREEN)) ||
          dup_height != static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYSCREEN))) {
        dup_width = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CXSCREEN));
        dup_height = static_cast<std::uint32_t>(::GetSystemMetrics(SM_CYSCREEN));
        dup_buffer.assign(static_cast<std::size_t>(dup_width) * dup_height, 0);
      }
      const DesktopDuplicator::Acquire acquired = duplicator.AcquireFrame(
          dup_buffer.data(), dup_width, dup_width, dup_height, &frame_w, &frame_h,
          &duplicator_detail);
      if (acquired == DesktopDuplicator::Acquire::kFrame) {
        // 帧尺寸与缓冲不一致时按实际帧尺寸缩放（DDA 的帧就是输出分辨率）。
        BITMAPINFO frame_info{};
        frame_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        frame_info.bmiHeader.biWidth = static_cast<LONG>(dup_width);
        frame_info.bmiHeader.biHeight = -static_cast<LONG>(dup_height);
        frame_info.bmiHeader.biPlanes = 1;
        frame_info.bmiHeader.biBitCount = 32;
        frame_info.bmiHeader.biCompression = BI_RGB;
        const int stretched = ::StretchDIBits(
            memory_dc, 0, 0, static_cast<int>(capture_w), static_cast<int>(capture_h), 0, 0,
            static_cast<int>(dup_width), static_cast<int>(dup_height), dup_buffer.data(),
            &frame_info, DIB_RGB_COLORS, SRCCOPY);
        captured = stretched != static_cast<int>(GDI_ERROR);
      } else if (acquired == DesktopDuplicator::Acquire::kNoFrame) {
        continue;  // 桌面静止：这一拍没有新帧，不是错误
      } else {
        // ACCESS_LOST 是桌面切换的正常信号（MS 文档明列）：重建会话，这一拍退 PrintWindow。
        duplicator.Reset();
        used = fullscreen_window != nullptr ? SecureCapturePath::kPrintWindow
                                           : SecureCapturePath::kBitBlt;
      }
    }
    // PrintWindow 到底试没试、试出来多黑：`used` 在下面会被改写成 kBitBlt，所以
    // `capture_path=bitblt` 同时代表「没有窗口可画」和「画了但太黑被拒」两种完全不同的
    // 现场。2026-12-22 17:15 的 `spread_max=0.000000` 就卡在这个歧义上 —— 分不清
    // 「LogonUI 没渲染」与「PrintWindow 拿不到内容」。-1 表示这一拍没试。
    double printwindow_luma = -1.0;
    if (!captured && used == SecureCapturePath::kPrintWindow && fullscreen_window != nullptr) {
      // PW_RENDERFULLCONTENT：让窗口自己把 DWM 重定向 surface 画进 DC（Win8.1+）。
      constexpr DWORD kRenderFullContent = 0x2;
      if (::PrintWindow(fullscreen_window, memory_dc, kRenderFullContent) != FALSE) {
        printwindow_luma = MeasureFrameLuma(static_cast<const std::uint32_t*>(dib_pixels),
                                            capture_w, capture_h, 4096);
        captured = AcceptCompositedFrame(true, printwindow_luma, kMinCompositedLuma);
      }
    }
    // 安全桌面上 BitBlt 出的是黑图，但**黑图也是图** —— 它是唯一能出帧的那一档
    // （WGC/DDA 在安全桌面上 `DuplicateOutput` 直接失败）。删掉它等于把「采到黑图」
    // 换成「永远等不到帧」，助手会卡在等首帧上（2026-12-22 14:42 现场：推进之后
    // 5 分钟零输出）。所以这一档保留，改的是**判据**：安全桌面上不因全黑重建/退出。
    if (!captured) {
      used = SecureCapturePath::kBitBlt;
      // 源矩形按帧尺寸等比缩放。相等时用 BitBlt（省掉一次重采样）。
      captured = (capture_w == options.target.width && capture_h == options.target.height)
                     ? ::BitBlt(memory_dc, 0, 0, static_cast<int>(capture_w),
                                static_cast<int>(capture_h), screen_dc, options.target.x,
                                options.target.y, SRCCOPY) != FALSE
                     : ::StretchBlt(memory_dc, 0, 0, static_cast<int>(capture_w),
                                    static_cast<int>(capture_h), screen_dc, options.target.x,
                                    options.target.y, static_cast<int>(options.target.width),
                                    static_cast<int>(options.target.height), SRCCOPY) != FALSE;
    }
    if (!captured) {
      continue;
    }
    if (!first_frame_logged) {
      // 第一帧到底是不是黑的，以及**为什么**黑：2026-12-21 两轮现场都只有宿主侧
      // `capture_black verdict=UniformBlack luma_mean=0.0`，分不清「屏幕真的黑（显示器
      // 休眠/锁屏未绘制）」与「取画面的路径不对（安全桌面的 DC 拿不到内容）」。
      // 这里把三件事一次打出来：这一帧自己的亮度、屏幕 DC 的尺寸、桌面上有几个可见窗口。
      first_frame_logged = true;
      const std::uint32_t* pixels = static_cast<const std::uint32_t*>(dib_pixels);
      const std::size_t total = static_cast<std::size_t>(capture_w) * capture_h;
      const std::size_t step = total > 4096 ? total / 4096 : 1;
      unsigned long long sum = 0;
      std::size_t samples = 0;
      for (std::size_t index = 0; index < total; index += step) {
        const std::uint32_t pixel = pixels[index];
        sum += ((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu);
        ++samples;
      }
      const double luma = samples == 0 ? 0.0 : static_cast<double>(sum) / (3.0 * samples);
      char line[256];
      std::snprintf(line, sizeof(line),
                    "首帧 capture_path=%s luma=%.1f spread=%.1f printwindow_luma=%.1f "
                    "frame=%ux%u dc=%dx%d screen=%dx%d visible_windows=%d",
                    SecureCapturePathName(used), luma, printwindow_luma,
                    MeasureFrameStats(pixels, capture_w, capture_h).spread, capture_w, capture_h,
                    ::GetDeviceCaps(screen_dc, HORZRES), ::GetDeviceCaps(screen_dc, VERTRES),
                    ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN),
                    CountVisibleWindows());
      LogHelper(options.session_id, line);
    }
    // 光标不在屏幕 DC 里（它由驱动/组合器叠加），需要自己画。位置换算与输入同一套。
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (::GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) != 0 &&
        cursor.hCursor != nullptr) {
      std::int32_t frame_x = 0;
      std::int32_t frame_y = 0;
      const std::int32_t rel_x = cursor.ptScreenPos.x - options.target.x;
      const std::int32_t rel_y = cursor.ptScreenPos.y - options.target.y;
      frame_x = rel_x * static_cast<std::int32_t>(capture_w) /
                static_cast<std::int32_t>(options.target.width);
      frame_y = rel_y * static_cast<std::int32_t>(capture_h) /
                static_cast<std::int32_t>(options.target.height);
      ::DrawIconEx(memory_dc, frame_x, frame_y, cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    }
    // 锁屏界面的「保持」：Windows 在无输入约 4 分钟后退回壁纸 + 时钟那一屏
    // （2026-12-22 真机 v1→v2→v3→v4）。每 60 秒发一次**相对移动 0 位移**重置空闲计时器；
    // 同时用整屏亮度判断界面有没有已经退回 —— 退回了就再点一次推进。
    //
    // 为什么亮度能当判据：密码框那一屏有头像 + 输入框 + 按钮，与纯壁纸 + 时钟的整屏平均
    // 亮度差远超 8。日志里同时打 luma 与基线，判据错了能一眼看出来并改阈值。
    if (curtain_revealed && now - last_keepalive_ms >= kKeepAliveMs) {
      last_keepalive_ms = now;
      ++keepalive_ticks;
      const std::uint32_t* pixels = static_cast<const std::uint32_t*>(dib_pixels);
      const std::size_t total = static_cast<std::size_t>(capture_w) * capture_h;
      const std::size_t step = total > 4096 ? total / 4096 : 1;
      unsigned long long sum = 0;
      std::size_t samples = 0;
      for (std::size_t index = 0; index < total; index += step) {
        const std::uint32_t pixel = pixels[index];
        sum += ((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu);
        ++samples;
      }
      const double luma = samples == 0 ? 0.0 : static_cast<double>(sum) / (3.0 * samples);
      if (password_luma <= 0.0) {
        password_luma = luma;  // 第一拍当基线：此时刚推进过，界面在密码框那一屏
      }
      const KeepAliveDecision decision =
          DecideKeepAlive(now, last_keepalive_ms, luma, password_luma, kKeepAliveMs, kStageLumaDelta);
      if (decision.set_baseline) {
        password_luma = luma;
      }
      const bool reverted = decision.re_advance;
      const bool nudged = decision.nudge && NudgeIdle();
      std::string reverted_detail;
      if (reverted) {
        (void)AdvanceToPasswordScreen(&reverted_detail);
      }
      char line[192];
      std::snprintf(line, sizeof(line),
                    "凭据面保持 tick=%u stage=%s luma=%.1f base=%.1f nudge=%d%s",
                    keepalive_ticks, reverted ? "curtain" : "password", luma, password_luma,
                    nudged ? 1 : 0,
                    reverted ? (reverted_detail.empty() ? " 已重新推进"
                                                       : (" 重新推进失败 " + reverted_detail).c_str())
                             : "");
      LogHelper(options.session_id, line);
    }
    // 全黑帧判据：均值判不出来（锁屏本来就暗），标准差能 —— 全黑帧接近 0。
    // 连续 N 拍全黑就退出，让宿主 `share=stale` → 重建（换一条采集路）。
    const FrameStats stats =
        MeasureFrameStats(static_cast<const std::uint32_t*>(dib_pixels), capture_w, capture_h);
    // 全黑判据只在**普通桌面**上生效：安全桌面上 BitBlt 必然全黑，那是采集路径的
    // 固有属性，不是故障。在这里判它会变成「采到黑图 → 判故障 → 重建 → 还是黑图」的死循环。
    if (stats.spread < kBlackFrameSpread && !IsSecureDesktopName(bound_desktop)) {
      ++black_frames;
      if (black_frames >= kBlackFrameLimit) {
        char line[192];
        std::snprintf(line, sizeof(line),
                      "画面全黑 capture_path=%s mean=%.1f spread=%.1f 连续=%u 退出让宿主重建",
                      SecureCapturePathName(used), stats.mean, stats.spread, black_frames);
        LogHelper(options.session_id, line);
        break;
      }
    } else {
      black_frames = 0;
    }
    // 每 2 秒至少发一帧：静止画面下宿主的关键帧永远等不到可挂的帧（见 PublishFrame 的 force）。
    const bool force_publish = now - last_publish_ms >= kForcePublishMs;
    if (PublishFrame(&share, dib_pixels, capture_w, capture_h, force_publish)) {
      last_publish_ms = now;
    }
  }

  if (exited_unlocked && share.header != nullptr) {
    // 解锁退出：宿主还要等 3 秒确认解锁（过滤切桌面造成的假解锁事件）。这 3 秒里
    // 助手若立刻停心跳，宿主会判 helper_stale / acquire_fault，把「正常解锁」变成
    // `share=lost reason=IoError`（2026-12-23 现场 host:13935-13936）。
    // capture_alive 先置 0（不再出帧），心跳再撑一个确认窗口或直到宿主要求停止。
    share.header->capture_alive = 0;
    ::SetEvent(share.frame_event);
    const ULONGLONG grace_deadline = ::GetTickCount64() + kUnlockHeartbeatGraceMs;
    while (::GetTickCount64() < grace_deadline) {
      if (::WaitForSingleObject(share.stop_event, 100) == WAIT_OBJECT_0) {
        break;
      }
      if (share.header->host_alive == 0 ||
          ::GetTickCount64() - share.header->heartbeat_ms > kLockHeartbeatTimeoutMs) {
        break;
      }
    }
  }
  if (heartbeat_stop != nullptr) {
    ::SetEvent(heartbeat_stop);
  }
  if (heartbeat_thread.joinable()) {
    heartbeat_thread.join();
  }
  if (heartbeat_stop != nullptr) {
    ::CloseHandle(heartbeat_stop);
  }
  if (skipped_inputs > 0) {
    // 只报条数：这是「解锁在进行，画面输入被让路」的可观测面，不涉及任何输入内容。
    LogHelper(options.session_id, "注入槽被占，跳过画面输入 " + std::to_string(skipped_inputs) + " 条");
  }
  if (!exited_unlocked && share.header != nullptr) {
    share.header->capture_alive = 0;
    ::SetEvent(share.frame_event);
  }
  if (screen_dc != nullptr) {
    ::ReleaseDC(nullptr, screen_dc);
  }
  if (desktop != nullptr) {
    ::CloseDesktop(desktop);
  }
  if (previous != nullptr) {
    ::SelectObject(memory_dc, previous);
  }
  if (dib != nullptr) {
    ::DeleteObject(dib);
  }
  if (memory_dc != nullptr) {
    ::DeleteDC(memory_dc);
  }
  CloseShare(&share);
  return 0;
}

}  // namespace unlock
}  // namespace nycdesk
