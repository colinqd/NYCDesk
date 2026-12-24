// 锁屏共享助手的共享段读写：打开共享段/事件、填头、发布帧与日志。
//
// 从 lock_helper_win.cpp 拆出（NYCD-372）：这一整块只碰共享内存与命名事件，
// 主循环（桌面跟随、采集、注入节奏）留在 lock_helper_win.cpp。

#include "lock_helper_internal.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "win_detail.hpp"

namespace nycdesk {
namespace unlock {
namespace lock_helper_detail {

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
  share->input_capacity = kLockInputCapacity;
  return true;
}

// 当前输入桌面名（空 = 读不到）。锁屏界面可能落在 Default（壁纸幕布）或 Winlogon，
// 由 DecideLockDesktop 跟随，不在这里假设。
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
                  bool force) {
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

}  // namespace lock_helper_detail
}  // namespace unlock
}  // namespace nycdesk
