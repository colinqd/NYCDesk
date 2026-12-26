#include "windows_version.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>

namespace nycdesk {
namespace transport {
namespace tls_detail {
namespace {

using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);

}  // namespace

std::uint32_t CurrentWindowsBuildNumber() {
  const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  if (ntdll == nullptr) {
    return 0;
  }
  const FARPROC proc = ::GetProcAddress(ntdll, "RtlGetVersion");
  if (proc == nullptr) {
    return 0;
  }
  // FARPROC 与目标函数指针在 Windows x64 上同为 8 字节；用 memcpy 避开 C4191
  //（函数指针类型互转的告警），/W4 /WX 下必须零告警。
  RtlGetVersionFn fn = nullptr;
  static_assert(sizeof(fn) == sizeof(proc), "FARPROC 与 RtlGetVersion 函数指针大小不一致");
  std::memcpy(&fn, &proc, sizeof(fn));
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (fn(&info) != 0) {
    return 0;
  }
  return info.dwBuildNumber;
}

}  // namespace tls_detail
}  // namespace transport
}  // namespace nycdesk
