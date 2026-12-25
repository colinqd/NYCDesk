// 测试用的被控端拉起器（ffi_smoke / ffi_cross_copy 共用）。
//
// 为什么抽成头文件：两处都要起真 host、读 port/spki_pin、收尾时等它自己退出（强杀会在
// 用户的 KSP 里留 CNG 容器）。复制一份迟早两边漂移，而「host 起不来」的排查口径必须一致。

#ifndef NYCDESK_WIN_MEDIA_TESTS_FFI_HOST_PROC_HPP_
#define NYCDESK_WIN_MEDIA_TESTS_FFI_HOST_PROC_HPP_

// winsock2 必须在 windows.h 之前：反了会被 windows.h 的老 winsock.h 抢先定义。
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <ncrypt.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "nycdesk_ffi.h"

namespace nycdesk_ffi_test {

// ---------------------------------------------------------------------------
// v1.10 命门用的 host 拉起器。
//
// 为什么这条用例必须自己起 host、而不是拿假 DLL 或桩网关：
//   NYCDESK_ERR_TLS_PIN_MISMATCH(-11) 是**跨进程**现象 —— 它产生在被控端真证书的
//   SPKI 与客户端 pin 对不上的那一刻。桩住任何一头，被测的就不再是这条链路，
//   断言会变成"我桩的东西等于我桩的值"。
//
// 为什么用管道而不是重定向到文件：host 的 stdout 重定向到文件后是块缓冲，
//   脚本里能读到 port= 是因为它对这条路径显式 flush 过；用管道 + PeekNamedPipe
//   不依赖任何 flush 约定，读不到就是读不到，不会把缓冲问题伪装成"host 起不来"。
// ---------------------------------------------------------------------------

struct HostProc {
  PROCESS_INFORMATION proc{};
  HANDLE pipe_read{nullptr};
  std::string output;
  std::uint16_t port{0};
  std::string pin;
};

// 本用例起的宿主是**自己那个世界的测试台**：`--profile test` + 私有实例目录。
//
// 为什么单给 `--profile test` 不够（NYCD-88 现场）：测试档位取自己的锁之前，会扫
// **它这个实例目录里的**生产记录（host_instance.hpp 的「测试台不该顶掉正在用的被控端」），
// 而实例目录默认就是用户真实在用的 `%LOCALAPPDATA%\NYCDesk`。用户开着自己的被控端时，
// 测试宿主会以 reason=production_running 拒绝启动，用例红得和回归一模一样。
// 私有目录把「记录」与「扫生产」这一维一起摘出去：测试台看得见的只有它自己。
//
// 目录名带 PID：同一台机器上（MinGW / MSVC 两棵树）可能同时跑两个 ctest，固定名会互相踩。
class HostSandboxDirectory {
 public:
  explicit HostSandboxDirectory(const char* prefix = "nycdesk-ffi-smoke-") {
    char temp[MAX_PATH] = {0};
    const DWORD length = ::GetTempPathA(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) {
      return;
    }
    std::string path(temp, length);
    if (path.back() != '\\') {
      path.push_back('\\');
    }
    path += prefix + std::to_string(::GetCurrentProcessId());
    if (::CreateDirectoryA(path.c_str(), nullptr) == FALSE &&
        ::GetLastError() != ERROR_ALREADY_EXISTS) {
      return;
    }
    path_ = path;
  }
  ~HostSandboxDirectory() {
    // 收尾连宿主留下的**记录文件**一起删：被强杀的宿主不会自己删它。
    // 删不掉也不让用例因此变红——收尾失败不是被测对象的行为。
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  HostSandboxDirectory(const HostSandboxDirectory&) = delete;
  HostSandboxDirectory& operator=(const HostSandboxDirectory&) = delete;

  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

// 与测试可执行同目录：ctest 的工作目录就是构建目录，host 与 DLL 都在那里。
inline std::string SiblingExePath(const char* name) {
  char self[MAX_PATH] = {0};
  const DWORD n = ::GetModuleFileNameA(nullptr, self, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return {};
  }
  std::string path(self, n);
  const std::size_t slash = path.find_last_of("\\/");
  if (slash == std::string::npos) {
    return {};
  }
  return path.substr(0, slash + 1) + name;
}

inline void DrainHost(HostProc* host) {
  if (host->pipe_read == nullptr) {
    return;
  }
  for (;;) {
    DWORD available = 0;
    if (!::PeekNamedPipe(host->pipe_read, nullptr, 0, nullptr, &available, nullptr) ||
        available == 0) {
      return;
    }
    char buffer[4096];
    DWORD got = 0;
    const DWORD want = available < sizeof(buffer) ? available : static_cast<DWORD>(sizeof(buffer));
    if (!::ReadFile(host->pipe_read, buffer, want, &got, nullptr) || got == 0) {
      return;
    }
    host->output.append(buffer, got);
  }
}

inline std::string HostField(const std::string& text, const char* key) {
  const std::string needle = std::string(key) + "=";
  std::size_t at = text.find(needle);
  if (at == std::string::npos) {
    return {};
  }
  at += needle.size();
  std::size_t end = at;
  while (end < text.size() && text[end] != '\n' && text[end] != '\r' && text[end] != ' ') {
    ++end;
  }
  return text.substr(at, end - at);
}

// 先占一个空闲端口再交给 host：`--profile test` 的实例锁按「test|<监听端口>」分作用域，
// 端口 0 会让所有测试宿主共用 `test|port0` 这一把锁 —— 别的线程起一个测试宿主就会把
// 这里的 host 顶成 lock=refused（实测 2026-12-25）。固定一个空闲端口，作用域就只属于本次运行。
inline std::uint16_t PickFreePort() {
  WSADATA wsa{};
  const bool started = ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  std::uint16_t port = 0;
  SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (sock != INVALID_SOCKET) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      sockaddr_in bound{};
      int length = sizeof(bound);
      if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &length) == 0) {
        port = ntohs(bound.sin_port);
      }
    }
    ::closesocket(sock);
  }
  if (started) {
    ::WSACleanup();
  }
  return port;
}

// started=false 且 env_missing=true → 环境不具备（没构建 host），调用方按 SKIP 处理。
// started=false 且 env_missing=false → **真失败**：host 是我们自己的二进制，
// 它起来了却打印不出 port/spki_pin，说明监听或日志坏了，不许退化成 SKIP。
inline bool StartHost(const std::string& exe, const char* code, int max_messages, HostProc* host,
                      bool* env_missing, const std::vector<std::string>& extra_args = {},
                      bool echo_input = true, const std::string& instance_dir = {}) {
  *env_missing = false;
  if (::GetFileAttributesA(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
    *env_missing = true;
    return false;
  }
  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof(inherit);
  inherit.bInheritHandle = TRUE;
  HANDLE read_end = nullptr;
  HANDLE write_end = nullptr;
  if (!::CreatePipe(&read_end, &write_end, &inherit, 0)) {
    return false;
  }
  ::SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = write_end;
  startup.hStdError = write_end;

  static const HostSandboxDirectory default_sandbox;
  const std::string& sandbox_path = instance_dir.empty() ? default_sandbox.path() : instance_dir;
  std::string command = "\"" + exe + "\" --profile test";
  if (!sandbox_path.empty()) {
    command += " --instance-dir \"" + sandbox_path + "\"";
  }
  const std::uint16_t listen_port = PickFreePort();
  command += " --listen 127.0.0.1:" + std::to_string(listen_port) + " --print-port --require-code " +
             std::string(code);
  if (echo_input) {
    command += " --echo-input";
  }
  for (const std::string& arg : extra_args) {
    command += " " + arg;
  }
  if (max_messages > 0) {
    // 让 host 处理完这么多条消息后**自己退出**：走正常返回路径才会执行
    // EphemeralIdentity 的析构（NCryptDeleteKey 删掉那个每用户持久的 CNG 容器）。
    // 强杀（TerminateProcess）永远跳过析构，每跑一次就在用户的 KSP 里留一份垃圾。
    command += " --max-messages " + std::to_string(max_messages);
  }
  std::vector<char> mutable_command(command.begin(), command.end());
  mutable_command.push_back('\0');
  const BOOL ok = ::CreateProcessA(nullptr, mutable_command.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &startup, &host->proc);
  ::CloseHandle(write_end);
  if (!ok) {
    ::CloseHandle(read_end);
    return false;
  }
  host->pipe_read = read_end;

  const ULONGLONG deadline = ::GetTickCount64() + 20000;
  while (::GetTickCount64() < deadline) {
    DrainHost(host);
    host->port = static_cast<std::uint16_t>(std::atoi(HostField(host->output, "port").c_str()));
    host->pin = HostField(host->output, "spki_pin");
    if (host->port != 0 && !host->pin.empty()) {
      return true;
    }
    ::Sleep(20);
  }
  return false;
}

// 起不来时把宿主**自己给的原因**带进失败信息。
//
// 为什么需要：只打 `FAIL line N: ready` 时，环境问题（跟生产宿主抢锁、被生产宿主拦下）
// 和回归（监听没开、日志没 flush）长得一模一样，看日志的人得先猜一遍才知道该查哪里。
// host_instance 那一行是宿主按机读口径写的自述（lock= / reason=），照抄比翻译准。
inline void ReportHostStartFailure(const HostProc& host, const std::string& exe) {
  std::string reason_line;
  const std::size_t at = host.output.find("host_instance ");
  if (at != std::string::npos) {
    std::size_t end = host.output.find('\n', at);
    if (end == std::string::npos) {
      end = host.output.size();
    }
    reason_line = host.output.substr(at, end - at);
    if (!reason_line.empty() && reason_line.back() == '\r') {
      reason_line.pop_back();
    }
  }
  // 自己起的那个进程的 PID 也带上：reason= 只说「为什么被拒」，要收尸还得知道是谁。
  std::fprintf(stderr, "host_start_failed exe=%s pid=%lu port=%u pin=%s\n", exe.c_str(),
               static_cast<unsigned long>(host.proc.dwProcessId),
               static_cast<unsigned>(host.port), host.pin.empty() ? "(none)" : "present");
  std::fprintf(stderr, "host_instance_line: %s\n",
               reason_line.empty() ? "(宿主没有打印 host_instance 行)" : reason_line.c_str());
}

// 先等它**自己**退出，超时才强杀。
// 这不是洁癖：host 的自签 TLS 身份是一个每用户持久的 CNG 容器，只有正常返回
// （析构 → NCryptDeleteKey）才会被删掉；强杀的进程会把它永久留在用户的 KSP 里。
inline void StopHost(HostProc* host) {
  if (host->proc.hProcess != nullptr) {
    if (::WaitForSingleObject(host->proc.hProcess, 8000) == WAIT_TIMEOUT) {
      std::puts("note: host 8s 内没自己退出，强杀（会在 KSP 里留一个容器）");
      ::TerminateProcess(host->proc.hProcess, 0);
    }
    ::WaitForSingleObject(host->proc.hProcess, 5000);
    ::CloseHandle(host->proc.hProcess);
    ::CloseHandle(host->proc.hThread);
    host->proc = PROCESS_INFORMATION{};
  }
  if (host->pipe_read != nullptr) {
    DrainHost(host);
    ::CloseHandle(host->pipe_read);
    host->pipe_read = nullptr;
  }
}

// 清掉**上一次被强杀**的运行留下的自签身份容器。
//
// 为什么需要它：host 的自签 TLS 身份是每用户持久的 CNG 容器，只有正常返回才会被析构删掉。
// 本用例最后会用 TerminateProcess 收掉那个"始终没人连"的 host（它在 accept 里等，不会
// 自己退出），所以每跑一次就会留一个。名字里的随机后缀保证了它**永远不会被后来的运行
// 撞上**（那才是最危险的失败模式），但垃圾还得有人收 —— 就是这里。
//
// 只删 pid 已经不在的：名字形如 NYCDeskSession-<pid>-<serial>-<hex>，pid 活着说明是
// 并发跑的另一个实例，动了它就等于踩别人的运行。前缀是本产品专用的，不会碰到用户的其它密钥。
inline void SweepStaleSessionContainers() {
  NCRYPT_PROV_HANDLE provider = 0;
  if (::NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != 0) {
    return;
  }
  NCryptKeyName* entry = nullptr;
  void* state = nullptr;
  int removed = 0;
  for (;;) {
    if (::NCryptEnumKeys(provider, nullptr, &entry, &state, 0) != 0 || entry == nullptr) {
      break;
    }
    const wchar_t* name = entry->pszName;
    if (name != nullptr && std::wcsncmp(name, L"NYCDeskSession-", 15) == 0) {
      const unsigned long pid = std::wcstoul(name + 15, nullptr, 10);
      // pid 活着就一律不碰，哪怕那个 pid 已经被无关进程复用：宁可留垃圾，不可误删活着的运行。
      // 判据只认 ERROR_INVALID_PARAMETER（Windows 对不存在的 pid 就返回它）；
      // ACCESS_DENIED 说明进程真实存在、只是我们无权 open，那也算活。
      HANDLE probe = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
      const DWORD probe_err = probe == nullptr ? ::GetLastError() : 0;
      const bool pid_gone = pid != 0 && probe == nullptr && probe_err == ERROR_INVALID_PARAMETER;
      if (pid_gone && pid != ::GetCurrentProcessId()) {
        NCRYPT_KEY_HANDLE key = 0;
        if (::NCryptOpenKey(provider, &key, name, 0, 0) == 0) {
          if (::NCryptDeleteKey(key, 0) == 0) {
            ++removed;
          } else {
            ::NCryptFreeObject(key);
          }
        }
      } else if (probe != nullptr) {
        ::CloseHandle(probe);
      }
    }
    ::NCryptFreeBuffer(entry);
    entry = nullptr;
  }
  if (removed > 0) {
    std::printf("note: 清掉 %d 个上次运行残留的自签身份容器%s", removed, "\n");
  }
  ::NCryptFreeObject(provider);
}

// 轮询 last_error_code，与 Dart 侧 _awaitEarlyError 读的是同一个函数。
inline std::int32_t PollLastError(NycdeskInstance* instance, std::uint32_t budget_ms) {
  const ULONGLONG deadline = ::GetTickCount64() + budget_ms;
  while (::GetTickCount64() < deadline) {
    const std::int32_t code = nycdesk_last_error_code(instance);
    if (code != 0) {
      return code;
    }
    ::Sleep(20);
  }
  return nycdesk_last_error_code(instance);
}


}  // namespace nycdesk_ffi_test

#endif  // NYCDESK_WIN_MEDIA_TESTS_FFI_HOST_PROC_HPP_
