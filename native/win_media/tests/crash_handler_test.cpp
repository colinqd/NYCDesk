// 顶层异常取证的可执行断言（NYCD-136）。
//
// 为什么这条用例必须**真的崩一次**：本任务的价值一半在「崩了要能自己说话」。
// 而「装上 handler 之后还能打出 host_crash 行」这件事，没有任何进程内的写法能证明 ——
// 一个不装的版本、一个装错了的版本、一个把异常吞掉的版本，在进程内看起来都是「什么都没发生」。
// 所以用例自己 fork 出子进程（同一个 exe 的 --crash-child 模式），让它**穿过一个值为 0x2 的
// 函数指针去执行**，然后从外面检查三件事：
//   1) 子进程确实按原始错误码死了（0xC0000005）—— 取证不能把崩溃吞掉；
//   2) stdout 里有 `fault=0x2 module=unknown offset=0x2 access=execute` —— 形态与本任务真机的
//      现场（事件日志「故障模块 unknown / 偏移 2 / 0xc0000005」）逐字段对应；
//   3) 打出调用点与调用链（frames 落在本 exe 里），并真的落了一份 minidump。
//
// 夹具约定：0x2 这个地址是本任务事故现场的真值，不是随便挑的。跳到 0 与跳到 2 在
// 「模块 unknown」这一点上等价，但 2 同时钉住了「地址不是 0 也要如实报出来」这一条。

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "../crash_handler.hpp"
#include "check.hpp"

using nycdesk::test_support::Check;

namespace {

constexpr DWORD kAccessViolation = 0xC0000005u;

std::string ModulePath() {
  wchar_t buffer[MAX_PATH] = {0};
  ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
  char narrow[MAX_PATH] = {0};
  ::WideCharToMultiByte(CP_UTF8, 0, buffer, -1, narrow, static_cast<int>(sizeof(narrow)), nullptr,
                        nullptr);
  return std::string(narrow);
}

std::string TempDirectory() {
  wchar_t buffer[MAX_PATH] = {0};
  ::GetTempPathW(static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])), buffer);
  char narrow[MAX_PATH] = {0};
  ::WideCharToMultiByte(CP_UTF8, 0, buffer, -1, narrow, static_cast<int>(sizeof(narrow)), nullptr,
                        nullptr);
  // 唯一前缀 + pid：测试不许在用户机器上留持久状态，也不许与别人撞名（CREW 规则）。
  std::string dir = std::string(narrow) + "nycdesk_crash_probe_" +
                    std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
  ::CreateDirectoryA(dir.c_str(), nullptr);
  return dir;
}

void RemoveDirectoryRecursive(const std::string& dir) {
  std::string pattern = dir + "\\*";
  WIN32_FIND_DATAA find{};
  const HANDLE handle = ::FindFirstFileA(pattern.c_str(), &find);
  if (handle != INVALID_HANDLE_VALUE) {
    do {
      if (std::strcmp(find.cFileName, ".") == 0 || std::strcmp(find.cFileName, "..") == 0) {
        continue;
      }
      ::DeleteFileA((dir + "\\" + find.cFileName).c_str());
    } while (::FindNextFileA(handle, &find));
    ::FindClose(handle);
  }
  ::RemoveDirectoryA(dir.c_str());
}

bool ReadAll(const std::string& path, std::string* out) {
  FILE* file = nullptr;
  if (::fopen_s(&file, path.c_str(), "rb") != 0 || file == nullptr) {
    return false;
  }
  char buffer[4096];
  std::size_t read = 0;
  while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    out->append(buffer, read);
  }
  std::fclose(file);
  return true;
}

// 子进程：装好取证，然后真的跳到一个坏地址上去执行。
int RunCrashChild(const std::string& dump_dir) {
  nycdesk::platform::InstallCrashHandler("crash_probe", dump_dir.c_str());
  // volatile 是为了不让优化器看出这是常量 2 并整段删掉。
  volatile std::uintptr_t target = 0x2;
  using Fn = void (*)();
  const Fn jump = reinterpret_cast<Fn>(target);
  jump();
  return 0;  // 不该走到这里
}

int RunParent(const std::string& dump_dir, const std::string& out_path) {
  const std::string exe = ModulePath();
  std::string cmdline = "\"" + exe + "\" --crash-child \"" + dump_dir + "\"";

  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  const HANDLE out = ::CreateFileA(out_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    std::fprintf(stderr, "cannot create %s\n", out_path.c_str());
    return 1;
  }

  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = out;
  startup.hStdError = out;
  startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION process{};
  std::string mutable_cmdline = cmdline;
  const BOOL started = ::CreateProcessA(nullptr, mutable_cmdline.data(), nullptr, nullptr, TRUE, 0,
                                        nullptr, nullptr, &startup, &process);
  if (!started) {
    ::CloseHandle(out);
    std::fprintf(stderr, "CreateProcess failed: %lu\n",
                 static_cast<unsigned long>(::GetLastError()));
    return 1;
  }
  ::WaitForSingleObject(process.hProcess, 30000);
  DWORD exit_code = 0;
  ::GetExitCodeProcess(process.hProcess, &exit_code);
  ::CloseHandle(process.hThread);
  ::CloseHandle(process.hProcess);
  ::CloseHandle(out);

  std::string captured;
  ReadAll(out_path, &captured);

  // 1) 取证不吞崩溃：退出码必须是原始错误码，不是 0、不是 timeout。
  Check(exit_code == kAccessViolation,
        "子进程必须以 STATUS_ACCESS_VIOLATION 退出（取证只记录，不接管）");
  // 2) 事故现场的那一行，逐字段对应真机事件日志（unknown 模块 / 偏移 2 / 0xc0000005）。
  Check(captured.find("crash_probe_crash fault=0x2 module=unknown offset=0x2") != std::string::npos,
        "必须打出 fault=0x2 module=unknown offset=0x2");
  Check(captured.find("code=0xc0000005") != std::string::npos, "必须打出异常代码 0xc0000005");
  Check(captured.find("access=execute") != std::string::npos,
        "取指失败必须归类为 access=execute（DEP），不是 read/write");
  // 3) 调用点与调用链：故障帧（0x2）自己不带模块，但调用点必须是本 exe 里的一个地址。
  const std::size_t site = captured.find("crash_probe_crash_site addr=0x");
  Check(site != std::string::npos, "必须打出 crash_site（调用方压进来的返回地址）");
  if (site != std::string::npos) {
    const std::string rest = captured.substr(site, 200);
    Check(rest.find("module=crash_handler_test.exe") != std::string::npos,
          "crash_site 必须落在调用方所在的模块（crash_handler_test.exe）里");
  }
  Check(captured.find("crash_probe_crash_frame n=0 ") != std::string::npos,
        "必须打出调用链（frames）");
  Check(captured.find("module=crash_handler_test.exe") != std::string::npos ||
            captured.find("module=crash_probe.exe") != std::string::npos,
        "调用链里必须有调用方模块的帧");
  // 4) 转储：真落盘，不是「打算写」。
  const std::string dump_dir_marker = "crash_probe_crash_dump path=";
  const std::size_t dump_line = captured.find(dump_dir_marker);
  Check(dump_line != std::string::npos, "必须打出 crash_dump 行");
  if (dump_line != std::string::npos) {
    std::string path = captured.substr(dump_line + dump_dir_marker.size());
    path = path.substr(0, path.find('\n'));
    if (!path.empty() && path.back() == '\r') {
      path.pop_back();
    }
    Check(path.rfind("none", 0) != 0, "转储必须真的写出来（path 不能是 none）");
    if (path.rfind("none", 0) != 0) {
      const DWORD dump_attributes = ::GetFileAttributesA(path.c_str());
      Check(dump_attributes != INVALID_FILE_ATTRIBUTES, "转储文件必须存在");
      // 非零字节（2026-12-12）：现场留过两份 0 字节 dump —— 那等于没有取证。
      HANDLE dump_file = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      LARGE_INTEGER size{};
      const bool sized = dump_file != INVALID_HANDLE_VALUE &&
                         ::GetFileSizeEx(dump_file, &size) != FALSE && size.QuadPart > 0;
      if (dump_file != INVALID_HANDLE_VALUE) {
        ::CloseHandle(dump_file);
      }
      Check(sized, "转储必须非 0 字节");
    }
    // 崩溃行必须先于 dump 行出现在捕获输出里：不可用的转储也不能把「崩在哪里」带走。
    const std::size_t crash_line = captured.find("crash_probe_crash fault=");
    Check(crash_line != std::string::npos && crash_line < dump_line,
          "崩溃行必须先 flush 再写转储（现场 15:00 的那几行就是这样丢的）");
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  // 转储助手模式：崩溃线程会把**本 exe** 以 --crash-dump-helper 拉起。它必须在
  // 任何测试逻辑之前被认出来，否则助手会跑一遍完整用例（并再次崩溃）。
  const int helper = nycdesk::platform::RunCrashDumpHelperIfRequested(argc, argv);
  if (helper >= 0) {
    return helper;
  }
  // 失败路径也必须是可复现的：把子进程的 stdout 打出来，红的时候能直接看到差在哪。
  std::string dump_dir;
  if (argc > 1 && std::strcmp(argv[1], "--crash-child") == 0) {
    return RunCrashChild(argc > 2 ? argv[2] : std::string());
  }
  dump_dir = TempDirectory();
  const std::string out_path = dump_dir + "\\child_stdout.txt";
  RunParent(dump_dir, out_path);
  if (nycdesk::test_support::Failures() != 0) {
    std::string captured;
    if (ReadAll(out_path, &captured)) {
      std::fprintf(stderr, "---- child stdout ----\n%s\n----------------------\n",
                   captured.c_str());
    }
  }
  RemoveDirectoryRecursive(dump_dir);
  return nycdesk::test_support::Finish("crash_handler");
}
