// 服务端：为一条宿主连接创建锁屏共享段与事件，并把 SYSTEM 助手投放进目标会话。
//
// 安全边界（与本机管道同一套思路）：
//   * 共享段/事件的 DACL = SYSTEM + 目标会话用户（由服务实查会话令牌得到），
//     同机其它用户打不开；
//   * 助手进程由服务用自身的 SYSTEM 令牌 + TokenSessionId 投放，命令行里只有会话号、
//     随机令牌与矩形（都不是秘密；真正的边界是 ACL 与「只在锁屏时注入」）；
//   * 助手由宿主显式 StopLockScreen 收掉（析构也会收）；宿主断开**不**收 ——
//     SystemInputSink::Shutdown() 是空实现，宿主崩溃时由助手自己的宿主心跳超时兜底。

#include "win_detail.hpp"

#include "nycdesk/crypto/random.hpp"
#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/lock_stop_event_win.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <cstdio>
#include <sddl.h>

#include <algorithm>
#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {

struct SystemLockScreenHost::Impl {
  int session_id{-1};
  std::string token;
  HANDLE mapping{nullptr};
  HANDLE frame_event{nullptr};
  HANDLE input_event{nullptr};
  HANDLE stop_event{nullptr};
  HANDLE ready_event{nullptr};
  PROCESS_INFORMATION helper{};
  LockShareLayout layout{};
  std::uint32_t max_width{0};
  std::uint32_t max_height{0};
  bool active{false};
};

namespace {

void CloseHandles(SystemLockScreenHost::Impl* impl) {
  if (impl == nullptr) {
    return;
  }
  if (impl->helper.hThread != nullptr) {
    ::CloseHandle(impl->helper.hThread);
    impl->helper.hThread = nullptr;
  }
  if (impl->helper.hProcess != nullptr) {
    ::CloseHandle(impl->helper.hProcess);
    impl->helper.hProcess = nullptr;
  }
  if (impl->ready_event != nullptr) ::CloseHandle(impl->ready_event);
  if (impl->stop_event != nullptr) ::CloseHandle(impl->stop_event);
  if (impl->input_event != nullptr) ::CloseHandle(impl->input_event);
  if (impl->frame_event != nullptr) ::CloseHandle(impl->frame_event);
  if (impl->mapping != nullptr) ::CloseHandle(impl->mapping);
  impl->ready_event = nullptr;
  impl->stop_event = nullptr;
  impl->input_event = nullptr;
  impl->frame_event = nullptr;
  impl->mapping = nullptr;
  impl->active = false;
}

bool CreateShareObjects(SystemLockScreenHost::Impl* impl, const std::wstring& user_sid,
                        std::string* detail) {
  const std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;" + user_sid + L")";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                             &descriptor, nullptr)) {
    if (detail != nullptr) {
      *detail = "构建共享对象 ACL 失败（" +
                std::to_string(static_cast<unsigned>(::GetLastError())) + "）";
    }
    return false;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;

  const std::string mem_name = LockShareObjectName(impl->token, "mem");
  const std::string frame_name = LockShareObjectName(impl->token, "frame");
  const std::string input_name = LockShareObjectName(impl->token, "input");
  const std::string stop_name = LockShareObjectName(impl->token, "stop");
  const std::string ready_name = LockShareObjectName(impl->token, "ready");
  const std::wstring wide_mem = Widen(mem_name);
  const std::wstring wide_frame = Widen(frame_name);
  const std::wstring wide_input = Widen(input_name);
  const std::wstring wide_stop = Widen(stop_name);
  const std::wstring wide_ready = Widen(ready_name);

  impl->mapping = ::CreateFileMappingW(
      INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE,
      static_cast<DWORD>(impl->layout.total_bytes >> 32),
      static_cast<DWORD>(impl->layout.total_bytes & 0xFFFFFFFFu), wide_mem.c_str());
  if (impl->mapping == nullptr) {
    if (detail != nullptr) {
      *detail = "创建共享段失败（" + std::to_string(static_cast<unsigned>(::GetLastError())) + "）";
    }
    ::LocalFree(descriptor);
    return false;
  }
  impl->frame_event = ::CreateEventW(&attributes, FALSE, FALSE, wide_frame.c_str());
  impl->input_event = ::CreateEventW(&attributes, FALSE, FALSE, wide_input.c_str());
  impl->stop_event = ::CreateEventW(&attributes, TRUE, FALSE, wide_stop.c_str());
  impl->ready_event = ::CreateEventW(&attributes, FALSE, FALSE, wide_ready.c_str());
  const DWORD event_error = ::GetLastError();
  ::LocalFree(descriptor);
  if (impl->frame_event == nullptr || impl->input_event == nullptr ||
      impl->stop_event == nullptr || impl->ready_event == nullptr) {
    if (detail != nullptr) {
      *detail = "创建共享事件失败（" + std::to_string(static_cast<unsigned>(event_error)) + "）";
    }
    return false;
  }
  void* view = ::MapViewOfFile(impl->mapping, FILE_MAP_ALL_ACCESS, 0, 0, impl->layout.total_bytes);
  if (view == nullptr) {
    if (detail != nullptr) {
      *detail = "初始化共享段失败（" +
                std::to_string(static_cast<unsigned>(::GetLastError())) + "）";
    }
    return false;
  }
  auto* header = reinterpret_cast<LockShareHeader*>(view);
  header->magic = kLockShareMagic;
  header->version = kLockShareVersion;
  header->header_bytes = sizeof(LockShareHeader);
  header->buffer_count = kLockFrameBuffers;
  header->input_capacity = kLockInputCapacity;
  header->host_alive = 1;
  header->heartbeat_ms = ::GetTickCount64();
  ::UnmapViewOfFile(view);
  return true;
}

}  // namespace

SystemLockScreenHost::SystemLockScreenHost() : impl_(new Impl()) {}

SystemLockScreenHost::~SystemLockScreenHost() {
  std::string ignored;
  StopWithReason("destructor", &ignored);
}

bool SystemLockScreenHost::active() const noexcept { return impl_ != nullptr && impl_->active; }

Status SystemLockScreenHost::Start(int session_id, const LockScreenStart& target,
                                   std::string* token, std::string* detail) {
  if (impl_ == nullptr || token == nullptr) {
    return Status::InvalidArgument;
  }
  std::string why;
  const Status validated = ValidateLockScreenStart(target, &why);
  if (!IsOk(validated)) {
    if (detail != nullptr) *detail = why;
    return validated;
  }
  if (target.width == 0 || target.height == 0) {
    if (detail != nullptr) *detail = "锁屏共享必须给出非零源矩形（宿主在启动前枚举显示器）";
    return Status::InvalidArgument;
  }
  if (impl_->active) {
    std::string ignored;
    StopWithReason("restart", &ignored);
  }
  impl_->session_id = session_id;
  impl_->max_width = std::min<std::uint32_t>(target.width, kLockCaptureMaxWidth);
  impl_->max_height = std::min<std::uint32_t>(target.height, kLockCaptureMaxHeight);
  if (!IsOk(ComputeLockShareLayout(impl_->max_width, impl_->max_height, &impl_->layout))) {
    if (detail != nullptr) *detail = "共享段尺寸非法";
    return Status::InvalidArgument;
  }
  std::uint8_t random_bytes[kLockTokenBytes] = {};
  if (crypto::RandomBytes(random_bytes, sizeof(random_bytes)) != Status::Ok) {
    if (detail != nullptr) *detail = "生成共享令牌失败（随机源不可用）";
    return Status::Internal;
  }
  impl_->token = LockShareTokenFromBytes(random_bytes, sizeof(random_bytes));
  if (impl_->token.empty()) {
    if (detail != nullptr) *detail = "生成共享令牌失败";
    return Status::Internal;
  }
  std::wstring user_sid;
  if (!SessionUserSidString(session_id, &user_sid)) {
    if (detail != nullptr) *detail = "解析目标会话用户失败（会话可能已退出）";
    return Status::NotSupported;
  }
  std::string create_detail;
  if (!CreateShareObjects(impl_.get(), user_sid, &create_detail)) {
    if (detail != nullptr) *detail = create_detail;
    CloseHandles(impl_.get());
    return Status::IoError;
  }
  LockScreenHelperOptions options;
  options.session_id = session_id;
  // 起助手之前把「停止」事件清回未置位：它是手动复位的命名事件，上一轮 Stop 置位之后
  // 会**永远保持置位**，新助手第一拍就会看到它并立刻退出（2026-12-21 的根因）。
  (void)ResetLockShareStopEvent(impl_->stop_event);
  options.token = impl_->token;
  options.target = target;
  const HelperLaunch plan =
      BuildLockScreenHelperLaunch(CurrentProcessImagePath(), session_id, impl_->token, target);
  std::string launch_detail;
  if (!LaunchHelperProcess(session_id, plan, nullptr, &impl_->helper, &launch_detail)) {
    if (detail != nullptr) *detail = "锁屏助手进程起不来：" + launch_detail;
    CloseHandles(impl_.get());
    return Status::NotSupported;
  }
  // 助手映射完共享段并写好头之后才置 ready。8s 覆盖「投放 + 打开对象 + 第一次 GetDC」。
  const DWORD waited = ::WaitForSingleObject(impl_->ready_event, 8000);
  if (waited != WAIT_OBJECT_0) {
    if (detail != nullptr) {
      *detail = waited == WAIT_TIMEOUT ? "锁屏助手在 8 秒内没有就绪"
                                       : "等待锁屏助手就绪失败";
    }
    ::SetEvent(impl_->stop_event);
    ::TerminateProcess(impl_->helper.hProcess, 1);
    CloseHandles(impl_.get());
    return Status::NotSupported;
  }
  impl_->active = true;
  *token = impl_->token;
  std::fprintf(stderr, "lock_share start token=%.8s helper_pid=%lu\n", impl_->token.c_str(),
               static_cast<unsigned long>(impl_->helper.dwProcessId));
  std::fflush(stderr);
  return Status::Ok;
}

Status SystemLockScreenHost::Stop(std::string* detail) { return StopWithReason("api", detail); }

Status SystemLockScreenHost::StopWithReason(const char* why, std::string* detail) {
  if (impl_ == nullptr || !impl_->active) {
    return Status::Ok;
  }
  // 谁杀的：这一行是 2026-12-21「助手 199ms 后自杀」唯一能指认凶手的东西。
  std::fprintf(stderr, "lock_share stop why=%s token=%.8s active=%d\n",
               why != nullptr ? why : "?", impl_->token.c_str(), impl_->active ? 1 : 0);
  std::fflush(stderr);
  if (impl_->stop_event != nullptr) {
    ::SetEvent(impl_->stop_event);
  }
  if (impl_->helper.hProcess != nullptr) {
    if (::WaitForSingleObject(impl_->helper.hProcess, 3000) != WAIT_OBJECT_0) {
      if (detail != nullptr) *detail = "锁屏助手没有在 3 秒内退出，已强制结束";
      ::TerminateProcess(impl_->helper.hProcess, 1);
    }
  }
  // 助手已经退出：把事件清回未置位，别把「停止」信号留给下一轮 Start。
  // 与 Start 里那次 reset 是两道保险，任何一条单独成立都不会再出现「新助手自杀」。
  (void)ResetLockShareStopEvent(impl_->stop_event);
  CloseHandles(impl_.get());
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
