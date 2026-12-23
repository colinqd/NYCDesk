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
#include <utility>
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

// helper-logs 专用：连 BU 读都不给。那份日志曾经把口令前 8 个扫描码与 sha8 写进去
// （NYCD-352 F-01），同机任何本地用户都能读目录里的文件；收紧到 SY/BA 后新文件只会
// 继承这条 DACL。
constexpr wchar_t kPrivateDirSddl[] = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
// 单个既有文件（旧版本建的 helper-1.log）不会因目录 DACL 变化而自动丢掉继承来的 BU ACE，
// 所以升级后第一次追加前要显式重设一次：受保护、只留 SY/BA。
constexpr wchar_t kPrivateFileSddl[] = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";

// 调用方负责 LocalFree。
PSECURITY_DESCRIPTOR BuildDirDescriptor(const wchar_t* sddl, std::string* detail) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor,
                                                              nullptr)) {
    if (detail != nullptr) *detail = detail::Win32Text("构造安装目录 DACL 失败", ::GetLastError());
    return nullptr;
  }
  return descriptor;
}

void SetDetail(std::string* detail, std::string text) {
  if (detail != nullptr) *detail = std::move(text);
}

}  // namespace

// 失败**类别**决定用户下一步该做什么：权限不足要提权；路径不存在/非法/只读/被占用提权也
// 解决不了。旧代码把每一种失败都说成「需要管理员」，于是一条 ERROR_PATH_NOT_FOUND 被翻译成
// 「请用管理员重跑」——用户照做之后得到一模一样的结果，真正的原因（父目录不存在）永远
// 看不到（NYCD-155）。
Status ClassifyInstallError(std::uint32_t win32_error) noexcept {
  switch (win32_error) {
    case ERROR_ACCESS_DENIED:
    case ERROR_PRIVILEGE_NOT_HELD:
      return Status::AccessDenied;
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
    case ERROR_INVALID_PARAMETER:
    // 目标位置已经有同名文件/目录：这是「名字被占了」，不是权限问题。
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
    case ERROR_FILENAME_EXCED_RANGE:
      return Status::InvalidArgument;
    case ERROR_WRITE_PROTECT:
      return Status::NotSupported;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_DIR_NOT_EMPTY:
      return Status::Busy;
    default:
      // 磁盘满、文件系统损坏、设备不可用：仍然是「这边的事」，但既不是权限也不是路径。
      return Status::IoError;
  }
}

const char* InstallErrorHint(Status kind) noexcept {
  switch (kind) {
    case Status::AccessDenied:
      return "需要管理员权限：请在管理员命令提示符里重跑 install。";
    case Status::InvalidArgument:
      return "路径问题（目录不存在/名字非法/同名文件占位）：提权重跑不会有变化。";
    case Status::NotSupported:
      return "目标磁盘只读或文件系统不支持写入：提权重跑不会有变化。";
    case Status::Busy:
      return "目标被其他进程占用（杀毒、资源管理器预览、旧的服务副本）：关掉后重试。";
    default:
      return "磁盘/IO 错误（空间不足、文件系统或设备问题）：提权重跑不会有变化。";
  }
}

namespace {

Status CreateDirectoryChainWithSddl(const std::string& directory, const wchar_t* sddl,
                                    std::string* detail) {
  const std::vector<std::string> levels = DirectoryLevels(directory);
  if (levels.empty()) {
    SetDetail(detail, "安装目录必须是带盘符（或 UNC 共享）的绝对路径：" + directory);
    return Status::InvalidArgument;
  }
  PSECURITY_DESCRIPTOR descriptor = BuildDirDescriptor(sddl, detail);
  if (descriptor == nullptr) {
    return Status::Internal;
  }
  Status result = Status::Ok;
  for (std::size_t index = 0; index < levels.size(); ++index) {
    const std::string& level = levels[index];
    const bool last = index + 1 == levels.size();
    const std::wstring wide = Widen(level);
    // 只有最后一级套 SDDL：父目录继承 %ProgramFiles% 的 ACL（那里本来就只有管理员能写），
    // 再收窄一遍只会让下一代排障时看不懂这份目录为什么"怪"。
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    attributes.bInheritHandle = FALSE;
    if (::CreateDirectoryW(wide.c_str(), last ? &attributes : nullptr)) {
      continue;
    }
    DWORD error = ::GetLastError();
    if (error == ERROR_ALREADY_EXISTS) {
      const DWORD existing = ::GetFileAttributesW(wide.c_str());
      if (existing == INVALID_FILE_ATTRIBUTES) {
        error = ::GetLastError();
      } else if ((existing & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        result = Status::InvalidArgument;
        SetDetail(detail, "创建安装目录失败：第 " + std::to_string(index + 1) + "/" +
                              std::to_string(levels.size()) + " 级 \"" + level +
                              "\" 被一个同名**文件**占着（不是目录）");
        break;
      } else if (!last) {
        // 父目录已经在了（升级/重装）：什么都不用做。
        continue;
      } else if (::SetFileSecurityW(wide.c_str(),
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                    descriptor)) {
        // 已存在时也要把 DACL 改回来：旧版本的目录可能是宽松的。
        continue;
      } else {
        error = ::GetLastError();
      }
    }
    result = ClassifyInstallError(error);
    // **点名是哪一级**：只说"创建安装目录失败"时，用户看不出卡在 Program Files 还是
    // NYCDesk（NYCD-155 的报错就没说，于是被误读成权限问题）。
    SetDetail(detail, "创建安装目录失败：第 " + std::to_string(index + 1) + "/" +
                          std::to_string(levels.size()) + " 级 \"" + level +
                          "\" " + detail::Win32Text("CreateDirectoryW", error));
    break;
  }
  ::LocalFree(descriptor);
  return result;
}

}  // namespace

Status CreateDirectoryChain(const std::string& directory, std::string* detail) {
  return CreateDirectoryChainWithSddl(directory, kInstallDirSddl, detail);
}

Status CreatePrivateDirectoryChain(const std::string& directory, std::string* detail) {
  return CreateDirectoryChainWithSddl(directory, kPrivateDirSddl, detail);
}

Status RestrictFileToSystemOnly(const std::string& path, std::string* detail) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  PSECURITY_DESCRIPTOR descriptor = BuildDirDescriptor(kPrivateFileSddl, detail);
  if (descriptor == nullptr) {
    return Status::Internal;
  }
  const std::wstring wide = Widen(path);
  Status result = Status::IoError;
  if (::SetFileSecurityW(wide.c_str(),
                         DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                         descriptor) != FALSE) {
    result = Status::Ok;
  } else if (detail != nullptr) {
    *detail = detail::Win32Text(("收紧文件 DACL 失败：" + path).c_str(), ::GetLastError());
  }
  ::LocalFree(descriptor);
  return result;
}

Status StageInstallFiles(const std::vector<InstallFiles>& copies, const InstallLayout& layout,
                         std::string* detail) {
  if (layout.directory.empty()) {
    SetDetail(detail, "安装计划为空");
    return Status::InvalidArgument;
  }
  const Status created = CreateDirectoryChain(layout.directory, detail);
  if (!IsOk(created)) {
    return created;
  }
  for (const InstallFiles& copy : copies) {
    if (SamePath(copy.source, copy.target)) {
      // 计划里已经剔掉了这种复制；这里再挡一次，因为把文件复制到它自己身上必然失败，
      // 而失败文案会指向一个并不存在的共享冲突。
      continue;
    }
    if (::CopyFileW(Widen(copy.source).c_str(), Widen(copy.target).c_str(), FALSE)) {
      continue;
    }
    const DWORD error = ::GetLastError();
    SetDetail(detail, "复制 " + copy.source + " → " + copy.target + " 失败：" +
                          detail::Win32Text("CopyFileW", error));
    return ClassifyInstallError(error);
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
    SetDetail(detail, "安装布局为空");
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
    SetDetail(detail, first_error);
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
