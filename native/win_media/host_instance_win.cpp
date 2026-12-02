// 宿主单实例（Windows）：命名互斥 + 进程核对。
//
// 为什么用命名互斥而不是"先查 tasklist 再决定"：后者是先读后写，两个宿主同时启动时
// 都会读到"没有别人"，然后一起注册、互相顶掉。互斥是内核级的一次原子判定。
//
// 记录（谁、哪份二进制、哪套参数、哪个端口）的格式与读写都在 common：
// 那是桌面壳也要逐字节理解的东西，平台层只回答"这个 PID 还是不是那个进程"。

#include "nycdesk/platform/host_instance.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cctype>
#include <cstdio>
#include <string>

namespace nycdesk {
namespace platform {
namespace {

HANDLE g_mutex = nullptr;
std::string g_metadata_directory;
std::string g_metadata_file;
int g_pid = 0;

std::wstring WideFromUtf8(const std::string& utf8) {
  if (utf8.empty() || utf8.size() > 32767) {
    return std::wstring();
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), wide.data(), length) != length) {
    return std::wstring();
  }
  return wide;
}

std::string Utf8FromWide(const std::wstring& wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string utf8(static_cast<std::size_t>(length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                        nullptr, nullptr);
  return utf8;
}

std::string FileNameOf(const std::string& path) {
  const std::size_t at = path.find_last_of("\\/");
  return at == std::string::npos ? path : path.substr(at + 1);
}

bool SameFileName(const std::string& left, const std::string& right) {
  const std::string a = FileNameOf(left);
  const std::string b = FileNameOf(right);
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t index = 0; index < a.size(); ++index) {
    if (std::tolower(static_cast<unsigned char>(a[index])) !=
        std::tolower(static_cast<unsigned char>(b[index]))) {
      return false;
    }
  }
  return true;
}

// FILETIME（100ns 自 1601）→ 纪元毫秒。壳要按毫秒理解"同一份二进制"，
// 所以这条换算只有这里是权威，Dart 那边按秒比较（它拿不到亚秒精度）。
std::uint64_t FileTimeToEpochMs(const FILETIME& time) {
  ULARGE_INTEGER value{};
  value.LowPart = time.dwLowDateTime;
  value.HighPart = time.dwHighDateTime;
  const std::uint64_t ticks = value.QuadPart;
  const std::uint64_t epoch_ms = ticks / 10000ULL;
  const std::uint64_t epoch_delta_ms = 11644473600ULL * 1000ULL;
  return epoch_ms > epoch_delta_ms ? epoch_ms - epoch_delta_ms : 0;
}

void ExeFacts(const std::string& exe_path, std::uint64_t* size, std::uint64_t* mtime_ms) {
  *size = 0;
  *mtime_ms = 0;
  if (exe_path.empty()) {
    return;
  }
  const std::wstring wide = WideFromUtf8(exe_path);
  if (wide.empty()) {
    return;
  }
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (!::GetFileAttributesExW(wide.c_str(), GetFileExInfoStandard, &info)) {
    return;
  }
  ULARGE_INTEGER bytes{};
  bytes.LowPart = info.nFileSizeLow;
  bytes.HighPart = info.nFileSizeHigh;
  *size = bytes.QuadPart;
  *mtime_ms = FileTimeToEpochMs(info.ftLastWriteTime);
}

}  // namespace

std::uint64_t ProcessStartTime(int pid) {
  if (pid <= 0) {
    return 0;
  }
  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(pid));
  if (process == nullptr) {
    return 0;
  }
  FILETIME creation{};
  FILETIME exit{};
  FILETIME kernel{};
  FILETIME user{};
  const BOOL ok = ::GetProcessTimes(process, &creation, &exit, &kernel, &user);
  ::CloseHandle(process);
  if (!ok) {
    return 0;
  }
  ULARGE_INTEGER value{};
  value.LowPart = creation.dwLowDateTime;
  value.HighPart = creation.dwHighDateTime;
  return value.QuadPart;
}

bool HostInstanceProcessMatches(const HostInstanceOwner& owner) {
  if (owner.pid <= 0) {
    return false;
  }
  HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(owner.pid));
  if (process == nullptr) {
    return false;
  }
  bool matches = true;
  wchar_t image[32768] = {};
  DWORD length = static_cast<DWORD>(sizeof(image) / sizeof(image[0]));
  if (::QueryFullProcessImageNameW(process, 0, image, &length)) {
    const std::string actual = Utf8FromWide(std::wstring(image, length));
    const std::string expected =
        owner.exe_path.empty() ? std::string("nycdesk_host.exe") : owner.exe_path;
    matches = SameFileName(actual, expected);
  } else {
    matches = false;
  }
  if (matches && owner.start_time != 0) {
    FILETIME creation{};
    FILETIME exit{};
    FILETIME kernel{};
    FILETIME user{};
    if (::GetProcessTimes(process, &creation, &exit, &kernel, &user)) {
      ULARGE_INTEGER value{};
      value.LowPart = creation.dwLowDateTime;
      value.HighPart = creation.dwHighDateTime;
      matches = value.QuadPart == owner.start_time;
    } else {
      matches = false;
    }
  }
  ::CloseHandle(process);
  return matches;
}

std::string SelfExecutablePath() {
  std::wstring buffer(32768, L'\0');
  const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
  if (length == 0 || static_cast<std::size_t>(length) >= buffer.size()) {
    return std::string();
  }
  buffer.resize(length);
  return Utf8FromWide(buffer);
}

HostInstanceResult AcquireHostInstance(const HostInstanceRequest& request) {
  HostInstanceResult result;
  result.self_pid = static_cast<int>(::GetCurrentProcessId());
  if (g_mutex != nullptr) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = "already_acquired";
    return result;
  }
  if (request.metadata_directory.empty() || request.scope.empty()) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = request.metadata_directory.empty() ? "no_app_data_directory" : "empty_scope";
    return result;
  }

  // 测试档位先看生产（NYCD-75 现场）：判定与"怎么算活着"分开放，前者在 common。
  if (HostInstanceTestProfileBlocked(request, &HostInstanceProcessMatches, &result)) {
    return result;
  }

  const std::string scope_key = HostInstanceScopeKey(request.scope);
  const std::string lock_name = "Local\\" + HostInstanceLockName(scope_key, request.profile);
  const std::wstring wide_name = WideFromUtf8(lock_name);
  if (wide_name.empty()) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = "lock_name_not_utf16";
    return result;
  }
  HANDLE mutex = ::CreateMutexW(nullptr, FALSE, wide_name.c_str());
  if (mutex == nullptr) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = "create_mutex_failed";
    return result;
  }
  const DWORD waited = ::WaitForSingleObject(mutex, 0);
  const bool owned = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
  if (!owned) {
    ::CloseHandle(mutex);
    return HostInstanceRefusedByHolder(
        request, &HostInstanceProcessMatches,
        waited == WAIT_TIMEOUT ? "held_without_metadata" : "wait_failed");
  }

  g_mutex = mutex;
  g_metadata_directory = request.metadata_directory;
  g_metadata_file = HostInstanceMetadataFileName(scope_key, request.profile);
  g_pid = static_cast<int>(::GetCurrentProcessId());

  HostInstanceRequest effective = request;
  if (effective.exe_path.empty()) {
    effective.exe_path = SelfExecutablePath();
  }
  std::uint64_t exe_size = 0;
  std::uint64_t exe_mtime_ms = 0;
  ExeFacts(effective.exe_path, &exe_size, &exe_mtime_ms);
  return CompleteHostInstanceAcquisition(effective, scope_key, g_pid, ProcessStartTime(g_pid),
                                         exe_size, exe_mtime_ms, &HostInstanceProcessMatches);
}

void ReleaseHostInstance() {
  if (!g_metadata_file.empty()) {
    RemoveHostInstanceOwnerFile(g_metadata_directory, g_metadata_file, g_pid);
    g_metadata_file.clear();
    g_metadata_directory.clear();
  }
  g_pid = 0;
  if (g_mutex != nullptr) {
    ::ReleaseMutex(g_mutex);
    ::CloseHandle(g_mutex);
    g_mutex = nullptr;
  }
}

}  // namespace platform
}  // namespace nycdesk
