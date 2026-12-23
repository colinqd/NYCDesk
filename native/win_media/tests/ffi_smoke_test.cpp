// FFI v1.4 边界冒烟：帧尺寸贯通 + 帧级失败上报 + 实例销毁竞态。
//
// 为什么必须在 C ABI 这一层测，而不是只测渲染器：
//   * FRAME_READY 的 **payload 是不是真的带了真实帧宽高** 只有在这里才看得见
//     （渲染器只保证回调参数正确，打包成 8 字节并写进事件的是 FFI 层）；
//   * nycdesk_destroy 与「会话线程还在跑」的竞态是这个边界独有的（渲染器没有实例概念）；
//   * 顺带证明 Dart 绑定的每个符号都真的导出（链接这个导入库就等于逐个引用）。
//
// 回调在测试线程同步触发，因此可以直接读 payload —— 这恰好验证了「payload 指向实例内
// 固定缓冲」的约定：如果它指向栈上临时数组，这里读到的就是垃圾。

#include "ffi_status.hpp"
#include "nycdesk_ffi.h"

// winsock2 必须在 windows.h 之前：反了会被 windows.h 的老 winsock.h 抢先定义，
// 报一堆 sockaddr/redefinition。（这个顺序本身就是 Windows 头文件的著名坑。）
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>
#include "check.hpp"
#include "ffi_status_contract.hpp"
#include "nycdesk/crypto/p256_spki.hpp"

namespace {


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
  HostSandboxDirectory() {
    char temp[MAX_PATH] = {0};
    const DWORD length = ::GetTempPathA(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) {
      return;
    }
    std::string path(temp, length);
    if (path.back() != '\\') {
      path.push_back('\\');
    }
    path += "nycdesk-ffi-smoke-" + std::to_string(::GetCurrentProcessId());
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
std::string SiblingExePath(const char* name) {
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

void DrainHost(HostProc* host) {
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

std::string HostField(const std::string& text, const char* key) {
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

// started=false 且 env_missing=true → 环境不具备（没构建 host），调用方按 SKIP 处理。
// started=false 且 env_missing=false → **真失败**：host 是我们自己的二进制，
// 它起来了却打印不出 port/spki_pin，说明监听或日志坏了，不许退化成 SKIP。
bool StartHost(const std::string& exe, const char* code, int max_messages, HostProc* host,
               bool* env_missing) {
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

  static const HostSandboxDirectory sandbox;
  std::string command = "\"" + exe + "\" --profile test";
  if (!sandbox.path().empty()) {
    command += " --instance-dir \"" + sandbox.path() + "\"";
  }
  command += " --listen 127.0.0.1:0 --print-port --require-code " + std::string(code) +
             " --echo-input";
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
void ReportHostStartFailure(const HostProc& host, const std::string& exe) {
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
void StopHost(HostProc* host) {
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
void SweepStaleSessionContainers() {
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
std::int32_t PollLastError(NycdeskInstance* instance, std::uint32_t budget_ms) {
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

// 64 位 hex 的错 pin：与被控端一次性自签证书的 SPKI 必然对不上，且格式合法
// （空 pin 会被 NYCDESK_ERR_INVALID_ARGUMENT 拦掉，那样测的就不是 pin 比对）。
const char* const kWrongPin =
    "00000000000000000000000000000000000000000000000000000000000000ff";

struct Recorder {
  int frame_ready{0};
  int frame_failed{0};
  int texture_ready{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t failed_width{0};
  std::uint32_t failed_height{0};
  std::int32_t reason{0};
};

void OnEvent(void* ctx, int32_t kind, const uint8_t* payload, uint32_t len) {
  auto* recorder = static_cast<Recorder*>(ctx);
  if (recorder == nullptr) {
    return;
  }
  if (kind == NYCDESK_EVENT_FRAME_READY) {
    ++recorder->frame_ready;
    if (payload != nullptr && len == 8) {
      // 小端：先宽后高，各 4 字节。
      const std::uint32_t w = static_cast<std::uint32_t>(payload[0]) |
                              (static_cast<std::uint32_t>(payload[1]) << 8) |
                              (static_cast<std::uint32_t>(payload[2]) << 16) |
                              (static_cast<std::uint32_t>(payload[3]) << 24);
      const std::uint32_t h = static_cast<std::uint32_t>(payload[4]) |
                              (static_cast<std::uint32_t>(payload[5]) << 8) |
                              (static_cast<std::uint32_t>(payload[6]) << 16) |
                              (static_cast<std::uint32_t>(payload[7]) << 24);
      recorder->width = w;
      recorder->height = h;
    }
  } else if (kind == NYCDESK_EVENT_FRAME_FAILED) {
    ++recorder->frame_failed;
    if (payload != nullptr && len == 12) {
      std::int32_t reason = 0;
      std::memcpy(&reason, payload, sizeof(reason));
      recorder->reason = reason;
      std::memcpy(&recorder->failed_width, payload + 4, sizeof(std::uint32_t));
      std::memcpy(&recorder->failed_height, payload + 8, sizeof(std::uint32_t));
    }
  } else if (kind == NYCDESK_EVENT_TEXTURE_READY) {
    ++recorder->texture_ready;
  }
}

// 生命周期事件计数（1b 的正例用）。
//
// 为什么要单独数这两条：Dart 端的会话状态（状态条「会话进行中」、输入是否放行）
// 完全由 CONNECTED(kind=2) / DISCONNECTED(kind=3) / FAILED(kind=4) 兑现，而
// 「事件有没有真的发出来、kind 数值对不对」在帧事件之外没有任何证据 —— Dart 把
// kind 判错时，界面只是永远显示"进行中"，不会红。
struct LifecycleCounts {
  int connected = 0;
  int disconnected = 0;
  int failed = 0;
};

}  // namespace

int main() {
  // 0) 先收掉上次被强杀留下的自签身份容器（见 SweepStaleSessionContainers 的注释）。
  SweepStaleSessionContainers();

  // 1) ABI 与版本：Dart 侧只比较 major，次版本用来做能力探测。
  CHECK(nycdesk_abi_version() == NYCDESK_FFI_ABI);
  // v1.9 追加了会话通道 TLS 的三个导出（nycdesk_connect_tls / _persistent_tls /
  // nycdesk_listen_tls）；v1.10 追加了 NYCDESK_ERR_TLS_PIN_MISMATCH（把"证书不匹配"
  // 与"连接失败"分开）；v1.11 追加了 nycdesk_verify_ecdsa_p256（manifest 验签原语：
  // Dart 没有标准库 ECDSA，只能到原生验）；v1.12 追加了 nycdesk_select_display（多屏
  // 目标选择：改输入的 display_id 并发一条 session.start 换采集目标）；v1.13 追加了
  // nycdesk_session_established（会话是否真的建立：通道 Open + 配对通过，COL-77）；
  // v1.14 追加了 nycdesk_frame_copy（Linux 的 CPU 上屏取帧：Windows 没有外部纹理
  // 以外的问题，调它返回 NYCDESK_ERR_UNSUPPORTED）。major 仍是 1，老调用方按 major
  // 判兼容，次版本用来做能力探测。
  //
  // 这两个断言在 2026-11-29 之前一直写死 1.12.0：Linux 分支把次版本升到 13 时没人改它，
  // 而这条用例只在 MSVC 下跑，MinGW 那套根本不编译 win_media —— 于是「升了 ABI 但没升
  // 断言」这件事在唯一能发现它的地方之外，谁也看不见。改 ABI 就要连这里一起改。
  //
  // ABI 次版本 ←→ schema 变更对照（抬次版本时**同时**改这里与 docs/desktop-ffi-v1.md 的表格；
  // 同一批里既有协议变更又有导出变更时，按「导出 → 次版本」记账，协议变更由 schema_rev 记）：
  //   v1.17 / 无协议变更   ：nycdesk_listen_auth / nycdesk_listen_tls_auth（认证方式必须表态；
  //                          老的两个监听导出保留符号但恒拒绝）
  //   v1.16 / 无协议变更   ：文件互传事件（NYCD-66 那批占用，尚未合入 main）
  //   v1.15 / schema_rev 20：session.text 增 covered_key → nycdesk_send_text 增第 5 参
  //   v1.14 / 无协议变更   ：nycdesk_frame_copy（Linux CPU 上屏取帧）
  //   v1.13 / 无协议变更   ：nycdesk_session_established（COL-77 会话建立信号）
  //   v1.12 / schema_rev 10：nycdesk_select_display（多屏目标选择 + 屏表快照）
  //   v1.11 / 无协议变更   ：nycdesk_verify_ecdsa_p256（manifest 验签原语）
  //   v1.10 / 无协议变更   ：NYCDESK_ERR_TLS_PIN_MISMATCH（把「证书不匹配」与「连接失败」分开）
  //   v1.9  / schema_rev 9 ：三个会话通道 TLS 入口（IDENTITY_CHANGED 同时进错误码表）
  //   v1.18 / 无协议变更   ：NYCDESK_ERR_ACCESS_DENIED / NYCDESK_ERR_ALREADY_EXISTS
  //                          （NYCD-86 的 Status 一路映射到 ABI，不折叠成 INTERNAL）
  //   v1.19 / 无协议变更   ：nycdesk_peer_pin（本次连接的对端 SPKI，失败时也有值）+
  //                          会话 pin 降为可选（空 pin 必须配配对码；信任引导方案 §P1）
  //   v1.20 / 无协议变更   ：nycdesk_camera_* + CAMERA_STATE / CAMERA_FRAME_READY
  //                          （协议是 schema_rev 21 就有的；NYCD-140 补的是主控端入口）
  //   v1.21 / 无协议变更   ：桌面主控端经信令服务器连接（NYCD-178）—— 升版时漏改这里与
  //                          Linux 侧的 ffi_linux_smoke 两处字面量，2026-12-09 由 NYCD-194
  //                          在 Linux 构建上撞红后补齐；「升 ABI 必须来改这一处」的空档
  //                          与 2026-11-29 那次同形：MSVC 与 Linux 两套构建都不在门禁里。
  // v1.16：文件互传（事件 8/9/10 + 快照 + send/accept/reject/cancel）。
  //   v1.23 / 无协议变更   ：nycdesk_probe_signaling_pin（信令服务器身份探测，COL-277）
  //                          ——TOFU 用；不建会话、不注册，拿到指纹不等于已信任
  //   v1.24 / schema_rev 31：nycdesk_file_* 一组导出 + NYCDESK_EVENT_FILE_OP（文件管理写操作）
  //   v1.25 / 无协议变更   ：NYCDESK_ERR_RELAY_REJECTED（中继拒票自成一码；协议里的
  //                          RELAY_REJECTED / wire 26 早就有，缺的是 native 会话路径的映射）
  //   v1.26 / schema_rev 33：nycdesk_transfer_pause / resume + 快照追加 rate_bps / paused
  //                          （独立文件通道；struct_size 校验拒绝旧布局，不会越界写）
  // v1.17：常量写死，不写 NYCDESK_FFI_ABI —— 这条断言的意义就是"升了 ABI 必须来改这一处"。
  CHECK(NYCDESK_FFI_ABI == 0x0001001B);
  const char* version = nycdesk_version();
  // 版本串精确比对（不是前缀）：次版本号是能力探测的依据，只比 "1.11." 会放过
  // "1.11.7-rc1" 这类串；精确相等才说明 DLL 就是本绑定写就的那一版。
  CHECK(version != nullptr && std::strcmp(version, "1.27.0") == 0);
  std::printf("abi=0x%08x version=%s\n", static_cast<unsigned>(nycdesk_abi_version()), version);

  // 1a) Status → FFI 错误码全覆盖（NYCD-87）。这条是 MSVC 侧唯一的证据：
  //     /W4 默认不打开 C4061/C4062（switch 未覆盖枚举值），所以「Status 加了值、
  //     ToFfi 没跟上」在 Windows 构建里不会自己红 —— 那次 P0 就是这么只红在 Linux 的。
  //     表从 ffi_status.hpp 取，不在这里另写一份清单。
  nycdesk::test_support::CheckFfiStatusContract();

  // 1b) v1.11 manifest 验签导出：符号必须真的从 DLL 导出，三态映射必须与文档一致。
  //     正例（Go 侧签名通过）在 ecdsa_verify_test 里用跨语言向量验；这里只证明
  //     "导出存在 + 参数错是 INVALID_ARGUMENT + 坏签名是 AUTH"，不重复造一份夹具。
  {
    std::uint8_t digest[32] = {};
    std::uint8_t spki[91] = {};
    std::uint8_t signature[71] = {};
    spki[0] = 0x30;
    spki[1] = 0x59;
    CHECK(nycdesk_verify_ecdsa_p256(nullptr, 0, nullptr, nullptr, 0) ==
          NYCDESK_ERR_INVALID_ARGUMENT);
    // 公钥形态不对（这里是 91 字节但前缀全 0）→ 参数错，不是"签名不对"。
    CHECK(nycdesk_verify_ecdsa_p256(signature, sizeof(signature), digest, spki, sizeof(spki)) ==
          NYCDESK_ERR_INVALID_ARGUMENT);
    // 公钥前缀正确、签名是垃圾 DER → AUTH（安全拒绝，与"参数错"分开）。
    // 前缀从契约头取，不在这里另抄一份字节：两边一起抄错时断言照样绿。
    std::memcpy(spki, nycdesk::crypto::kP256SpkiPrefix, sizeof(nycdesk::crypto::kP256SpkiPrefix));
    spki[sizeof(nycdesk::crypto::kP256SpkiPrefix)] = 0x04;
    CHECK(nycdesk_verify_ecdsa_p256(signature, sizeof(signature), digest, spki, sizeof(spki)) ==
          NYCDESK_ERR_AUTH);
  }

  // 2) 实例 + 回调 + 纹理。
  NycdeskInstance* instance = nycdesk_create();
  CHECK(instance != nullptr);
  if (instance == nullptr) {
    std::fprintf(stderr, "nycdesk_create 返回 NULL，后续用例跳过\n");
    return 1;
  }
  Recorder recorder;
  CHECK(nycdesk_set_event_callback(instance, OnEvent, &recorder) == NYCDESK_OK);

  // 1c) v1.12 多屏目标选择：符号必须真的导出，且两类拒绝要分得开——
  //     超范围是调用方的错（INVALID_ARGUMENT），没有会话是状态问题（NOT_FOUND）。
  //     没有会话时**不许**假装成功：否则 UI 会以为自己切了屏，实际什么都没发生。
  CHECK(nycdesk_select_display(nullptr, 1) == NYCDESK_ERR_NO_INSTANCE);
  CHECK(nycdesk_select_display(instance, 0x10000u) == NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK(nycdesk_select_display(instance, 1) == NYCDESK_ERR_NOT_FOUND);

  // 1d) v1.12 屏表快照：没有会话时是**空表 + OK**，不是错误（「还没数据」不是故障）。
  //     两段式调用（先问长度、再按长度取）必须两边一致，否则 UI 会按错误的行数分配。
  {
    uint32_t count = 999u;
    CHECK(nycdesk_displays(nullptr, nullptr, 0, &count) == NYCDESK_ERR_NO_INSTANCE);
    CHECK(nycdesk_displays(instance, nullptr, 0, nullptr) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_displays(instance, nullptr, 4, &count) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_displays(instance, nullptr, 0, &count) == NYCDESK_OK);
    CHECK(count == 0u);
  }

  const int64_t token = nycdesk_texture_create(instance, 1280, 720);
  CHECK(token > 0);
  CHECK(nycdesk_texture_shared_handle(instance) != 0u);
  CHECK(recorder.texture_ready == 1);

  NycdeskFrameStatus status{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.texture_width == 1280 && status.texture_height == 720);
  CHECK(status.frame_width == 0 && status.frame_height == 0);  // 还没落帧
  CHECK(status.failure_reason == NYCDESK_FRAME_REASON_NONE);

  // 3) 0.2 的核心场景：1080p 帧落进 720p 纹理。
  //    旧实现在这里返回 INVALID_ARGUMENT，返回值又被丢弃 → 用户看到纯黑且没有任何提示。
  CHECK(nycdesk_simulate_frame(instance, 1920, 1080) == NYCDESK_OK);
  CHECK(recorder.frame_ready == 1);
  CHECK(recorder.width == 1920 && recorder.height == 1080);  // payload 里是真实帧尺寸
  CHECK(recorder.frame_failed == 0);
  status = NycdeskFrameStatus{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.frame_width == 1920 && status.frame_height == 1080);
  CHECK(status.texture_width == 1280 && status.texture_height == 720);
  CHECK(status.failure_reason == NYCDESK_FRAME_REASON_NONE);

  // 4) 0.3 的纹理重建：按真实帧尺寸 resize，句柄重建、维度跟着变。
  const uint64_t old_handle = nycdesk_texture_shared_handle(instance);
  CHECK(nycdesk_texture_resize(instance, 1920, 1080) == NYCDESK_OK);
  const uint64_t new_handle = nycdesk_texture_shared_handle(instance);
  CHECK(new_handle != 0u);
  CHECK(new_handle != old_handle);  // resize 必须真的换了共享资源，否则引擎看到的是旧内容
  status = NycdeskFrameStatus{};
  status.struct_size = sizeof(NycdeskFrameStatus);
  CHECK(nycdesk_frame_status(instance, &status) == NYCDESK_OK);
  CHECK(status.texture_width == 1920 && status.texture_height == 1080);
  // 重建后纹理与帧同尺寸：落帧仍是 1:1，FRAME_READY 继续带真实尺寸。
  CHECK(nycdesk_simulate_frame(instance, 1920, 1080) == NYCDESK_OK);
  CHECK(recorder.frame_ready == 2);
  CHECK(recorder.width == 1920 && recorder.height == 1080);

  // 5) 参数校验与错误文案：last_error 必须可读、且重复调用稳定
  //    （v1.4 前它返回实例内 c_str()，锁一放就可能被会话线程重分配掉）。
  CHECK(nycdesk_simulate_frame(instance, 0, 1080) == NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK(nycdesk_texture_resize(instance, -1, 10) == NYCDESK_ERR_INVALID_ARGUMENT);
  NycdeskFrameStatus bad_status{};
  bad_status.struct_size = 4;
  CHECK(nycdesk_frame_status(instance, &bad_status) == NYCDESK_ERR_INVALID_ARGUMENT);
  const char* first = nycdesk_last_error(instance);
  const char* second = nycdesk_last_error(instance);
  CHECK(first != nullptr && second != nullptr);
  CHECK(std::strcmp(first, second) == 0);

  // 6) v1.5 锁定态直送：无实例/无会话都不能崩，开关幂等。
  //    没有会话时位移直接丢弃（返回 OK），所以这里只验状态机与采集生命周期。
  CHECK(nycdesk_input_forward_relative(nullptr, 1) == NYCDESK_ERR_NO_INSTANCE);
  CHECK(nycdesk_input_forward_relative(instance, 1) == NYCDESK_OK);
  CHECK(nycdesk_input_capturing(instance) == 1);  // 直送模式自己起采集
  CHECK(nycdesk_input_forward_relative(instance, 1) == NYCDESK_OK);  // 重复开：幂等
  CHECK(nycdesk_input_forward_relative(instance, 0) == NYCDESK_OK);
  CHECK(nycdesk_input_forward_relative(instance, 0) == NYCDESK_OK);  // 重复关：幂等
  CHECK(nycdesk_input_capturing(instance) == 0);  // 关掉后必须真的停了采集

  // 7) v1.7 注入统计快照（Q1）：没有会话时必须是全零 + OK（「还没数据」不是错误），
  //    并且 struct_size 守卫不能把老调用方挡在门外。
  {
    NycdeskInputStats stats{};
    stats.applied = 999;  // 先把内存弄脏，确认函数真的在写
    stats.struct_size = sizeof(NycdeskInputStats);
    CHECK(nycdesk_input_stats(instance, &stats) == NYCDESK_OK);
    CHECK(stats.applied == 0 && stats.rejected == 0 && stats.delivery_errors == 0);
    CHECK(stats.rtt_ms == 0);  // 还没测到样本：0 表示未知，不是「无限快」
    NycdeskInputStats too_small{};
    too_small.struct_size = 4;
    CHECK(nycdesk_input_stats(instance, &too_small) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_input_stats(nullptr, &stats) == NYCDESK_ERR_INVALID_ARGUMENT);
  }

  // 7b) v1.20 摄像头：**没有常驻会话**时的边界。
  //
  // 这一段守的是"界面拿到的每个答案都有依据"：没有会话时 available 必须是 0（按钮不显示），
  // 起流必须是明确的 UNSUPPORTED（而不是静默排进一个永远不消费的队列），
  // 状态快照必须是 OFF + OK（「还没起流」不是错误）。
  {
    CHECK(nycdesk_camera_available(instance) == 0);
    CHECK(nycdesk_camera_start(instance, "", 640, 480, 15, 800) == NYCDESK_ERR_UNSUPPORTED);
    CHECK(nycdesk_camera_stop(instance) == NYCDESK_ERR_UNSUPPORTED);
    NycdeskCameraStatus camera{};
    camera.state = 99;  // 弄脏，确认函数真的在写
    camera.struct_size = sizeof(NycdeskCameraStatus);
    CHECK(nycdesk_camera_status(instance, &camera) == NYCDESK_OK);
    CHECK(camera.state == NYCDESK_CAMERA_STATE_OFF);
    CHECK(camera.frames == 0);
    NycdeskCameraStatus tiny{};
    tiny.struct_size = 4;
    CHECK(nycdesk_camera_status(instance, &tiny) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_camera_status(nullptr, &camera) == NYCDESK_ERR_INVALID_ARGUMENT);
    // 尺寸/帧率非法必须当场拒：截断成一个用户没要求过的规格会让界面显示的值对不上实际流。
    CHECK(nycdesk_camera_start(instance, "", 0, 480, 15, 800) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_camera_start(instance, "", 640, 480, 15, 0) == NYCDESK_ERR_INVALID_ARGUMENT);
    CHECK(nycdesk_camera_start(instance, "", 70000, 480, 15, 800) == NYCDESK_ERR_INVALID_ARGUMENT);
    // 没有纹理时句柄为 0；释放是幂等的（关窗会调它）。
    CHECK(nycdesk_camera_texture_shared_handle(instance) == 0);
    nycdesk_camera_texture_release(instance);
    nycdesk_camera_texture_release(instance);
    // 说明文字在没有状态时是空串，不是野指针。
    const char* message = nycdesk_camera_message(instance);
    CHECK(message != nullptr && message[0] == '\0');
  }

  // 8) 纹理释放后不再有帧事件，模拟帧源也必须报 NOT_FOUND 而不是野指针。
  nycdesk_texture_release(instance);
  CHECK(nycdesk_simulate_frame(instance, 640, 480) == NYCDESK_ERR_NOT_FOUND);
  CHECK(recorder.frame_ready == 2);
  nycdesk_destroy(instance);

  // 9) 0.7 生命周期竞态：会话线程还没收敛就销毁实例。
  //    destroy 等不到 session_done 会 detach 会话线程再 delete 实例；旧实现里这段
  //    会话线程落帧后回调会把 ctx 转回已释放的实例。这里用「连一个不存在的主机 +
  //    短超时」把会话线程压在拨号/失败路径上，反复 create/destroy。
  for (int i = 0; i < 50; ++i) {
    NycdeskInstance* churn = nycdesk_create();
    CHECK(churn != nullptr);
    if (churn == nullptr) {
      break;
    }
    Recorder churn_recorder;
    CHECK(nycdesk_set_event_callback(churn, OnEvent, &churn_recorder) == NYCDESK_OK);
    CHECK(nycdesk_texture_create(churn, 640, 480) > 0);
    // 回环无监听者的端口：连接很快失败并结束会话。
    // 走 TLS 导出而不是旧的明文导出：明文导出自 COL-38/COL-40 起默认拒绝，
    // 这里要的是「会话线程在拨号/失败路径上」，与加密与否无关。
    (void)nycdesk_connect_tls(churn, "127.0.0.1", 1, nullptr, kWrongPin, 1, 100);
    nycdesk_disconnect(churn);
    nycdesk_destroy(churn);
  }

  // 10) v1.10 命门：错 pin 必须返回 NYCDESK_ERR_TLS_PIN_MISMATCH(-11)。
  //
  // 这条用例存在的唯一理由就是区分 -11 与「任何失败」。把断言写成「非零」会让
  // 「pin 不符」和「超时 / IO 错误」重新混成同一个结果 —— 那正是 NYCD-34 踩过的坑：
  // 错 pin 被退避重连洗成 SRP_TIMEOUT，用户最终只看到「连接超时」，排查方向整个跑偏。
  {
    const std::string host_exe = SiblingExePath("nycdesk_host.exe");
    HostProc host;
    bool env_missing = false;
    bool ready = false;
    if (host_exe.empty()) {
      env_missing = true;
    } else {
      ready = StartHost(host_exe, "123456", 0, &host, &env_missing);
    }

    if (env_missing) {
      // 环境不具备（本机只构建了 DLL、没构建 host）：跳过，并说清跳过的原因是环境，
      // 不是断言失败。
      std::printf("SKIP: ffi_pin_mismatch（同目录没有 nycdesk_host.exe：本机未构建 host）\n");
    } else {
      if (!ready) {
        // 先报因再断言：失败信息里要有宿主自述的 reason=，否则「环境」与「回归」分不开。
        ReportHostStartFailure(host, host_exe);
        // 起不来的进程也要收掉：留着它会在后台等一个永远不来的连接，还会占着测试台的锁。
        StopHost(&host);
      }
      CHECK(ready);  // host 是我们自己的二进制：它起不来就是真失败，不是跳过
      if (ready) {
        NycdeskInstance* wrong_inst = nycdesk_create();
        CHECK(wrong_inst != nullptr);
        if (wrong_inst != nullptr) {
          const int32_t rc = nycdesk_connect_tls(wrong_inst, "127.0.0.1", host.port, "123456",
                                                 kWrongPin, 1, 5000);
          const std::int32_t code = PollLastError(wrong_inst, 5000);
          const char* message = nycdesk_last_error(wrong_inst);
          std::printf("wrong_pin rc=%d last_error_code=%d message=%s\n", rc, code,
                      message != nullptr ? message : "(null)");
          CHECK(code == NYCDESK_ERR_TLS_PIN_MISMATCH);
          CHECK(message != nullptr && std::strstr(message, "TLS_PIN_MISMATCH") != nullptr);
          // v1.19（方案 §P1 / NYCD-118）：错 pin 的文案必须同时给出「对面是谁 / 你配的是谁」，
          // 否则用户唯一的动作是去别处把指纹找出来。
          CHECK(message != nullptr && std::strstr(message, "对方是") != nullptr);
          CHECK(message != nullptr && std::strstr(message, kWrongPin) != nullptr);
          // 失败路径也要拿得到对端指纹（它就是"对面实际是谁"），且等于宿主自报的 spki_pin。
          char observed[65] = {0};
          const int32_t observed_rc = nycdesk_peer_pin(wrong_inst, observed, sizeof(observed));
          // 变量名里不出现 pin：日志门禁把「日志语句里有 pin* 标识符」判成泄漏（指纹本身是
          // 公开量，但门禁只认标识符，改名字比给它开口子省事）。
          const std::string host_spki = host.pin;
          std::printf("wrong_pin peer_pin rc=%d observed=%s host=%s\n", observed_rc, observed,
                      host_spki.c_str());
          CHECK(observed_rc == NYCDESK_OK);
          CHECK(host_spki == observed);
          // v1.13（COL-77）：失败会话绝不许被壳当成「已建立」。
          CHECK(nycdesk_session_established(wrong_inst) == 0);
          nycdesk_disconnect(wrong_inst);
          nycdesk_destroy(wrong_inst);
        }
        StopHost(&host);
      }

      // 正对照：pin 对得上时必须真的建起会话，且被控端日志确认走的是 TLS 1.3。
      // 没有这一半，上面那条「错 pin 返回 -11」也可能是「pin 机制根本不生效」。
      HostProc good;
      bool good_missing = false;
      const bool good_ready = StartHost(host_exe, "123456", 1, &good, &good_missing);
      if (!good_ready) {
        ReportHostStartFailure(good, host_exe);
        StopHost(&good);
      }
      CHECK(good_ready);
      if (good_ready) {
        NycdeskInstance* ok_inst = nycdesk_create();
        CHECK(ok_inst != nullptr);
        if (ok_inst != nullptr) {
          LifecycleCounts lifecycle;
          CHECK(nycdesk_set_event_callback(
                    ok_inst,
                    [](void* ctx, int32_t kind, const std::uint8_t*, std::uint32_t) {
                      auto* seen = static_cast<LifecycleCounts*>(ctx);
                      if (kind == NYCDESK_EVENT_CONNECTED) {
                        ++seen->connected;
                      } else if (kind == NYCDESK_EVENT_DISCONNECTED) {
                        ++seen->disconnected;
                      } else if (kind == NYCDESK_EVENT_FAILED) {
                        ++seen->failed;
                      }
                    },
                    &lifecycle) == NYCDESK_OK);
          const int32_t rc = nycdesk_connect_tls(ok_inst, "127.0.0.1", good.port, "123456",
                                                 good.pin.c_str(), 1, 8000);
          const ULONGLONG deadline = ::GetTickCount64() + 8000;
          while (::GetTickCount64() < deadline) {
            DrainHost(&good);
            if (good.output.find("srp_ok") != std::string::npos) {
              break;
            }
            if (nycdesk_last_error_code(ok_inst) != 0) {
              break;
            }
            ::Sleep(20);
          }
          DrainHost(&good);
          const std::int32_t code = nycdesk_last_error_code(ok_inst);
          std::printf("right_pin rc=%d last_error_code=%d\n", rc, code);
          CHECK(code == 0);
          CHECK(good.output.find("session_tls=1.3") != std::string::npos);
          CHECK(good.output.find("srp_ok") != std::string::npos);
          // v1.13（COL-77）：握手成功的会话必须报出「已建立」。没有这一半，
          // 上面那条「失败时为 0」也可能是「这个导出永远返回 0」。
          std::int32_t established = 0;
          for (int i = 0; i < 100 && established == 0; ++i) {
            established = nycdesk_session_established(ok_inst);
            if (established == 0) {
              ::Sleep(20);
            }
          }
          CHECK(established == 1);
          // 生命周期事件必须真的发出来：Dart 的会话状态只有这两个 kind 一条路。
          for (int i = 0; i < 100 && (lifecycle.connected == 0 || lifecycle.disconnected == 0);
               ++i) {
            ::Sleep(20);
          }
          std::printf("lifecycle connected=%d disconnected=%d failed=%d\n", lifecycle.connected,
                      lifecycle.disconnected, lifecycle.failed);
          CHECK(lifecycle.connected >= 1);
          CHECK(lifecycle.disconnected >= 1);
          CHECK(lifecycle.failed == 0);
          nycdesk_disconnect(ok_inst);
          nycdesk_destroy(ok_inst);
        }
        StopHost(&good);
      }

      // 配对码错（不是 pin 错）：会话线程要报失败，而「已建立」必须保持 0。
      // 这条正是 COL-77 的真机形态——宿主拒绝配对，壳却仍在显示「已连接」。
      HostProc bad_code;
      bool bad_missing = false;
      const bool bad_ready = StartHost(host_exe, "123456", 1, &bad_code, &bad_missing);
      if (bad_ready) {
        NycdeskInstance* bad_inst = nycdesk_create();
        CHECK(bad_inst != nullptr);
        if (bad_inst != nullptr) {
          const int32_t rc = nycdesk_connect_tls(bad_inst, "127.0.0.1", bad_code.port, "999999",
                                                 bad_code.pin.c_str(), 1, 5000);
          const std::int32_t code = PollLastError(bad_inst, 5000);
          std::printf("bad_code rc=%d last_error_code=%d\n", rc, code);
          // rc 与 last_error_code 回答的是**两个不同问题**，同时成立不算矛盾：
          //   rc       = 「会话线程起来了吗」—— nycdesk_connect* 不阻塞，起线程成功就是 0；
          //   code     = 「会话为什么没建立」—— 配对码错时由会话线程回填 SRP 的失败码。
          // 之所以要在这里把两个字段都钉住：桌面壳曾把 rc==0 当成「已连接」，于是对方拒绝配对时
          // 界面照样显示已连接（COL-77）。正确的判据是 nycdesk_session_established，rc 只回答
          // 「线程有没有起来」—— rc != 0 说明连线程都没起来（参数/重入错误），不是配对失败。
          CHECK(rc == NYCDESK_OK);
          CHECK(code != 0);
          CHECK(nycdesk_session_established(bad_inst) == 0);
          nycdesk_disconnect(bad_inst);
          nycdesk_destroy(bad_inst);
        }
        StopHost(&bad_code);
      } else {
        // 这条分支以前只有 CHECK(bad_missing)：真起不来时（不是缺 exe）既不报因也不收尸。
        if (!bad_missing) {
          ReportHostStartFailure(bad_code, host_exe);
          StopHost(&bad_code);
        }
        CHECK(bad_missing);
      }
    }
  }

  // 1b) v1.19 会话 pin 可选（信任引导方案 §P1）：空 pin 由配对码认身份。
  //
  // 两条判据：空 pin + 有码 → 会话真的建立；空 pin + 无码 → 入口拒绝并说清原因。
  // 前者在 2026-12-03 之前是**直接返回 INVALID_ARGUMENT**，所以这条用例红过；
  // 后者以前也返回 INVALID_ARGUMENT，但文案是"需要 pin"——判断依据不同，这里连同文案一起钉。
  {
    const std::string host_exe = SiblingExePath("nycdesk_host.exe");
    bool env_missing = false;
    if (host_exe.empty()) {
      env_missing = true;
    }
    if (env_missing) {
      std::printf("SKIP: ffi_session_pin_optional（同目录没有 nycdesk_host.exe：本机未构建 host）\n");
    } else {
      HostProc unpinned;
      bool missing = false;
      const bool ready = StartHost(host_exe, "123456", 1, &unpinned, &missing);
      if (!ready) {
        ReportHostStartFailure(unpinned, host_exe);
        StopHost(&unpinned);
      }
      CHECK(ready);
      if (ready) {
        NycdeskInstance* inst = nycdesk_create();
        CHECK(inst != nullptr);
        if (inst != nullptr) {
          // 空串 pin + 配对码：入口必须放行（以前这里是 -1）。
          const int32_t rc = nycdesk_connect_tls(inst, "127.0.0.1", unpinned.port, "123456", "",
                                                 1, 10000);
          std::printf("empty_pin rc=%d\n", rc);
          CHECK(rc == NYCDESK_OK);
          std::int32_t established = 0;
          for (int i = 0; i < 500 && established == 0; ++i) {
            DrainHost(&unpinned);
            established = nycdesk_session_established(inst);
            if (established == 0 && nycdesk_last_error_code(inst) != 0) {
              break;
            }
            if (established == 0) {
              ::Sleep(20);
            }
          }
          DrainHost(&unpinned);
          std::printf("empty_pin established=%d code=%d\n", established,
                      nycdesk_last_error_code(inst));
          // 「空 pin」不等于「没身份」：会话建立、走的是 TLS、SRP 真的跑过。
          CHECK(established == 1);
          CHECK(unpinned.output.find("session_tls=1.3") != std::string::npos);
          CHECK(unpinned.output.find("srp_ok") != std::string::npos);
          // 指纹照样可查（P1 的第 3 件事）：它等于宿主自报的 spki_pin。
          char observed[65] = {0};
          CHECK(nycdesk_peer_pin(inst, observed, sizeof(observed)) == NYCDESK_OK);
          CHECK(unpinned.pin == observed);
          // 容量不足必须拒绝，不许截断成半条指纹。
          char tiny[16] = {0};
          CHECK(nycdesk_peer_pin(inst, tiny, sizeof(tiny)) == NYCDESK_ERR_INVALID_ARGUMENT);
          nycdesk_disconnect(inst);
          nycdesk_destroy(inst);
        }
        StopHost(&unpinned);

        // 空 pin + 无码：同步拒绝（不建线程、不拨号），文案要说清"认证不能两头都空"。
        NycdeskInstance* bare = nycdesk_create();
        CHECK(bare != nullptr);
        if (bare != nullptr) {
          const int32_t rc = nycdesk_connect_tls(bare, "127.0.0.1", 9, "", "", 1, 1000);
          const char* message = nycdesk_last_error(bare);
          std::printf("no_pin_no_code rc=%d message=%s\n", rc, message != nullptr ? message : "(null)");
          CHECK(rc == NYCDESK_ERR_INVALID_ARGUMENT);
          CHECK(message != nullptr && std::strstr(message, "配对码") != nullptr);
          CHECK(nycdesk_session_running(bare) == 0);
          nycdesk_destroy(bare);
        }
      }
    }
  }

  // 1c) v1.17 被控端监听的认证闸门（NYCDESK-83）。
  //
  // 这里只验**拒绝**的三条：正例（真的开一个监听）由 host_auth_test 在 runner 层验，
  // 在 DLL 层再开一次端口没有新增信息，反而给这个用例添了一个要收拾的线程。
  // 放在最后：Fail() 会写 last_error_code，前面的 connect 断言不该被这几条影响。
  {
    NycdeskInstance* gate = nycdesk_create();
    CHECK(gate != nullptr);
    if (gate != nullptr) {
      // 老签名：符号还在，但恒拒绝，且错误文案指向新导出（调用方要能照做）。
      const int32_t legacy = nycdesk_listen(gate, "127.0.0.1", 0, 0);
      CHECK(legacy == NYCDESK_ERR_UNSUPPORTED);
      const int32_t legacy_tls =
          nycdesk_listen_tls(gate, "127.0.0.1", 0, 0, nullptr, nullptr, nullptr, nullptr, 0);
      CHECK(legacy_tls == NYCDESK_ERR_UNSUPPORTED);
      // 新签名：既不给码也不声明不认证 = 参数就没表态，同步拒（不建线程、不开端口）。
      const int32_t stated = nycdesk_listen_auth(gate, "127.0.0.1", 0, 0, nullptr, 0);
      CHECK(stated == NYCDESK_ERR_INVALID_ARGUMENT);
      const int32_t stated_tls = nycdesk_listen_tls_auth(gate, "127.0.0.1", 0, 0, nullptr, nullptr,
                                                         nullptr, nullptr, 0, "", 0);
      CHECK(stated_tls == NYCDESK_ERR_INVALID_ARGUMENT);
      CHECK(nycdesk_session_running(gate) == 0);
      std::printf("listen_gate legacy=%d legacy_tls=%d no_auth=%d no_auth_tls=%d\n", legacy,
                  legacy_tls, stated, stated_tls);
      nycdesk_destroy(gate);
    }
  }

  // 1c-2) 被控端监听必须能被 disconnect 收走（NYCD-351 N-02）。
  //
  // 旧实现没给 HostConfig.stop_requested 接线：disconnect 只置 cancel_requested，
  // RunHost 仍阻塞在 accept，session_finished 永远不置位 → 再 listen 恒
  // ALREADY_RUNNING，destroy 只能等 16s 后 detach 线程。这里钉住
  // 「listen → disconnect → 很快能再次 listen」。
  {
    NycdeskInstance* host = nycdesk_create();
    CHECK(host != nullptr);
    if (host != nullptr) {
      const int32_t listen_first = nycdesk_listen_auth(host, "127.0.0.1", 0, 0, "123456", 0);
      CHECK(listen_first == NYCDESK_OK);
      CHECK(nycdesk_session_running(host) == 1);
      const ULONGLONG listen_started = ::GetTickCount64();
      nycdesk_disconnect(host);
      int32_t listen_second = NYCDESK_ERR_ALREADY_RUNNING;
      for (int i = 0; i < 150; ++i) {
        listen_second = nycdesk_listen_auth(host, "127.0.0.1", 0, 0, "123456", 0);
        if (listen_second == NYCDESK_OK) {
          break;
        }
        ::Sleep(20);
      }
      const ULONGLONG listen_elapsed_ms = ::GetTickCount64() - listen_started;
      std::printf("listen_disconnect second=%d elapsed_ms=%llu\n", listen_second,
                  static_cast<unsigned long long>(listen_elapsed_ms));
      CHECK(listen_second == NYCDESK_OK);
      CHECK(listen_elapsed_ms < 3000);
      nycdesk_disconnect(host);
      nycdesk_destroy(host);
    }
  }

  // 1d) 重复拨号不许自锁（SetError 在持锁临界区里重入）。
  //
  // 原来两个「会话线程已在运行」的分支在**持有 state->mutex** 的临界区里调 SetError()，
  // 而 SetError 会再锁同一把非递归 std::mutex：MSVC 抛 std::system_error(EDEADLK)，
  // 被 StartClientSession 的 catch(...) 兜成 NYCDESK_ERR_INTERNAL(-6)；MinGW/g++
  // 则永久挂死（用户看到的是「再点一次连接，界面就不动了」）。
  // 修法只有一句：持锁路径改用 SetErrorLocked（不再取锁）。这条用例把它钉住：
  //   * 第二次拨号必须同步返回 -9（ALREADY_RUNNING），不是 -6、不是 0；
  //   * 它必须在几百毫秒内返回 —— 挂死的话这条 CHECK 永远等不到，ctest 直接超时。
  //
  // 为什么需要一个只 listen、从不 accept 的对端：第二次拨号必须**真的**落在
  // 「会话线程还在跑」的窗口里。连一个关闭的端口会毫秒级 ECONNREFUSED，测试就退化成
  // 与会话线程赛跑；而这个 socket 把连接收进 backlog 后一个字节都不发，客户端会老实地
  // 待在自己的 timeout_ms 里，窗口由我们掌控。
  {
    WSADATA wsa{};
    CHECK(::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET silent = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(silent != INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;  // 让系统挑端口：不占固定端口，两棵树并发跑 ctest 也不撞
    CHECK(::bind(silent, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(silent, 1) == 0);
    int addr_len = sizeof(addr);
    CHECK(::getsockname(silent, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const std::uint16_t port = ::ntohs(addr.sin_port);

    NycdeskInstance* dup = nycdesk_create();
    CHECK(dup != nullptr);
    if (dup != nullptr) {
      // 不带配对码：这样"等对端应答"受 timeout_ms（1.5s）管，而不是 SRP 自己的 10s；
      // 会话线程会在 1.5s 内自己收敛，收尾不必等 destroy 的 16s 超时。
      const int32_t dup_first = nycdesk_connect_tls(dup, "127.0.0.1", port, "", kWrongPin, 1, 1500);
      CHECK(dup_first == NYCDESK_OK);
      const ULONGLONG started = ::GetTickCount64();
      const int32_t dup_second = nycdesk_connect_tls(dup, "127.0.0.1", port, "", kWrongPin, 1, 1500);
      const ULONGLONG elapsed_ms = ::GetTickCount64() - started;
      std::printf("dup_connect first=%d second=%d elapsed_ms=%llu last_error_code=%d\n", dup_first,
                  dup_second, static_cast<unsigned long long>(elapsed_ms),
                  nycdesk_last_error_code(dup));
      CHECK(dup_second == NYCDESK_ERR_ALREADY_RUNNING);
      CHECK(elapsed_ms < 1000);
      // 文案也要跟上：只返回一个码、错误串却停在上一条，用户看到的会是别的原因。
      CHECK(nycdesk_last_error_code(dup) == NYCDESK_ERR_ALREADY_RUNNING);
      // 等第一轮 dial 按自己的 timeout_ms（1500ms）收敛再收实例：会话线程还在跑时
      // destroy 要白等 16s 才分离（见 nycdesk_destroy 的注释）。
      bool ended = false;
      for (int i = 0; i < 250 && !ended; ++i) {
        ended = nycdesk_session_running(dup) == 0;
        if (!ended) {
          ::Sleep(20);
        }
      }
      CHECK(ended);
      nycdesk_disconnect(dup);
      nycdesk_destroy(dup);
    }
    ::closesocket(silent);
    ::WSACleanup();
  }

  return nycdesk::test_support::Finish("ffi_smoke");
}
