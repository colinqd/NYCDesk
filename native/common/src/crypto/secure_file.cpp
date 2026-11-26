// 安全落盘实现（见头文件）。
//
// 本文件与 crypto/random.cpp 是 native/common 里仅有的两个含平台头的 TU：
// 原子替换与文件 ACL 没有平台中立的实现，只能按平台分派。

#include "nycdesk/crypto/secure_file.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>

#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/random.hpp"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX  // MinGW 的 c++config.h 已预定义；MSVC 需要显式关掉 min/max 宏
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <limits>

#else

#include <sys/stat.h>

#endif

namespace nycdesk {
namespace crypto {
namespace {

namespace fs = std::filesystem;

// 把文件权限收窄到「当前用户可读写」。
//   Windows：D:P（DACL 受保护，不继承父目录的 ACE）
//            (A;;FA;;;OW) 所有者 FULL
//            (A;;FA;;;SY) LocalSystem FULL（服务/备份需要）
//            (A;;FR;;;BA) Administrators 只读（排障可读，不能改）
//   POSIX  ：0600。
Status RestrictToCurrentUser(const std::string& path) {
#if defined(_WIN32)
  if (path.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return Status::InvalidArgument;
  }
  const int wide_length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(),
                                                static_cast<int>(path.size()), nullptr, 0);
  if (wide_length <= 0) {
    return Status::InvalidArgument;
  }
  std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
  if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(),
                            static_cast<int>(path.size()), wide.data(), wide_length) !=
      wide_length) {
    return Status::InvalidArgument;
  }

  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;FA;;;OW)(A;;FA;;;SY)(A;;FR;;;BA)", SDDL_REVISION_1, &descriptor, nullptr)) {
    return Status::IoError;
  }
  BOOL dacl_present = FALSE;
  BOOL dacl_defaulted = FALSE;
  PACL dacl = nullptr;
  Status result = Status::IoError;
  if (::GetSecurityDescriptorDacl(descriptor, &dacl_present, &dacl, &dacl_defaulted) &&
      dacl_present != FALSE && dacl != nullptr) {
    const DWORD applied = ::SetNamedSecurityInfoW(
        wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, dacl, nullptr);
    if (applied == ERROR_SUCCESS) {
      result = Status::Ok;
    }
  }
  ::LocalFree(descriptor);
  return result;
#else
  if (::chmod(path.c_str(), S_IRUSR | S_IWUSR) != 0) {
    return Status::IoError;
  }
  return Status::Ok;
#endif
}

void RemoveQuietly(const std::string& path) {
  std::error_code error;
  fs::remove(path, error);
}

std::string MakeTempPath(const std::string& path) {
  std::uint8_t nonce[8] = {};
  if (!IsOk(RandomBytes(nonce, sizeof(nonce)))) {
    return std::string();  // 调用方按 IoError 处理：没有随机后缀就不写临时文件
  }
  char suffix[32] = {};
  std::snprintf(suffix, sizeof(suffix), ".tmp-%02x%02x%02x%02x%02x%02x%02x%02x", nonce[0], nonce[1],
                nonce[2], nonce[3], nonce[4], nonce[5], nonce[6], nonce[7]);
  return path + suffix;
}

}  // namespace

Status ReadWholeFile(const std::string& path, std::string* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->clear();
  std::error_code error;
  const bool exists = fs::exists(path, error);
  if (error) {
    return Status::IoError;
  }
  if (!exists) {
    return Status::NotFound;
  }

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return Status::IoError;
  }
  out->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  if (input.bad()) {
    out->clear();
    return Status::IoError;
  }
  return Status::Ok;
}

Status WriteFileAtomically(const std::string& path, std::string_view content) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  const std::string temp_path = MakeTempPath(path);
  if (temp_path.empty()) {
    return Status::IoError;
  }

  {
    std::ofstream output(temp_path, std::ios::binary | std::ios::trunc);
    if (!output) {
      return Status::IoError;
    }
    if (!content.empty()) {
      output.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    output.flush();
    if (!output) {
      output.close();
      RemoveQuietly(temp_path);
      return Status::IoError;
    }
    output.close();
    if (!output) {
      RemoveQuietly(temp_path);
      return Status::IoError;
    }
  }

  // 先收窄再替换：目标路径上永远不会出现一个「权限还没设好」的窗口。
  const Status permissions = RestrictToCurrentUser(temp_path);
  if (!IsOk(permissions)) {
    RemoveQuietly(temp_path);
    return permissions;
  }

  std::error_code error;
  fs::rename(temp_path, path, error);
  if (error) {
    RemoveQuietly(temp_path);
    return Status::IoError;
  }
  return Status::Ok;
}

FileLock::~FileLock() { Release(); }

Status FileLock::Acquire(const std::string& target_path, std::uint32_t timeout_ms) {
  if (held_ || target_path.empty()) {
    return Status::InvalidArgument;
  }
  lock_path_ = target_path + ".lock";

  // create_directory 的错误码判不出失败原因：「同名目录正在被删除」与真正的权限故障
  // 同为 ACCESS_DENIED（实测 240000 次 create/remove 竞争中，名字已不在的失败有
  // ec=0 / EEXIST / EACCES 三种形态）。所以持久性故障在这里一次性判掉，
  // 循环里只认名字的状态。代价：父目录存在但拒绝创建（罕见配置问题）会走成
  // 等锁超时的 Busy 而不是 IoError——调用方两种情况都要报错，不静默。
  const fs::path parent = fs::path(lock_path_).parent_path();
  if (!parent.empty()) {
    std::error_code parent_error;
    if (!fs::is_directory(parent, parent_error)) {
      return Status::IoError;
    }
  }

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    // ec 版不抛异常；失败原因不可信（见上），这里只关心「有没有建成」。
    std::error_code error;
    if (fs::create_directory(lock_path_, error)) {
      held_ = true;
      return Status::Ok;
    }

    // 只有一种情况是 IO 故障：锁名被一个非目录占着（重试不会好转）。
    // 名字在且是目录 = 别人持锁；名字不在 = 持锁者刚好在 create 与 stat 之间释放了，
    // 这是竞争，必须继续轮询——上抛 IoError 正是并发首连偶发失败的来源。
    std::error_code status_error;
    const fs::file_status current = fs::symlink_status(lock_path_, status_error);
    if (!status_error && fs::exists(current) && !fs::is_directory(current)) {
      return Status::IoError;
    }

    std::error_code time_error;
    const fs::file_time_type stamp = fs::last_write_time(lock_path_, time_error);
    if (!time_error) {
      const auto age = fs::file_time_type::clock::now() - stamp;
      if (age > std::chrono::milliseconds(kStaleLockAgeMs)) {
        RemoveQuietly(lock_path_);  // 崩溃残留：只删空目录，失败也无妨
      }
    }

    if (std::chrono::steady_clock::now() >= deadline) {
      return Status::Busy;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

void FileLock::Release() {
  if (!held_) {
    return;
  }
  RemoveQuietly(lock_path_);
  held_ = false;
}

}  // namespace crypto
}  // namespace nycdesk
