// 服务的 SCM 真状态与启停（Windows 平台层）。
//
// 这里只有 OS 调用与错误码翻译，没有一句「要不要允许」的业务判断：
// 「开不开」就是 SCM 说它跑没跑，客户端读到什么就显示什么。

#include "nycdesk/unlock/service_state.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "nycdesk/unlock/platform.hpp"

namespace nycdesk {
namespace unlock {
namespace {

std::string Win32Reason(const char* what, DWORD error) {
  return std::string(what) + "（win32=" + std::to_string(error) + "）";
}

// 打开 SCM。SM 只有 SC_MANAGER_CONNECT 需要：多要权限不会让它更可靠。
SC_HANDLE OpenManager(DWORD* error) {
  SC_HANDLE manager = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (manager == nullptr && error != nullptr) {
    *error = ::GetLastError();
  }
  return manager;
}

ServiceState StateFromDword(DWORD value) {
  switch (value) {
    case SERVICE_RUNNING:
      return ServiceState::Running;
    case SERVICE_STOPPED:
      return ServiceState::Stopped;
    case SERVICE_START_PENDING:
      return ServiceState::StartPending;
    case SERVICE_STOP_PENDING:
      return ServiceState::StopPending;
    default:
      return ServiceState::Unknown;
  }
}

// 一次查询：需要调用者自己已打开的 service 句柄。
bool QueryWith(SC_HANDLE service, ServiceStatusInfo* out) {
  SERVICE_STATUS_PROCESS status{};
  DWORD needed = 0;
  if (!::QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status), sizeof(status), &needed)) {
    out->win32_error = ::GetLastError();
    out->reason = Win32Reason("查询服务状态失败", out->win32_error);
    return false;
  }
  out->state = StateFromDword(status.dwCurrentState);
  // 自启标记只用于诊断与安装报告：SERVICE_STATUS_PROCESS 里没有它，得走 QueryServiceConfig。
  DWORD config_bytes = 0;
  (void)::QueryServiceConfigW(service, nullptr, 0, &config_bytes);
  if (config_bytes > 0) {
    std::unique_ptr<std::uint8_t[]> config(new std::uint8_t[config_bytes]);
    if (::QueryServiceConfigW(service, reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(config.get()),
                              config_bytes, &config_bytes)) {
      out->auto_start =
          reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(config.get())->dwStartType == SERVICE_AUTO_START;
    }
  }
  switch (out->state) {
    case ServiceState::Running:
      out->reason = "远程解锁服务正在运行";
      break;
    case ServiceState::Stopped:
      out->reason = "远程解锁服务已停止";
      break;
    case ServiceState::StartPending:
      out->reason = "远程解锁服务正在启动";
      break;
    case ServiceState::StopPending:
      out->reason = "远程解锁服务正在停止";
      break;
    default:
      out->reason = "远程解锁服务状态未知";
      break;
  }
  return true;
}

}  // namespace

const char* ServiceStateName(ServiceState state) noexcept {
  switch (state) {
    case ServiceState::Running:
      return "running";
    case ServiceState::Stopped:
      return "stopped";
    case ServiceState::StartPending:
      return "start_pending";
    case ServiceState::StopPending:
      return "stop_pending";
    case ServiceState::NotInstalled:
      return "not_installed";
    case ServiceState::AccessDenied:
      return "access_denied";
    case ServiceState::Unknown:
      return "unknown";
  }
  return "unknown";
}

ServiceStatusInfo QueryServiceState(const std::string& service_name) {
  ServiceStatusInfo info;
  DWORD error = 0;
  SC_HANDLE manager = OpenManager(&error);
  if (manager == nullptr) {
    info.state = error == ERROR_ACCESS_DENIED ? ServiceState::AccessDenied : ServiceState::Unknown;
    info.win32_error = error;
    info.reason = Win32Reason("打不开服务管理器", error);
    return info;
  }
  SC_HANDLE service = ::OpenServiceW(manager, Widen(service_name).c_str(),
                                     SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  if (service == nullptr) {
    info.win32_error = ::GetLastError();
    if (info.win32_error == ERROR_SERVICE_DOES_NOT_EXIST) {
      info.state = ServiceState::NotInstalled;
      info.reason = "远程解锁服务未安装";
    } else if (info.win32_error == ERROR_ACCESS_DENIED) {
      info.state = ServiceState::AccessDenied;
      info.reason = "没有查询服务状态的权限（需要管理员重新授权）";
    } else {
      info.reason = Win32Reason("打开服务失败", info.win32_error);
    }
    ::CloseServiceHandle(manager);
    return info;
  }
  const bool ok = QueryWith(service, &info);
  (void)ok;
  ::CloseServiceHandle(service);
  ::CloseServiceHandle(manager);
  return info;
}

namespace {

// 启停共用：等到询问的状态出现，或者超时。
Status WaitForState(SC_HANDLE service, bool want_running, std::uint32_t timeout_ms,
                    ServiceStatusInfo* out) {
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  for (;;) {
    if (!QueryWith(service, out)) {
      return Status::IoError;
    }
    if (want_running && out->state == ServiceState::Running) {
      return Status::Ok;
    }
    if (!want_running && out->state == ServiceState::Stopped) {
      return Status::Ok;
    }
    if (::GetTickCount64() >= deadline) {
      out->reason = want_running ? "服务没有在超时前进入运行状态" : "服务没有在超时前停止";
      return Status::Timeout;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

// 启停失败时的统一翻译。ERROR_ACCESS_DENIED 必须给出「需要管理员」这种能照做的结论：
// 报一个 win32=5，用户只会以为软件坏了。
Status TranslateControlFailure(DWORD error, const char* action, ServiceStatusInfo* out) {
  out->win32_error = error;
  if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
    out->state = ServiceState::NotInstalled;
    out->reason = "远程解锁服务未安装";
    return Status::NotFound;
  }
  if (error == ERROR_ACCESS_DENIED) {
    out->state = ServiceState::AccessDenied;
    out->reason = std::string("需要管理员权限才能") + action +
                  "（安装时未授予该账户权限：以管理员重新运行一次 install-service.cmd 即可补上）";
    return Status::NotSupported;
  }
  if (error == ERROR_SERVICE_ALREADY_RUNNING) {
    out->state = ServiceState::Running;
    out->reason = "远程解锁服务已在运行";
    return Status::Ok;
  }
  if (error == ERROR_SERVICE_NOT_ACTIVE) {
    out->state = ServiceState::Stopped;
    out->reason = "远程解锁服务已经停止";
    return Status::Ok;
  }
  out->reason = Win32Reason((std::string("无法") + action + "远程解锁服务").c_str(), error);
  return Status::Internal;
}

}  // namespace

Status StartService(const std::string& service_name, ServiceStatusInfo* out,
                    std::uint32_t timeout_ms) {
  ServiceStatusInfo local;
  ServiceStatusInfo* info = out != nullptr ? out : &local;
  *info = ServiceStatusInfo{};
  DWORD error = 0;
  SC_HANDLE manager = OpenManager(&error);
  if (manager == nullptr) {
    return TranslateControlFailure(error, "启动", info);
  }
  SC_HANDLE service = ::OpenServiceW(
      manager, Widen(service_name).c_str(), SERVICE_START | SERVICE_QUERY_STATUS);
  if (service == nullptr) {
    const DWORD open_error = ::GetLastError();
    ::CloseServiceHandle(manager);
    return TranslateControlFailure(open_error, "启动", info);
  }
  Status result = Status::Ok;
  if (!::StartServiceW(service, 0, nullptr)) {
    const DWORD start_error = ::GetLastError();
    result = TranslateControlFailure(start_error, "启动", info);
  }
  if (result == Status::Ok) {
    result = WaitForState(service, true, timeout_ms, info);
  }
  ::CloseServiceHandle(service);
  ::CloseServiceHandle(manager);
  return result;
}

Status StopService(const std::string& service_name, ServiceStatusInfo* out,
                   std::uint32_t timeout_ms) {
  ServiceStatusInfo local;
  ServiceStatusInfo* info = out != nullptr ? out : &local;
  *info = ServiceStatusInfo{};
  DWORD error = 0;
  SC_HANDLE manager = OpenManager(&error);
  if (manager == nullptr) {
    return TranslateControlFailure(error, "停止", info);
  }
  SC_HANDLE service = ::OpenServiceW(
      manager, Widen(service_name).c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (service == nullptr) {
    const DWORD open_error = ::GetLastError();
    ::CloseServiceHandle(manager);
    return TranslateControlFailure(open_error, "停止", info);
  }
  Status result = Status::Ok;
  SERVICE_STATUS status{};
  if (!::ControlService(service, SERVICE_CONTROL_STOP, &status)) {
    const DWORD stop_error = ::GetLastError();
    result = TranslateControlFailure(stop_error, "停止", info);
  }
  if (result == Status::Ok) {
    result = WaitForState(service, false, timeout_ms, info);
  }
  ::CloseServiceHandle(service);
  ::CloseServiceHandle(manager);
  return result;
}

Status GrantServiceControlToCurrentUser(const std::string& service_name, std::string* detail) {
  DWORD error = 0;
  SC_HANDLE manager = OpenManager(&error);
  if (manager == nullptr) {
    if (detail != nullptr) {
      *detail = Win32Reason("打不开服务管理器（install 需要管理员）", error);
    }
    return Status::NotSupported;
  }
  SC_HANDLE service = ::OpenServiceW(manager, Widen(service_name).c_str(),
                                     READ_CONTROL | WRITE_DAC);
  if (service == nullptr) {
    const DWORD open_error = ::GetLastError();
    ::CloseServiceHandle(manager);
    if (detail != nullptr) {
      *detail = Win32Reason("打不开服务对象（需要 WRITE_DAC，install 需管理员）", open_error);
    }
    return open_error == ERROR_SERVICE_DOES_NOT_EXIST ? Status::NotFound : Status::NotSupported;
  }

  Status result = Status::Internal;
  HANDLE token = nullptr;
  PSID user_sid = nullptr;
  PACL merged = nullptr;
  PSECURITY_DESCRIPTOR existing = nullptr;
  PSECURITY_DESCRIPTOR fresh = nullptr;
  do {
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
      if (detail != nullptr) *detail = Win32Reason("取不到当前进程令牌", ::GetLastError());
      break;
    }
    DWORD needed = 0;
    (void)::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    // 用 new[] 而不是 std::string 装令牌信息：TOKEN_USER 里有指针字段，缓冲区必须按
    // 指针宽度对齐；operator new 保证最大对齐，std::string 的缓冲区不保证。
    std::unique_ptr<std::uint8_t[]> buffer(needed > 0 ? new std::uint8_t[needed] : nullptr);
    if (buffer == nullptr ||
        !::GetTokenInformation(token, TokenUser, buffer.get(), needed, &needed)) {
      if (detail != nullptr) *detail = Win32Reason("取不到当前账户 SID", ::GetLastError());
      break;
    }
    user_sid = reinterpret_cast<TOKEN_USER*>(buffer.get())->User.Sid;

    // 合并进**现有** DACL，而不是另建一份：服务自己需要 SCM 给的隐式权限，管理员与
    // SYSTEM 的既有授权也不该被这次操作抹掉。
    DWORD sd_bytes = 0;
    (void)::QueryServiceObjectSecurity(service, DACL_SECURITY_INFORMATION, nullptr, 0, &sd_bytes);
    if (sd_bytes == 0) {
      if (detail != nullptr) *detail = Win32Reason("读不到服务安全描述符", ::GetLastError());
      break;
    }
    std::string sd_buffer(sd_bytes, '\0');
    existing = reinterpret_cast<PSECURITY_DESCRIPTOR>(sd_buffer.data());
    if (!::QueryServiceObjectSecurity(service, DACL_SECURITY_INFORMATION, existing, sd_bytes,
                                      &sd_bytes)) {
      if (detail != nullptr) *detail = Win32Reason("读不到服务安全描述符", ::GetLastError());
      break;
    }
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL current_acl = nullptr;
    if (!::GetSecurityDescriptorDacl(existing, &present, &current_acl, &defaulted)) {
      if (detail != nullptr) *detail = Win32Reason("读不到服务 DACL", ::GetLastError());
      break;
    }

    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS |
                                 SERVICE_INTERROGATE | SERVICE_ENUMERATE_DEPENDENTS |
                                 SERVICE_USER_DEFINED_CONTROL | READ_CONTROL;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = NO_INHERITANCE;
    entry.Trustee.pMultipleTrustee = nullptr;
    entry.Trustee.MultipleTrusteeOperation = NO_MULTIPLE_TRUSTEE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user_sid);

    const DWORD acl_status =
        ::SetEntriesInAclW(1, &entry, present != FALSE ? current_acl : nullptr, &merged);
    if (acl_status != ERROR_SUCCESS) {
      if (detail != nullptr) *detail = Win32Reason("构造服务 DACL 失败", acl_status);
      break;
    }

    // 只替换 DACL：owner/group/SACL 保持 SCM 装好时的样子。
    alignas(SECURITY_DESCRIPTOR) BYTE descriptor_buffer[SECURITY_DESCRIPTOR_MIN_LENGTH] = {};
    fresh = reinterpret_cast<PSECURITY_DESCRIPTOR>(descriptor_buffer);
    if (!::InitializeSecurityDescriptor(fresh, SECURITY_DESCRIPTOR_REVISION) ||
        !::SetSecurityDescriptorDacl(fresh, TRUE, merged, FALSE)) {
      if (detail != nullptr) *detail = Win32Reason("构造安全描述符失败", ::GetLastError());
      break;
    }
    if (!::SetServiceObjectSecurity(service, DACL_SECURITY_INFORMATION, fresh)) {
      if (detail != nullptr) {
        *detail = Win32Reason("写入服务 DACL 失败（install 需管理员）", ::GetLastError());
      }
      break;
    }
    result = Status::Ok;
  } while (false);

  if (merged != nullptr) {
    ::LocalFree(merged);
  }
  if (token != nullptr) {
    ::CloseHandle(token);
  }
  ::CloseServiceHandle(service);
  ::CloseServiceHandle(manager);
  return result;
}

}  // namespace unlock
}  // namespace nycdesk
