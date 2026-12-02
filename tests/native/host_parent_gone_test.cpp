// 会话进行中父进程消失 → 端到端（NYCD-95）。
//
// 为什么要这一条：NYCD-92 给宿主加了 `--parent-pid` 看门狗，但**只有代码路径**——
// 会话循环顶部读 `stop_requested` 的那条分支（host_runner.cpp）此前没有任何东西守着它。
// 空闲等人连的那一段有验收（`apps/desktop_ui/test/host_instance_e2e_test.dart`），
// 正在被控时父进程消失这一段没有。这是目前最贵的缺口：它一旦坏，用户看到的是
// "远端松手了，本机这个键永远按着"（强杀把放键路径一起带走）。
//
// 四个断言，缺一不可，且**不许**拿注入计数顶替任何一条（NYCD-21：`applied=20 rejected=0`
// 一切正常、目标窗口零 keydown）：
//   1. 宿主 **exit 0** —— 强杀（TerminateProcess / Job 的 KILL_ON_JOB_CLOSE）拿不到这个码；
//   2. `session.done` 真的出现 —— 上层要知道"这条会话是怎么结束的"；
//   3. 实例记录文件被删 —— 强杀会把它留在盘上，下一任只能去捡无主锁（lock=adopted）；
//   4. **按下的那个键真的被抬起** —— 断言具体扫描码，而且这次抬起必须带 `release_all` 前缀：
//      管道自己的 2 秒卡键看门狗也会补抬（stuck_key_released），不带 release_all 前缀，
//      所以只断言"看到 keyup"会把两种截然不同的原因混成一个。
//
// 为什么是两个真进程 + 一段真会话：进程内跑 RunHost 量不到退出码；`--echo-only` 根本不经过
// 注入后端（等于把被测对象短路，CREW 的硬教训）。这里用的是**同一份 common 会话层**：
// 真 TCP、真 SRP（不是"声明不认证"绕过 authgate）、真 InputPipeline、真 HostInstance 锁。
// 只有"注入这一跳到 OS"换成了记录型后端，断言因此落在**平台边界**（哪个扫描码被抬起），
// 而不是落在管道计数上。真实 SendInput 的落点只能在有窗口的真机上手工验
// （docs/test-injection-gate.md），本文件不冒充那一层。
//
// 运行：ctest -R host_parent_gone（MinGW 与 MSVC 两侧都注册；子进程路径由 CMake 传进来）。

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/input/keymap.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::SteadyClock;


constexpr const char* kPairCode = "310002";
constexpr unsigned kExitTimeoutMs = 20000;
constexpr unsigned kPressTimeoutMs = 1500;  // 必须 < 管道的 2 s 卡键看门狗

std::wstring Widen(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
  if (length <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
  return wide;
}

std::string Narrow(const std::wstring& wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  std::string utf8(static_cast<std::size_t>(length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                        nullptr, nullptr);
  return utf8;
}

std::string ReadTextFile(const std::string& path) {
  // Win32 + 显式共享标志：文件由**另一个进程**持有（记录型后端正在写、宿主还在跑），
  // 默认的独占打开会让读取失败，而"读不到"与"没有内容"在断言里长得一模一样。
  HANDLE file = ::CreateFileW(Widen(path).c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return std::string();
  }
  std::string text;
  char buffer[4096];
  DWORD got = 0;
  while (::ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
    text.append(buffer, got);
  }
  ::CloseHandle(file);
  return text;
}

bool Contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

// 一个我们起的进程 + 它的合并日志。输出落到**文件**而不是管道：宿主日志量大，
// 管道写满会把被测进程卡住，那种"它自己不动了"会与被验的路径混在一起。
class ChildProcess {
 public:
  ChildProcess() = default;
  ChildProcess(const ChildProcess&) = delete;
  ChildProcess& operator=(const ChildProcess&) = delete;
  // 析构即收工：用例提前 return / 断言失败也不许留下自己起的进程
  // （CREW：测试不许在用户机器上留持久状态；子进程还会把我们这条 stdout 管道一直撑着）。
  ~ChildProcess() {
    Kill();
    Close();
  }

  bool Start(const std::string& exe, const std::string& arguments, const std::string& log_path) {
    log_path_ = log_path;
    SECURITY_ATTRIBUTES inheritable{};
    inheritable.nLength = sizeof(inheritable);
    inheritable.bInheritHandle = TRUE;
    HANDLE log = ::CreateFileW(Widen(log_path).c_str(), GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
      log = nullptr;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = log;
    startup.hStdError = log;
    std::wstring command = L"\"" + Widen(exe) + L"\" " + Widen(arguments);
    PROCESS_INFORMATION info{};
    const BOOL created = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr,
                                          log != nullptr, CREATE_NO_WINDOW, nullptr, nullptr,
                                          &startup, &info);
    // 父子关系刻意**不**建立在 Job 上：Job 的收工是强杀，而本用例要验的正是"不靠强杀"。
    if (log != nullptr) {
      ::CloseHandle(log);
    }
    if (!created) {
      return false;
    }
    ::CloseHandle(info.hThread);
    process_ = info.hProcess;
    pid_ = info.dwProcessId;
    return true;
  }

  unsigned long pid() const { return pid_; }

  bool alive() const {
    return process_ != nullptr && ::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
  }

  // 等它自己退出；返回是否在超时内退出，退出码写进 *code。
  bool WaitExit(unsigned timeout_ms, int* code) {
    if (process_ == nullptr) {
      return false;
    }
    if (::WaitForSingleObject(process_, timeout_ms) != WAIT_OBJECT_0) {
      return false;
    }
    DWORD exit_code = 0;
    if (!::GetExitCodeProcess(process_, &exit_code)) {
      return false;
    }
    if (code != nullptr) {
      *code = static_cast<int>(exit_code);
    }
    return true;
  }

  // 扮演"桌面壳被强杀"。故意用 TerminateProcess 而不是温和退出：用户那边崩溃、任务管理器
  // 结束进程都是这条路径，而它拿不到 exit 0、也不给宿主任何清理机会。
  void Kill() {
    if (process_ != nullptr && alive()) {
      ::TerminateProcess(process_, 1);
    }
    if (process_ != nullptr) {
      ::WaitForSingleObject(process_, 5000);
    }
  }

  std::string log() const { return log_path_.empty() ? std::string() : ReadTextFile(log_path_); }

  bool WaitForLog(const std::string& needle, unsigned timeout_ms) const {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
      if (Contains(log(), needle)) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
  }

 private:
  void Close() {
    if (process_ != nullptr) {
      ::CloseHandle(process_);
      process_ = nullptr;
    }
  }

  HANDLE process_{nullptr};
  unsigned long pid_{0};
  std::string log_path_;
};

// 临时目录 + 出错也要删（CREW：测试不许在用户机器上留持久状态）。
class TempTree {
 public:
  TempTree() {
    wchar_t base[MAX_PATH] = {};
    const DWORD length = ::GetTempPathW(MAX_PATH, base);
    const unsigned long long stamp =
        static_cast<unsigned long long>(::GetTickCount64()) * 1000ull + ::GetCurrentProcessId();
    std::wstring path = std::wstring(base, length) + L"nycdesk-parent-gone-" +
                        std::to_wstring(stamp);
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path), error);
    path_ = Narrow(path);
  }
  ~TempTree() {
    std::error_code error;
    std::filesystem::remove_all(std::filesystem::path(Widen(path_)), error);
  }
  std::string path() const { return path_; }
  std::string sub(const std::string& name) const {
    std::error_code error;
    const std::filesystem::path child = std::filesystem::path(Widen(path_)) / Widen(name);
    std::filesystem::create_directories(child, error);
    return Narrow(child.wstring());
  }
  std::string file(const std::string& relative) const {
    return Narrow((std::filesystem::path(Widen(path_)) / Widen(relative)).wstring());
  }

 private:
  std::string path_;
};

// 等宿主自己退出，同时推进客户端通道（理由见调用点的注释）。
bool WaitHostExitWhileTicking(ChildProcess& host, nycdesk::transport::Channel& channel,
                              nycdesk::Clock& clock, unsigned timeout_ms, int* code) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    (void)channel.Tick(clock.NowUs() / 1000u);
    if (host.WaitExit(0, code)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

std::vector<std::string> InstanceRecords(const std::string& dir) {
  std::vector<std::string> names;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(Widen(dir)),
                                                               error)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string name = Narrow(entry.path().filename().wstring());
    if (name.rfind("host-instance-", 0) == 0) {
      names.push_back(name);
    }
  }
  return names;
}

// 从宿主日志里取 `port=<n>`（端口 0 = 内核分配，真实端口只有它自己知道）。
int ParsePort(const std::string& log) {
  const std::string marker = "\nport=";
  const std::size_t at = log.find(marker);
  if (at == std::string::npos) {
    return 0;
  }
  return std::atoi(log.c_str() + at + marker.size());
}

}  // namespace

TEST(host_parent_gone_releases_keys_mid_session) {
  const char* child_exe = NYCDESK_HOST_GONE_CHILD;
  CHECK(std::filesystem::exists(std::filesystem::path(Widen(child_exe))));

  TempTree tree;
  const std::string instance_dir = tree.sub("instances");
  const std::string identity_dir = tree.sub("identity");
  const std::string record_path = tree.file("input-record.txt");

  // 'A' 的 set-1 扫描码由**产品自己的表**翻译，不在夹具里另写一个 0x1E：
  // 夹具与实现各写一份坐标/编码是 NYCD-18 的根因（33 个用例全绿、真机一个都不落）。
  nycdesk::ScanCode scan_a = 0;
  CHECK(nycdesk::input::TryVkToScanCode('A', &scan_a));
  CHECK(scan_a != 0);
  char expect_down[32] = {};
  char expect_up[32] = {};
  std::snprintf(expect_down, sizeof(expect_down), "key down scan=0x%04X", static_cast<unsigned>(scan_a));
  std::snprintf(expect_up, sizeof(expect_up), "key up scan=0x%04X", static_cast<unsigned>(scan_a));

  // ---- 1) 桌面壳（父进程）与宿主 ----
  ChildProcess shell;
  CHECK(shell.Start(child_exe, "--shell-sleep-ms 120000", tree.file("shell.log")));
  CHECK(shell.pid() != 0);
  CHECK(shell.WaitForLog("shell_ready", 5000));

  ChildProcess host;
  char host_args[1024] = {};
  std::snprintf(host_args, sizeof(host_args),
                "--parent-pid %lu --port 0 --instance-dir \"%s\" --identity-dir \"%s\" "
                "--require-code %s --record \"%s\"",
                shell.pid(), instance_dir.c_str(), identity_dir.c_str(), kPairCode,
                record_path.c_str());
  CHECK(host.Start(child_exe, host_args, tree.file("host.log")));
  CHECK(host.WaitForLog("child_ready lock=acquired", 10000));
  CHECK(host.WaitForLog("host_parent_watch parent_pid=", 5000));
  CHECK(host.WaitForLog("\nport=", 10000));

  // 先证明"好东西存在"再断言"坏东西不在"（CREW：`grep -c X = 0` 也被"什么都没输出"满足）：
  // 记录必须已经写下来，而且带着父进程 PID。
  const std::vector<std::string> records = InstanceRecords(instance_dir);
  CHECK_EQ(records.size(), static_cast<std::size_t>(1));
  if (!records.empty()) {
    const std::string body =
        ReadTextFile(Narrow((std::filesystem::path(Widen(instance_dir)) /
                             Widen(records.front()))
                                .wstring()));
    CHECK(Contains(body, "parent_pid=" + std::to_string(shell.pid())));
  }

  const int port = ParsePort(host.log());
  CHECK(port > 0);
  if (port <= 0) {
    return;
  }

  // ---- 2) 真会话：真 TCP + 真 SRP（不是 --echo-only，也不是"声明不认证"）----
  SteadyClock clock;
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = static_cast<std::uint16_t>(port);
  nycdesk::transport::Socket* raw_socket = nullptr;
  const Status dialed = nycdesk::transport::Dial(endpoint, 5000, &raw_socket);
  CHECK(IsOk(dialed) && raw_socket != nullptr);
  if (!IsOk(dialed) || raw_socket == nullptr) {
    return;
  }
  nycdesk::transport::ChannelConfig channel_config;
  std::unique_ptr<nycdesk::transport::Channel> channel =
      nycdesk::transport::MakeConnectedChannel(
          std::unique_ptr<nycdesk::transport::Socket>(raw_socket), channel_config, clock);
  // MakeConnectedChannel 的语义是"已建链"（初始即 Open）。这里不用 client_runner 的
  // WaitForSessionOpen：那条入口会把平台 TLS 提供者拖进本目标（MinGW 侧没有它），
  // 而本用例走明文会话——与它要验的生命周期无关。
  bool open = false;
  for (int attempt = 0; attempt < 500; ++attempt) {
    if (channel->state() == nycdesk::transport::ChannelState::Open) {
      open = true;
      break;
    }
    (void)channel->Tick(clock.NowUs() / 1000u);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(open);
  if (!open) {
    return;
  }
  const nycdesk::session::SrpOutcome handshake =
      nycdesk::session::RunClientHandshake(*channel, clock, kPairCode, 5000);
  CHECK_EQ(static_cast<int>(handshake), static_cast<int>(nycdesk::session::SrpOutcome::Ok));
  if (handshake != nycdesk::session::SrpOutcome::Ok) {
    return;
  }
  CHECK(host.WaitForLog("event=session.start", 5000));

  // ---- 3) 按下 'A' 并**确认它真的到了平台边界**，再杀父进程 ----
  // 顺序是承重的：先杀后按（或没确认按下）都会让最后那条"keyup 存在"变成空断言。
  nycdesk::protocol::Input press{};
  press.kind = nycdesk::protocol::InputKind::Key;
  press.seq = 1;
  press.scan_code = scan_a;
  press.down = true;
  const std::string press_body = nycdesk::protocol::EncodeInput(press);
  const Status pressed = channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(press_body.data()), press_body.size()));
  CHECK_EQ(static_cast<int>(pressed), static_cast<int>(Status::Ok));

  bool arrived = false;
  const auto press_deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(kPressTimeoutMs);
  while (std::chrono::steady_clock::now() < press_deadline) {
    (void)channel->Tick(clock.NowUs() / 1000u);
    if (Contains(ReadTextFile(record_path), expect_down)) {
      arrived = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(arrived);
  if (!arrived) {
    return;
  }
  CHECK(host.alive());

  // ---- 4) 杀父进程：宿主必须自己收工 ----
  shell.Kill();
  int host_exit = -1;
  // 等宿主退出期间**必须持续 Tick 客户端**：通道的空闲判定是「3 s × 3 内一个字节都没收到」，
  // 客户端不推进就没人回心跳，宿主会在 ~9 s 后自己判死并结束会话 —— 那时 release_all 同样
  // 会跑，但原因是"链路超时"，不是"父进程没了"。这一版的第一稿就是被它骗过一次：
  // 其余四条断言全绿，只有 `host_parent_watch state=gone` 缺席，正好指认了真正的原因。
  const bool exited = WaitHostExitWhileTicking(host, *channel, clock, kExitTimeoutMs, &host_exit);
  CHECK(exited);
  if (!exited) {
    host.Kill();
    return;
  }
  const std::string host_log = host.log();
  // (1) exit 0：强杀拿不到这个码（这里没有 Job 对象，也没有 TerminateProcess 的余地）。
  CHECK_EQ(host_exit, 0);
  // (2) session.done：这条会话怎么结束的，上层要能读出来。
  CHECK(Contains(host_log, "event=session.done"));
  if (!Contains(host_log, "host_parent_watch state=gone action=shutdown")) {
    // 失败时把两份证据整段打出来：这一条坏掉的形态是"其余全绿、只有它缺席"，
    // 而缺席的原因（链路超时 / 强杀 / 绑不上看门狗）只有日志能分开。
    std::fprintf(stderr, "---- host log ----\n%s\n---- end ----\n", host_log.c_str());
  }
  CHECK(Contains(host_log, "host_parent_watch state=gone action=shutdown"));
  // (3) 实例记录被删：强杀会把它留在盘上（下一任只能 adopted）。
  CHECK(InstanceRecords(instance_dir).empty());

  // (4) 真实落点：那个扫描码被抬起，且这次抬起是 **ReleaseAll**（收工路径）做的。
  //     ——不带 release_all 前缀的 keyup 是管道自己的 2 s 卡键看门狗补的，不是这条路径。
  const std::string record = ReadTextFile(record_path);
  const std::size_t release_all_at = record.find("release_all");
  const std::size_t key_up_at = record.find(expect_up);
  CHECK(release_all_at != std::string::npos);
  CHECK(key_up_at != std::string::npos);
  CHECK(release_all_at != std::string::npos && key_up_at != std::string::npos &&
        release_all_at < key_up_at);
  // 反证：release_all 之前不许出现任何 keyup（出现了就说明键是别的原因松开的，
  // 这条断言再绿也没有意义）。
  const std::size_t first_up = record.find("key up");
  CHECK(first_up != std::string::npos && release_all_at != std::string::npos &&
        first_up == key_up_at);

  // 会话确实是被"收工"结束的，不是客户端先走：宿主退出后客户端这一侧会看到通道关闭。
  // 它不是四个断言之一（客户端先走时同样会关），但能排除"宿主退出时其实早就没会话了"。
  bool closed = false;
  const auto close_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
  while (std::chrono::steady_clock::now() < close_deadline) {
    (void)channel->Tick(clock.NowUs() / 1000u);
    if (channel->state() == nycdesk::transport::ChannelState::Closed) {
      closed = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(closed);
}
