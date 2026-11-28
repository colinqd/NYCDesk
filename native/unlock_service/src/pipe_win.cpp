// 命名管道：服务端实例（带 ACL）+ 宿主侧传输 + 客户端身份校验。
//
// 三件必须一起成立的事：
//   1. **只有目标交互用户与 SYSTEM 能连**（ACL 在 CreateNamedPipeW 时就定下，不做二次过滤）；
//   2. 连上来之后**按令牌再确认一次**（会话号 + SID + 完整性级别）——ACL 是静态的，
//      而会话可能已经换人（快速用户切换），令牌才是「现在是谁」；
//   3. 读写都带截止时间。阻塞式 ReadFile 没有超时，一个连上就不说话的客户端能把
//      服务线程永久占住；这里用 PeekNamedPipe 轮询 + 读，最坏情况按 deadline 断开。

#include "nycdesk/unlock/platform.hpp"

#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {
namespace {

constexpr DWORD kPipeBufferBytes = 4096;
// 实例数上限：同一会话里最多同时开几条（宿主 + 诊断 ctl）。超出时后续连接直接拿不到
// 实例（ERROR_PIPE_BUSY），而不是排队等待——排队会让「服务是不是死了」变得无法判断。
constexpr int kMaxInstances = 4;

std::wstring FormatWin32(const char* what, DWORD code) {
  wchar_t buffer[256] = L"";
  const DWORD written = ::FormatMessageW(
      FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buffer,
      static_cast<DWORD>(256), nullptr);
  std::wstring text = written > 0 ? std::wstring(buffer, written) : std::wstring();
  while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) {
    text.pop_back();
  }
  return Widen(what) + L" (win32=" + std::to_wstring(code) + L") " + text;
}

bool TokenUserSidString(HANDLE token, std::wstring* sid_out) {
  DWORD needed = 0;
  ::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
  if (needed == 0) {
    return false;
  }
  std::vector<std::uint8_t> buffer(needed);
  if (!::GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  wchar_t* sid_text = nullptr;
  if (!::ConvertSidToStringSidW(user->User.Sid, &sid_text)) {
    return false;
  }
  *sid_out = sid_text;
  ::LocalFree(sid_text);
  return true;
}

// 目标会话用户的 SID。
//
// 正常路径是 WTSQueryUserToken —— 它需要 SE_TCB_NAME，**只有 LocalSystem 有**，所以这条
// 路径在「前台调试（serve --console）」下必然失败。那时如果目标会话就是本进程所在会话，
// 本进程令牌的用户 SID 与「会话用户」是同一个身份，用它做 ACL 既正确又不需要提权；
// 跨会话时没有这个回退（也不能凭空构造），于是如实报错、由 SCM 装的那份服务去处理。
bool QuerySessionUserSid(int session_id, std::wstring* sid_out) {
  if (sid_out == nullptr) {
    return false;
  }
  if (HANDLE token = nullptr; ::WTSQueryUserToken(static_cast<ULONG>(session_id), &token)) {
    const bool ok = TokenUserSidString(token, sid_out);
    ::CloseHandle(token);
    if (ok) {
      return true;
    }
  }
  if (session_id != CurrentProcessSession()) {
    return false;
  }
  HANDLE own = nullptr;
  if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &own)) {
    return false;
  }
  const bool ok = TokenUserSidString(own, sid_out);
  ::CloseHandle(own);
  return ok;
}

struct HandleCloser {
  HANDLE handle{INVALID_HANDLE_VALUE};
  ~HandleCloser() {
    if (handle != INVALID_HANDLE_VALUE && handle != nullptr) {
      ::CloseHandle(handle);
    }
  }
};

// 一帧的期望长度：先读 20 字节头，再按 body_len 补齐。上限与服务端解码层同一个常量。
bool FrameLengthFromHeader(const std::vector<std::uint8_t>& buffer, std::size_t* total) {
  if (total == nullptr || buffer.size() < kHeaderBytes) {
    return false;
  }
  const std::uint32_t body_len = static_cast<std::uint32_t>(buffer[16]) |
                                 (static_cast<std::uint32_t>(buffer[17]) << 8) |
                                 (static_cast<std::uint32_t>(buffer[18]) << 16) |
                                 (static_cast<std::uint32_t>(buffer[19]) << 24);
  if (body_len > kMaxBodyBytes) {
    return false;
  }
  *total = kHeaderBytes + body_len + kMacBytes;
  return true;
}

}  // namespace

std::string Narrow(const std::wstring& wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return std::string();
  }
  std::string out(static_cast<std::size_t>(size), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), size,
                        nullptr, nullptr);
  return out;
}

std::wstring Widen(const std::string& utf8) {
  if (utf8.empty()) {
    return std::wstring();
  }
  const int size = ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  if (size <= 0) {
    return std::wstring();
  }
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), size);
  return out;
}

int CurrentProcessSession() {
  DWORD session = 0;
  if (!::ProcessIdToSessionId(::GetCurrentProcessId(), &session)) {
    return -1;
  }
  return static_cast<int>(session);
}

int ActiveConsoleSession() {
  const DWORD session = ::WTSGetActiveConsoleSessionId();
  if (session == 0xFFFFFFFF) {
    return -1;
  }
  return static_cast<int>(session);
}

std::string PipeNameUtf8(int session_id) {
  return "\\\\.\\pipe\\nycdesk-input-" + std::to_string(session_id);
}

std::wstring PipeNameFor(int session_id) {
  return L"\\\\.\\pipe\\nycdesk-input-" + std::to_wstring(session_id);
}

// 建一个管道实例。ACL：SYSTEM 全权、Administrators 全权、目标会话用户读+写（**不含**
// FILE_CREATE_PIPE_INSTANCE —— 有了那位权限，同用户进程可以再建一个同名实例来抢占命名）。
HANDLE CreateSessionPipeInstance(int session_id, std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  std::wstring user_sid;
  if (!QuerySessionUserSid(session_id, &user_sid)) {
    if (error != nullptr) {
      *error = "无法解析会话 " + std::to_string(session_id) +
               " 的用户令牌（会话可能已退出或服务权限不足）";
    }
    return INVALID_HANDLE_VALUE;
  }
  const std::wstring sddl =
      L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;" + user_sid + L")";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                             &descriptor, nullptr)) {
    if (error != nullptr) {
      *error = Narrow(FormatWin32("构建管道 ACL 失败", ::GetLastError()));
    }
    return INVALID_HANDLE_VALUE;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  const std::wstring name = PipeNameFor(session_id);
  const HANDLE pipe = ::CreateNamedPipeW(
      name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, kMaxInstances,
      kPipeBufferBytes, kPipeBufferBytes, 0, &attributes);
  const DWORD create_error = ::GetLastError();
  ::LocalFree(descriptor);
  if (pipe == INVALID_HANDLE_VALUE && error != nullptr) {
    *error = Narrow(FormatWin32("创建命名管道失败", create_error));
  }
  return pipe;
}

// 连接建立后按令牌确认：会话号必须一致、SID 必须是建管道时那个用户、完整性级别 >= Medium。
// 三者缺一即可疑；只回「拒绝」，不告诉对端是哪一条没过（防探测）。
bool VerifyPipeClientToken(HANDLE pipe, int session_id, std::string* detail) {
  if (detail != nullptr) {
    detail->clear();
  }
  ULONG client_session = 0;
  if (!::GetNamedPipeClientSessionId(pipe, &client_session)) {
    if (detail != nullptr) *detail = "取不到客户端会话号";
    return false;
  }
  if (static_cast<int>(client_session) != session_id) {
    if (detail != nullptr) *detail = "客户端会话与管道会话不一致";
    return false;
  }
  ULONG client_pid = 0;
  if (!::GetNamedPipeClientProcessId(pipe, &client_pid)) {
    if (detail != nullptr) *detail = "取不到客户端进程号";
    return false;
  }
  HandleCloser process;
  process.handle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, client_pid);
  if (process.handle == nullptr) {
    if (detail != nullptr) *detail = "打不开客户端进程令牌";
    return false;
  }
  HandleCloser token;
  if (!::OpenProcessToken(process.handle, TOKEN_QUERY, &token.handle)) {
    if (detail != nullptr) *detail = "客户端令牌不可读";
    return false;
  }
  std::wstring expected_sid;
  if (!QuerySessionUserSid(session_id, &expected_sid)) {
    if (detail != nullptr) *detail = "本端解析不出会话用户";
    return false;
  }
  DWORD needed = 0;
  ::GetTokenInformation(token.handle, TokenUser, nullptr, 0, &needed);
  std::vector<std::uint8_t> user_buffer(needed > 0 ? needed : 1);
  if (needed == 0 ||
      !::GetTokenInformation(token.handle, TokenUser, user_buffer.data(), needed, &needed)) {
    if (detail != nullptr) *detail = "读不到客户端用户 SID";
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(user_buffer.data());
  wchar_t* sid_text = nullptr;
  if (!::ConvertSidToStringSidW(user->User.Sid, &sid_text)) {
    if (detail != nullptr) *detail = "客户端 SID 无法字符串化";
    return false;
  }
  const bool same_user = expected_sid == sid_text;
  ::LocalFree(sid_text);
  if (!same_user) {
    if (detail != nullptr) *detail = "客户端不是目标会话用户";
    return false;
  }
  needed = 0;
  ::GetTokenInformation(token.handle, TokenIntegrityLevel, nullptr, 0, &needed);
  std::vector<std::uint8_t> il_buffer(needed > 0 ? needed : 1);
  if (needed == 0 ||
      !::GetTokenInformation(token.handle, TokenIntegrityLevel, il_buffer.data(), needed, &needed)) {
    if (detail != nullptr) *detail = "读不到客户端完整性级别";
    return false;
  }
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(il_buffer.data());
  const DWORD sub_authority_count = *::GetSidSubAuthorityCount(label->Label.Sid);
  const DWORD rid = *::GetSidSubAuthority(label->Label.Sid, sub_authority_count - 1);
  if (rid < SECURITY_MANDATORY_MEDIUM_RID) {
    if (detail != nullptr) *detail = "客户端完整性级别低于 Medium";
    return false;
  }
  return true;
}

// 读一条完整帧（含头与 MAC）。timeout 到了返回 Status::Timeout，对端断开返回 NotFound。
Status WriteFrameToPipe(HANDLE pipe, ByteSpan frame) {
  if (pipe == INVALID_HANDLE_VALUE || frame.size == 0) {
    return Status::InvalidArgument;
  }
  DWORD written = 0;
  if (!::WriteFile(pipe, frame.data, static_cast<DWORD>(frame.size), &written, nullptr)) {
    return Status::IoError;
  }
  return written == frame.size ? Status::Ok : Status::IoError;
}

Status ReadFrameFromPipe(HANDLE pipe, std::vector<std::uint8_t>* frame, std::uint32_t timeout_ms) {
  if (frame == nullptr) {
    return Status::InvalidArgument;
  }
  frame->clear();
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  std::size_t expected = 0;
  std::vector<std::uint8_t> buffer;
  while (true) {
    DWORD available = 0;
    if (!::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
      return Status::NotFound;
    }
    if (available > 0) {
      std::uint8_t chunk[kPipeBufferBytes];
      DWORD read = 0;
      if (!::ReadFile(pipe, chunk, kPipeBufferBytes, &read, nullptr)) {
        return Status::NotFound;
      }
      buffer.insert(buffer.end(), chunk, chunk + read);
      if (expected == 0 && buffer.size() >= kHeaderBytes) {
        if (!FrameLengthFromHeader(buffer, &expected)) {
          return Status::InvalidArgument;
        }
      }
      if (expected != 0 && buffer.size() >= expected) {
        if (buffer.size() != expected) {
          // 多出来的字节意味着对端把两条帧粘在一起或发了尾随垃圾：不可继续。
          return Status::InvalidArgument;
        }
        frame->swap(buffer);
        return Status::Ok;
      }
      continue;
    }
    if (::GetTickCount64() >= deadline) {
      return Status::Timeout;
    }
    ::Sleep(2);
  }
}

namespace {

class NamedPipeTransport : public PipeTransport {
 public:
  explicit NamedPipeTransport(int session_id) : session_id_(session_id) {}
  ~NamedPipeTransport() override { Close(); }

  Status Connect(std::uint32_t timeout_ms) override {
    if (pipe_ != INVALID_HANDLE_VALUE) {
      return Status::Ok;
    }
    const std::wstring name = PipeNameFor(session_id_);
    if (!::WaitNamedPipeW(name.c_str(), timeout_ms)) {
      const DWORD error = ::GetLastError();
      // ERROR_FILE_NOT_FOUND = 没有这个管道（服务没装/没跑）；ERROR_SEM_TIMEOUT = 实例全忙。
      // 前者可以降级，后者只是这一瞬间忙，宿主应当把它当「稍后重试」而不是「没有服务」。
      return error == ERROR_FILE_NOT_FOUND ? Status::NotFound
             : error == ERROR_SEM_TIMEOUT  ? Status::Timeout
                                           : Status::IoError;
    }
    pipe_ = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    return pipe_ == INVALID_HANDLE_VALUE ? Status::IoError : Status::Ok;
  }

  Status Exchange(ByteSpan request, std::vector<std::uint8_t>* response,
                  std::uint32_t timeout_ms) override {
    if (pipe_ == INVALID_HANDLE_VALUE || response == nullptr) {
      return Status::InvalidArgument;
    }
    const Status written = WriteFrameToPipe(pipe_, request);
    if (written != Status::Ok) {
      return written;
    }
    return ReadFrameFromPipe(pipe_, response, timeout_ms);
  }

  void Close() override {
    if (pipe_ != INVALID_HANDLE_VALUE) {
      ::CloseHandle(pipe_);
      pipe_ = INVALID_HANDLE_VALUE;
    }
  }

 private:
  int session_id_;
  HANDLE pipe_{INVALID_HANDLE_VALUE};
};

}  // namespace

std::unique_ptr<PipeTransport> CreateNamedPipeTransport(int session_id) {
  return std::unique_ptr<PipeTransport>(new NamedPipeTransport(session_id));
}

}  // namespace unlock
}  // namespace nycdesk
