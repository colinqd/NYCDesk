// 安装落地：把服务 exe 与 ctl exe 复制进 %ProgramFiles%\NYCDesk\unlock，并把那个目录的
// DACL 收窄到「SYSTEM / Administrators 可写，其他用户只读+执行」。
//
// 为什么这一步不能省：SCM 会以 LocalSystem 启动 binPath 指向的文件。binPath 若指向构建
// 目录（或用户下载目录、共享目录），任何能写那个目录的人都等于拿到「下次开机以 SYSTEM
// 执行任意代码」的能力。安装器自己跑在哪个目录不重要，重要的是**服务以后从哪里被拉起**。
//
// 失败即中止安装：半装成的服务（目录在、服务没登记；或服务登记了、文件是旧的）比没装更糟。

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>
#include <sddl.h>

#include <string>
#include <vector>

#include "win_detail.hpp"

namespace nycdesk {
namespace unlock {
namespace {

// PROTECTED_DACL：不继承父目录（%ProgramFiles%\NYCDesk 若被放宽过，这里也不受影响）。
//   SY = SYSTEM 完全控制；BA = Administrators 完全控制；BU = 其他用户读+执行。
// 不给 BU 写权限：写权限就是「以 SYSTEM 执行」的入口。
constexpr wchar_t kInstallDirSddl[] =
    L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)";

bool MakeInstallDirAcl(const std::wstring& directory, std::string* detail) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(kInstallDirSddl, SDDL_REVISION_1,
                                                              &descriptor, nullptr)) {
    if (detail != nullptr) *detail = detail::Win32Text("构造安装目录 DACL 失败", ::GetLastError());
    return false;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  const BOOL created = ::CreateDirectoryW(directory.c_str(), &attributes);
  if (!created && ::GetLastError() != ERROR_ALREADY_EXISTS) {
    if (detail != nullptr) *detail = detail::Win32Text("创建安装目录失败", ::GetLastError());
    ::LocalFree(descriptor);
    return false;
  }
  // 已经存在（重装/升级）时也把 DACL 改回来：旧版本的目录可能是宽松的。
  if (created || ::GetLastError() == ERROR_ALREADY_EXISTS) {
    if (!::SetFileSecurityW(directory.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                            descriptor)) {
      if (detail != nullptr) *detail = detail::Win32Text("设置安装目录 DACL 失败", ::GetLastError());
      ::LocalFree(descriptor);
      return false;
    }
  }
  ::LocalFree(descriptor);
  return true;
}

}  // namespace

Status StageInstallFiles(const std::vector<InstallFiles>& copies, const InstallLayout& layout,
                         std::string* detail) {
  if (copies.empty() || layout.directory.empty()) {
    if (detail != nullptr) *detail = "安装计划为空";
    return Status::InvalidArgument;
  }
  if (!MakeInstallDirAcl(Widen(layout.directory), detail)) {
    return Status::IoError;
  }
  for (const InstallFiles& copy : copies) {
    if (!::CopyFileW(Widen(copy.source).c_str(), Widen(copy.target).c_str(), FALSE)) {
      if (detail != nullptr) {
        *detail = detail::Win32Text(("复制 " + copy.source + " 失败").c_str(), ::GetLastError());
      }
      return Status::IoError;
    }
  }
  return Status::Ok;
}

std::string DefaultProgramFilesDir() {
  wchar_t buffer[MAX_PATH] = L"";
  const DWORD length = ::GetEnvironmentVariableW(L"ProgramFiles", buffer, MAX_PATH);
  if (length > 0 && length < MAX_PATH) {
    return Narrow(std::wstring(buffer, length));
  }
  return std::string("C:") + '\\' + "Program Files";
}

Status RemoveInstallDir(const InstallLayout& layout, std::string* detail) {
  if (layout.directory.empty()) {
    if (detail != nullptr) *detail = "安装布局为空";
    return Status::InvalidArgument;
  }
  std::string first_error;
  for (const std::string& file : {layout.service_exe, layout.ctl_exe}) {
    if (::DeleteFileW(Widen(file).c_str())) {
      continue;
    }
    const DWORD error = ::GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && first_error.empty()) {
      first_error = detail::Win32Text(("删除 " + file + " 失败").c_str(), error);
    }
  }
  if (!::RemoveDirectoryW(Widen(layout.directory).c_str()) && first_error.empty()) {
    const DWORD error = ::GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
      first_error = detail::Win32Text("删除安装目录失败", error);
    }
  }
  if (!first_error.empty()) {
    if (detail != nullptr) *detail = first_error;
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
