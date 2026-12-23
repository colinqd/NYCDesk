// 服务主体：SCM 注册/状态上报 + 单实例管道循环 + 每条连接的令牌校验与请求处理。
//
// 为什么是「一次只服务一条连接」：宿主进程每个遥控会话只持有一条连接，串行处理让
// 「谁在按键」永远只有一个答案。并发实例会给同机攻击者一个「抢在受害者前面连上」的窗口，
// 而收益只有多条同时注入——那本来也不是产品需要的能力。实例数上限仍在 ACL 之后生效。
//
// 会话 0 的边界（阶段 1 的事实，不粉饰）：服务跑在会话 0，而用户桌面在会话 1。
// 本文件按「服务所在的会话」建管道并注入（`--console` 前台模式即为此用途），
// 所以**跨会话替用户桌面注入需要阶段 2 的会话内助手进程**（WTSQueryUserToken +
// CreateProcessAsUser 到目标会话）。阶段 1 先用同一套代码在会话内验证等价性。

#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/pipe_session.hpp"

namespace nycdesk {
namespace unlock {
namespace {

constexpr DWORD kReadTimeoutMs = 5000;
constexpr DWORD kIdleRetryMs = 2000;
// 等管道连接时的最长阻塞：会话号可能在我们等待期间变化（快速用户切换/重新登录），
// 必须定期回到循环顶部重算，不能 INFINITE 挂在旧会话的事件上。
constexpr DWORD kSessionPollMs = 1000;

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
SERVICE_STATUS g_status{};
HANDLE g_stop_event = nullptr;
ServiceOptions g_options;

void LogLine(const std::string& text) {
  // 服务没有控制台：OutputDebugString 是唯一在被调试时可见的通道；控制台模式再补一份 stderr。
  const std::string line = "NYCDeskInput: " + text + "\n";
  ::OutputDebugStringA(line.c_str());
  if (g_options.console) {
    std::fputs(line.c_str(), stderr);
    std::fflush(stderr);
  }
}

void ReportStatus(DWORD state, DWORD exit_code, DWORD wait_hint) {
  g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_status.dwCurrentState = state;
  g_status.dwWin32ExitCode = exit_code;
  g_status.dwWaitHint = wait_hint;
  g_status.dwControlsAccepted = (state == SERVICE_RUNNING || state == SERVICE_STOP_PENDING)
                                    ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN)
                                    : 0;
  if (g_status_handle != nullptr) {
    ::SetServiceStatus(g_status_handle, &g_status);
  }
}

DWORD WINAPI ServiceCtrlHandler(DWORD control, DWORD, void*, void*) {
  switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      ReportStatus(SERVICE_STOP_PENDING, NO_ERROR, 5000);
      if (g_stop_event != nullptr) {
        ::SetEvent(g_stop_event);
      }
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      ReportStatus(g_status.dwCurrentState, NO_ERROR, 0);
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

bool StopRequested() { return ::WaitForSingleObject(g_stop_event, 0) == WAIT_OBJECT_0; }

void WaitOrStop(DWORD milliseconds) {
  ::WaitForSingleObject(g_stop_event, milliseconds);
}

std::string KeyPathFor(const ServiceOptions& options, int session_id) {
  return options.key_path.empty() ? KeyPathForSession(session_id) : options.key_path;
}

// 服务进程不在客户端会话里时，键鼠注入**不可能**落到那个会话的桌面上：SendInput 会在
// 服务自己的桌面上「成功」，注入计数照涨，用户什么都收不到（这一类假绿本项目已经吃过一次）。
// 所以这一类请求明确回 UnsupportedDesktop，而不是假装成功。
//
// 只有 unlock 例外：它的执行者是投放进目标会话的助手进程（见 helper_win.cpp），口令本身
// 不经过服务自己的桌面，所以它不受这条限制。
class SessionGuardSink : public RequestHandler::Sink {
 public:
  SessionGuardSink(RequestHandler::Sink* inner, bool same_session, int service_session,
                   int target_session)
      : inner_(inner),
        same_session_(same_session),
        service_session_(service_session),
        target_session_(target_session) {}

  Status SwitchToActiveDesktop(std::string* detail) override {
    if (!same_session_) {
      return CrossSession(detail);
    }
    return inner_->SwitchToActiveDesktop(detail);
  }
  Status InjectKey(const KeyEvent& event, std::string* detail) override {
    if (!same_session_) {
      return CrossSession(detail);
    }
    return inner_->InjectKey(event, detail);
  }
  Status InjectMouse(const MouseEvent& event, std::string* detail) override {
    if (!same_session_) {
      return CrossSession(detail);
    }
    return inner_->InjectMouse(event, detail);
  }
  // 解锁**不受**同会话限制：它的执行者是投放进目标会话的助手进程，而服务本身仍在会话 0。
  // 这正是阶段 2 把「跨会话」这件事做出来的地方，所以这里直接转调内层实现。
  UnlockOutcome Unlock(const std::string& password, std::string* detail) override {
    return inner_->Unlock(password, detail);
  }
  // 锁屏共享同 unlock：执行者是被投放进目标会话的 SYSTEM 助手，服务只负责建对象与放行。
  Status StartLockScreen(const LockScreenStart& target, std::string* token,
                         std::string* detail) override {
    const Status status = inner_->StartLockScreen(target, token, detail);
    // 记住令牌：解锁助手要用它打开共享段读最后一帧（安全桌面上 DDA 独占，
    // 解锁助手自己采不到画面）。失败就清掉，免得拿一个过期的令牌去开对象。
    SetCurrentLockShareToken(IsOk(status) && token != nullptr ? *token : std::string());
    return status;
  }
  Status StopLockScreen(std::string* detail) override {
    SetCurrentLockShareToken(std::string());
    return inner_->StopLockScreen(detail);
  }
  void Shutdown() override { inner_->Shutdown(); }

 private:
  Status CrossSession(std::string* detail) {
    if (detail != nullptr) {
      *detail = "服务在会话 " + std::to_string(service_session_) + "，目标桌面在会话 " +
                std::to_string(target_session_) + "：键鼠注入不支持跨会话（解锁走会话内助手，不受此限）";
    }
    return Status::NotSupported;
  }

  RequestHandler::Sink* inner_;
  bool same_session_;
  int service_session_;
  int target_session_;
};

// 进程级 sink：锁屏共享与注入槽必须比**连接**活得久（见 HandleConnection 里的理由）。
// 服务同一时刻只服务一个会话，所以按 session_id 复用一份；会话变了就重建。
std::mutex g_sink_mutex;
std::unique_ptr<RequestHandler::Sink> g_process_sink;
int g_process_sink_session = -1;

RequestHandler::Sink* AcquireProcessSink(int session_id) {
  std::lock_guard<std::mutex> lock(g_sink_mutex);
  if (g_process_sink == nullptr || g_process_sink_session != session_id) {
    g_process_sink = CreateSystemInputSink(session_id);
    g_process_sink_session = session_id;
  }
  return g_process_sink.get();
}

// 一条连接的生命周期：先认人，再读密钥，再谈消息。任何一步不成立都直接断开，
// 且**不告诉对端是哪一步**（防探测）。
void HandleConnection(HANDLE pipe, int session_id, const ServiceOptions& options) {
  std::string detail;
  if (!VerifyPipeClientToken(pipe, session_id, &detail)) {
    LogLine("拒绝连接：" + detail);
    return;
  }
  HmacKey key;
  const std::string key_path = KeyPathFor(options, session_id);
  const Status loaded = LoadSessionKey(key_path, &key);
  if (loaded != Status::Ok) {
    // 没有密钥文件 = 宿主还没为本会话起过。空转即可，不是错误；写文件的那一侧要么还没起，
    // 要么用了别的路径——两种情况都不该让服务做任何猜测（例如自己生成一份）。
    LogLine(std::string("会话密钥不可用（") + StatusName(loaded) + "）：" + key_path);
    return;
  }
  // sink 是**进程级**的，不是连接级：锁屏共享的生命周期属于会话，不属于某一条管道连接。
  //
  // 2026-12-21 现场：宿主 `lock_screen share=on` 之后 199ms 助手就收到停止信号退出，而宿主
  // 侧没有任何 `share=lost`/`share=off`。原因是宿主拿到 token 就关掉了管道，HandleConnection
  // 返回，连接级 sink 析构 → `~SystemLockScreenHost` → SetEvent(stop) → 助手退出。
  // 共享改由宿主显式 StopLockScreen 收掉；宿主崩溃时由助手自己的宿主心跳超时兜底
  // （`宿主心跳消失，退出`），所以「没人读的采集进程活到解锁」那条事故仍然有防线。
  RequestHandler::Sink* inner = AcquireProcessSink(session_id);
  SessionGuardSink sink(inner, CurrentProcessSession() == session_id,
                        CurrentProcessSession(), session_id);
  struct SinkShutdown {
    RequestHandler::Sink* sink;
    ~SinkShutdown() {
      if (sink != nullptr) {
        sink->Shutdown();
      }
    }
  } sink_shutdown{&sink};
  RequestHandler handler(&sink, key);
  while (!StopRequested()) {
    std::vector<std::uint8_t> frame;
    const Status read = ReadFrameFromPipe(pipe, &frame, kReadTimeoutMs);
    if (read == Status::Timeout) {
      continue;
    }
    if (read != Status::Ok) {
      if (read == Status::InvalidArgument) {
        LogLine("帧格式非法，断开");
      }
      return;
    }
    std::vector<std::uint8_t> response;
    if (handler.Handle(MakeSpan(frame.data(), frame.size()), &response) != Status::Ok) {
      LogLine(handler.mac_failed() ? "消息校验失败，断开（会话密钥不一致）" : "处理失败，断开");
      return;
    }
    if (WriteFrameToPipe(pipe, MakeSpan(response.data(), response.size())) != Status::Ok) {
      return;
    }
  }
}

// 管道服务器主循环：会话不存在时长时间空转（每 2s 重试），**不退出**——
// 服务退出会被 SCM 判成崩溃并触发恢复动作，那会在无人登录的机器上形成重启风暴。
//
// **始终保留 kPipeBacklog 个监听实例**，这是 2026-12-22 P0 的修法。
//
// 原来一次只建一个实例，而 `HandleConnection` 会一直读到客户端关闭为止。这期间
// `WaitNamedPipe` 看到的是「没有这个管道」→ `ERROR_FILE_NOT_FOUND` → 宿主把
// `Status::NotFound` 翻成「助手服务不可达（未安装或未运行）」—— 一句完全错误的诊断。
// 现场：锁屏那一秒共享助手与自动解锁同时来，后到的那个被判成「服务没装」，
// 于是 `auto_unlock result=unavailable`，用户只能自己开锁。
//
// 为什么用「预建一批 + 串行服务」而不是「每个实例一个线程」：`HandleConnection` 结束时
// 会 `sink->Shutdown()` 收掉**进程级**的锁屏共享 sink，并发服务会让一条连接结束就掐掉
// 另一条正在用的共享。串行服务 + 多实例排队既保证「永远有实例可连」，又不引入这个竞态。
int PipeLoop(const ServiceOptions& options) {
  constexpr std::size_t kPipeBacklog = 4;
  struct Pending {
    HANDLE pipe{INVALID_HANDLE_VALUE};
    HANDLE event{nullptr};
    OVERLAPPED overlapped{};
  };
  std::vector<Pending> pending;
  pending.reserve(kPipeBacklog);
  // pending 里这些实例属于哪个会话（-1 = 还没有实例）。会话号一变就必须全部释放重建：
  // 旧实例的管道名绑在旧会话上，新会话的宿主永远等不到服务（NYCD-352 F-03）。
  int pending_session = -1;

  // 建一个监听实例并挂上 ConnectNamedPipe。失败返回 false（调用方决定是重试还是跳过）。
  const auto arm = [&pending](int session_id) -> bool {
    Pending slot;
    std::string error;
    slot.pipe = CreateSessionPipeInstance(session_id, &error);
    if (slot.pipe == INVALID_HANDLE_VALUE) {
      LogLine("建管道失败：" + error);
      return false;
    }
    slot.event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (slot.event == nullptr) {
      ::CloseHandle(slot.pipe);
      return false;
    }
    slot.overlapped.hEvent = slot.event;
    ::ConnectNamedPipe(slot.pipe, &slot.overlapped);
    const DWORD connect_error = ::GetLastError();
    if (connect_error != ERROR_IO_PENDING && connect_error != ERROR_PIPE_CONNECTED) {
      LogLine("ConnectNamedPipe 失败（win32=" + std::to_string(connect_error) + "）");
      ::CloseHandle(slot.event);
      ::CloseHandle(slot.pipe);
      return false;
    }
    pending.push_back(slot);
    return true;
  };

  const auto release = [](Pending* slot) {
    if (slot->pipe != INVALID_HANDLE_VALUE) {
      ::DisconnectNamedPipe(slot->pipe);
      ::CloseHandle(slot->pipe);
      slot->pipe = INVALID_HANDLE_VALUE;
    }
    if (slot->event != nullptr) {
      ::CloseHandle(slot->event);
      slot->event = nullptr;
    }
  };

  while (!StopRequested()) {
    int session_id = options.session_id >= 0 ? options.session_id : ActiveConsoleSession();
    if (session_id >= 0) {
      // 服务自身所在会话优先：这是阶段 1 唯一能真正注入到的桌面（见文件头）。
      const int owning_session = CurrentProcessSession();
      if (options.session_id < 0 && owning_session >= 0 && owning_session != 0) {
        session_id = owning_session;
      }
    }
    const PipeSessionAction action = NextPipeSessionAction(pending_session, session_id);
    if (action == PipeSessionAction::kWait) {
      LogLine("当前没有交互会话，等待登录");
      for (Pending& slot : pending) {
        release(&slot);
      }
      pending.clear();
      pending_session = -1;
      WaitOrStop(kIdleRetryMs * 5);
      continue;
    }
    if (action == PipeSessionAction::kRebuild) {
      // 会话号变了（用户切换/重新登录）时旧实例指向旧会话的管道名，全部释放重建。
      for (Pending& slot : pending) {
        release(&slot);
      }
      pending.clear();
      pending_session = session_id;
    }
    // 补齐到 kPipeBacklog。
    while (pending.size() < kPipeBacklog) {
      if (!arm(session_id)) {
        break;
      }
    }
    if (pending.empty()) {
      WaitOrStop(kIdleRetryMs);
      continue;
    }

    std::vector<HANDLE> waiters;
    waiters.reserve(pending.size() + 1);
    waiters.push_back(g_stop_event);
    for (const Pending& slot : pending) {
      waiters.push_back(slot.event);
    }
    const DWORD waited = ::WaitForMultipleObjects(static_cast<DWORD>(waiters.size()),
                                                  waiters.data(), FALSE, kSessionPollMs);
    if (waited == WAIT_OBJECT_0) {
      break;  // 收到停止信号
    }
    if (waited == WAIT_TIMEOUT) {
      continue;  // 回到循环顶部重算会话号：会话切换后旧实例必须重建
    }
    if (waited < WAIT_OBJECT_0 + 1 || waited >= WAIT_OBJECT_0 + waiters.size()) {
      WaitOrStop(kIdleRetryMs);
      continue;
    }
    const std::size_t index = waited - WAIT_OBJECT_0 - 1;
    Pending slot = pending[index];
    pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(index));
    // **先补一个新实例再服务**：服务期间客户端可能再来，那一下必须能连上。
    (void)arm(session_id);
    HandleConnection(slot.pipe, session_id, options);
    release(&slot);
  }
  for (Pending& slot : pending) {
    release(&slot);
  }
  return 0;
}

void WINAPI ServiceMainEntry(DWORD, LPWSTR*) {
  g_status_handle = ::RegisterServiceCtrlHandlerExW(Widen(kServiceName).c_str(),
                                                    ServiceCtrlHandler, nullptr);
  if (g_status_handle == nullptr) {
    return;
  }
  ReportStatus(SERVICE_START_PENDING, NO_ERROR, 3000);
  g_stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ReportStatus(SERVICE_RUNNING, NO_ERROR, 0);
  const int code = PipeLoop(g_options);
  ReportStatus(SERVICE_STOPPED, code == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR, 0);
}

BOOL WINAPI ConsoleCtrlHandler(DWORD control) {
  if (control == CTRL_C_EVENT || control == CTRL_BREAK_EVENT || control == CTRL_CLOSE_EVENT) {
    if (g_stop_event != nullptr) {
      ::SetEvent(g_stop_event);
    }
    return TRUE;
  }
  return FALSE;
}

// 一个参数按 Windows 命令行规则加引号：只在含空白/引号时加，内部引号前补反斜杠。
std::wstring QuoteArgument(const std::wstring& argument) {
  if (argument.find_first_of(L" \t\"") == std::wstring::npos) {
    return argument;
  }
  std::wstring quoted = L"\"";
  for (const wchar_t c : argument) {
    if (c == L'"') {
      quoted += L'\\';
    }
    quoted += c;
  }
  quoted += L'"';
  return quoted;
}

}  // namespace

int RunService(const ServiceOptions& options) {
  g_options = options;
  g_stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (g_stop_event == nullptr) {
    LogLine("无法创建停止事件");
    return 1;
  }
  int code = 0;
  if (options.console) {
    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    code = PipeLoop(options);
  } else {
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(Widen(kServiceName).c_str()),
                                     ServiceMainEntry},
                                    {nullptr, nullptr}};
    if (!::StartServiceCtrlDispatcherW(table)) {
      // 直接双击/在控制台里运行且没带 --console 时走到这里：说明没有 SCM。
      const DWORD error = ::GetLastError();
      LogLine("StartServiceCtrlDispatcher 失败（win32=" + std::to_string(error) +
              "）；前台调试请用 serve --console");
      code = static_cast<int>(error);
    }
  }
  ::CloseHandle(g_stop_event);
  g_stop_event = nullptr;
  return code;
}

int RunScPlan(const std::vector<std::vector<std::string>>& plan) {
  wchar_t system_dir[MAX_PATH] = L"";
  if (::GetSystemDirectoryW(system_dir, MAX_PATH) == 0) {
    std::fprintf(stderr, "取不到 System32 目录\n");
    return -1;
  }
  const std::wstring sc_path = std::wstring(system_dir) + L"\\sc.exe";
  for (const std::vector<std::string>& arguments : plan) {
    std::wstring command_line = QuoteArgument(sc_path);
    for (const std::string& argument : arguments) {
      command_line += L" " + QuoteArgument(Widen(argument));
    }
    std::fprintf(stdout, "> sc %s\n", Narrow(command_line).c_str());
    std::fflush(stdout);
    std::vector<wchar_t> mutable_line(command_line.begin(), command_line.end());
    mutable_line.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(sc_path.c_str(), mutable_line.data(), nullptr, nullptr, TRUE, 0, nullptr,
                          nullptr, &startup, &process)) {
      std::fprintf(stderr, "启动 sc.exe 失败（win32=%lu）\n", static_cast<unsigned long>(::GetLastError()));
      return -1;
    }
    ::WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    ::GetExitCodeProcess(process.hProcess, &exit_code);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    if (exit_code != 0) {
      std::fprintf(stderr, "sc 返回 %lu：%s\n", static_cast<unsigned long>(exit_code),
                   arguments.empty() ? "" : arguments[0].c_str());
      return static_cast<int>(exit_code);
    }
  }
  return 0;
}

std::string CurrentProcessImagePath() {
  std::wstring path(MAX_PATH, L'\0');
  while (true) {
    const DWORD written = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (written == 0) {
      return std::string();
    }
    if (written < path.size()) {
      path.resize(written);
      return Narrow(path);
    }
    path.resize(path.size() * 2);
  }
}

}  // namespace unlock
}  // namespace nycdesk
