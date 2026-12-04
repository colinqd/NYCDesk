#include "crash_handler.hpp"

#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace nycdesk {
namespace platform {
namespace {

// 只认「进程已经没救了」这几类。别在这里收 C++ 异常与调试器断点：那不是崩溃，
// 而且 first-chance 的 VEH 会被每一次 noexcept 之外的 throw 打到。
bool IsFatalCode(DWORD code) noexcept {
  switch (code) {
    case 0xC0000005u:  // 访问冲突（本任务现场：跳到一个坏地址去执行）
    case 0xC000001Du:  // 非法指令
    case 0xC0000006u:  // 页错误读不进来
    case 0xC0000094u:  // 整数除零
    case 0xC00000FDu:  // 栈溢出
    case 0xC0000374u:  // 堆损坏（CRT 检出的那一类）
    case 0xC0000409u:  // 栈 cookie 失败 / __fastfail
      return true;
    default:
      return false;
  }
}

const char* AccessKind(const EXCEPTION_RECORD& record) noexcept {
  if (record.ExceptionCode != 0xC0000005u || record.NumberParameters < 2) {
    return "none";
  }
  switch (record.ExceptionInformation[0]) {
    case 0:
      return "read";
    case 1:
      return "write";
    case 8:
      // 8 = DEP：这不是读也不是写，是**取指令**。地址 0x2 这类小值几乎只有一种来源：
      // 通过一个坏函数指针/被踩坏的虚表调过去。
      return "execute";
    default:
      return "other";
  }
}

// "/a/b/c.dll" → "c.dll"。手写而不用 PathFindFileNameW：那要拖 shlwapi 进来，
// 而崩溃路径不该再引入新的 DLL 依赖。
void BaseName(const wchar_t* full, wchar_t* out, std::size_t out_chars) noexcept {
  const wchar_t* last = full;
  for (const wchar_t* p = full; *p != L'\0'; ++p) {
    if (*p == L'\\' || *p == L'/') {
      last = p + 1;
    }
  }
  std::size_t i = 0;
  for (; last[i] != L'\0' && i + 1 < out_chars; ++i) {
    out[i] = last[i];
  }
  out[i] = L'\0';
}

void Narrow(const wchar_t* wide, char* out, std::size_t out_bytes) noexcept {
  if (out_bytes == 0) {
    return;
  }
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, static_cast<int>(out_bytes),
                                            nullptr, nullptr);
  if (written <= 0) {
    out[0] = '\0';
  }
}

struct ModuleRef {
  bool found{false};
  char name[96]{"unknown"};
  unsigned long long offset{0};
};

// 地址 → (模块名, 模块内偏移)。失败 = 地址根本不在任何已映射的映像里，
// 那就如实报 unknown —— 这正是本任务现场「故障模块 unknown」的含义，
// 不能再编一个「大概是 ntdll」糊上去。
ModuleRef Resolve(unsigned long long address) noexcept {
  ModuleRef ref;
  // 不在任何映像里时，「模块内偏移」没有意义，就如实用地址本身：
  // 真机事件日志报的「故障模块 unknown / 偏移 0x2」正是这个口径，两处要能对上。
  ref.offset = address;
  MEMORY_BASIC_INFORMATION info{};
  if (address == 0 ||
      ::VirtualQuery(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(address)), &info,
                     sizeof(info)) == 0) {
    return ref;
  }
  if (info.Type != MEM_IMAGE || info.AllocationBase == nullptr) {
    return ref;
  }
  wchar_t full[MAX_PATH] = {0};
  if (::GetModuleFileNameW(static_cast<HMODULE>(info.AllocationBase), full,
                           static_cast<DWORD>(sizeof(full) / sizeof(full[0]))) == 0) {
    return ref;
  }
  wchar_t base[MAX_PATH] = {0};
  BaseName(full, base, sizeof(base) / sizeof(base[0]));
  Narrow(base, ref.name, sizeof(ref.name));
  ref.found = true;
  ref.offset = address - reinterpret_cast<unsigned long long>(info.AllocationBase);
  return ref;
}

// 事故现场的快照。VEH 在 ctx 还指着故障那一刻时把它抄下来，UEF 再读。
//
// 为什么要两个 handler（本任务实测的教训）：在 UEF 里调 CaptureStackBackTrace 拿到的是
// 「分发器自己的栈」，一条业务帧都没有；只有 first-chance 的 VEH 才站在故障帧的下方，
// 展开能穿过 ntdll 的 machine frame 落回真正的调用链。
struct Snapshot {
  EXCEPTION_RECORD record{};
  CONTEXT context{};
  void* frames[48]{};
  USHORT frame_count{0};
  bool from_second_chance{false};
};

Snapshot g_snapshot;
std::atomic<bool> g_captured{false};
std::atomic<bool> g_reporting{false};
std::atomic<bool> g_installed{false};
char g_program[64]{"program"};
char g_dump_dir[MAX_PATH]{};

// 故障那一刻的返回地址：AV 在 call 的目标上取指失败时，调用方压进来的返回地址还在 [rsp]。
// 这是「谁调过去的」唯一的直接答案。越界就大方地不报，不读一个不属于我们的页。
unsigned long long CallSite(const CONTEXT& context) noexcept {
  if (context.Rsp == 0) {
    return 0;
  }
  const std::uintptr_t rsp = static_cast<std::uintptr_t>(context.Rsp);
  MEMORY_BASIC_INFORMATION info{};
  if (::VirtualQuery(reinterpret_cast<const void*>(rsp), &info, sizeof(info)) == 0) {
    return 0;
  }
  const std::uintptr_t region_end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
  if (rsp + sizeof(unsigned long long) > region_end || (info.Protect & PAGE_NOACCESS) != 0) {
    return 0;
  }
  unsigned long long value = 0;
  std::memcpy(&value, reinterpret_cast<const void*>(rsp), sizeof(value));
  return value;
}

void WriteDump(PEXCEPTION_POINTERS pointers, char* path_out, std::size_t path_out_bytes) noexcept {
  path_out[0] = '\0';
  if (g_dump_dir[0] == '\0') {
    return;
  }
  wchar_t dir[MAX_PATH] = {0};
  if (::MultiByteToWideChar(CP_UTF8, 0, g_dump_dir, -1, dir,
                            static_cast<int>(sizeof(dir) / sizeof(dir[0]))) <= 0) {
    return;
  }
  ::CreateDirectoryW(dir, nullptr);  // 已存在时返回 0 + ERROR_ALREADY_EXISTS，不是错误

  char narrow[MAX_PATH] = {0};
  std::snprintf(narrow, sizeof(narrow), "%s\\%s.%lu.dmp", g_dump_dir, g_program,
                static_cast<unsigned long>(::GetCurrentProcessId()));
  wchar_t file[MAX_PATH] = {0};
  if (::MultiByteToWideChar(CP_UTF8, 0, narrow, -1, file,
                            static_cast<int>(sizeof(file) / sizeof(file[0]))) <= 0) {
    return;
  }
  const HANDLE handle = ::CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return;
  }
  MINIDUMP_EXCEPTION_INFORMATION info{};
  info.ThreadId = ::GetCurrentThreadId();
  info.ExceptionPointers = pointers;
  info.ClientPointers = FALSE;
  // MiniDumpNormal 就够回答「落在哪个模块 + 偏移」与「调用链」：它带所有线程栈与模块表。
  // 不带 FullMemory —— 真机 C: 盘只剩几十 GB，一次事故写几百 MB 反而会掩盖别的问题。
  const MINIDUMP_TYPE type = static_cast<MINIDUMP_TYPE>(
      MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
  if (::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), handle, type, &info,
                          nullptr, nullptr)) {
    Narrow(file, path_out, path_out_bytes);
  }
  ::CloseHandle(handle);
}

void Report(PEXCEPTION_POINTERS pointers) noexcept {
  if (g_reporting.exchange(true)) {
    return;  // 打印过程中再崩一次：不重入，也不覆盖上一份现场
  }
  const bool have_snapshot = g_captured.load();
  const EXCEPTION_RECORD& record = have_snapshot ? g_snapshot.record : *pointers->ExceptionRecord;
  const CONTEXT& context = have_snapshot ? g_snapshot.context : *pointers->ContextRecord;

  const unsigned long long fault = reinterpret_cast<unsigned long long>(record.ExceptionAddress);
  const ModuleRef where = Resolve(fault);

  // ---- 一行机器可读的结论（任务书规定的格式，脚本按它 grep）----
  std::printf("%s_crash fault=0x%llx module=%s offset=0x%llx code=0x%lx access=%s pid=%lu tid=%lu",
              g_program, fault, where.name, where.offset,
              static_cast<unsigned long>(record.ExceptionCode), AccessKind(record),
              static_cast<unsigned long>(::GetCurrentProcessId()),
              static_cast<unsigned long>(::GetCurrentThreadId()));
  if (record.ExceptionCode == 0xC0000005u && record.NumberParameters >= 2) {
    std::printf(" address=0x%llx", static_cast<unsigned long long>(record.ExceptionInformation[1]));
  }
  std::printf(" frames=");
  for (USHORT i = 0; i < g_snapshot.frame_count; ++i) {
    std::printf("%s0x%llx", i == 0 ? "" : ",",
                reinterpret_cast<unsigned long long>(g_snapshot.frames[i]));
  }
  std::printf("\n");

  // ---- 人读的那一份：故障点 + 调用点 + 每一帧落在哪个模块 ----
  if (const unsigned long long site = CallSite(context); site != 0) {
    const ModuleRef site_where = Resolve(site);
    std::printf("%s_crash_site addr=0x%llx module=%s offset=0x%llx\n", g_program, site,
                site_where.name, site_where.offset);
  }
  for (USHORT i = 0; i < g_snapshot.frame_count; ++i) {
    const unsigned long long frame = reinterpret_cast<unsigned long long>(g_snapshot.frames[i]);
    const ModuleRef frame_where = Resolve(frame);
    std::printf("%s_crash_frame n=%u addr=0x%llx module=%s offset=0x%llx\n", g_program,
                static_cast<unsigned>(i), frame, frame_where.name, frame_where.offset);
  }
  if (g_snapshot.from_second_chance) {
    // 说清楚这份 frames 是**谁**的栈：second-chance 时 first-chance 的上下文已经没了，
    // 从这里展开只能拿到分发器自己，别让下一个人把它当成调用链去读。
    std::printf("%s_crash_frames_origin=second_chance_handler\n", g_program);
  }

  char dump_path[MAX_PATH] = {0};
  WriteDump(pointers, dump_path, sizeof(dump_path));
  if (dump_path[0] != '\0') {
    std::printf("%s_crash_dump path=%s\n", g_program, dump_path);
  } else {
    std::printf("%s_crash_dump path=none reason=create_failed_or_no_directory\n", g_program);
  }
  std::fflush(stdout);
}

LONG CALLBACK VectoredHandler(PEXCEPTION_POINTERS pointers) noexcept {
  if (pointers == nullptr || pointers->ExceptionRecord == nullptr ||
      !IsFatalCode(pointers->ExceptionRecord->ExceptionCode)) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (g_captured.exchange(true)) {
    return EXCEPTION_CONTINUE_SEARCH;  // 已经抄过一份：第二次投递不再覆盖现场
  }
  std::memcpy(&g_snapshot.record, pointers->ExceptionRecord, sizeof(g_snapshot.record));
  if (pointers->ContextRecord != nullptr) {
    std::memcpy(&g_snapshot.context, pointers->ContextRecord, sizeof(g_snapshot.context));
  }
  // 此刻站在故障帧的下方：展开会穿过 ntdll 的 machine frame 落回真正的调用链。
  // 栈已经溢出时展开只会再炸一次，所以那一类不展开。
  if (pointers->ExceptionRecord->ExceptionCode != 0xC00000FDu) {
    g_snapshot.frame_count = static_cast<USHORT>(::CaptureStackBackTrace(
        0, static_cast<DWORD>(sizeof(g_snapshot.frames) / sizeof(g_snapshot.frames[0])),
        g_snapshot.frames, nullptr));
  }
  return EXCEPTION_CONTINUE_SEARCH;  // 只取证，不接管
}

LONG WINAPI UnhandledFilter(PEXCEPTION_POINTERS pointers) noexcept {
  if (pointers == nullptr || pointers->ExceptionRecord == nullptr) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  // 抄下来的那一份必须就是这次要死的那一个。first-chance 看见的异常**可能被别人的 SEH 接住**
  // （本仓库没有 __try/__except，但驱动内部有）：那种情况下快照属于一个已经活下来的异常，
  // 拿它当死因打印比什么都不打更糟 —— 会把下一个人引到错误的对象上。对不上就整份作废。
  if (g_captured.load() &&
      (g_snapshot.record.ExceptionCode != pointers->ExceptionRecord->ExceptionCode ||
       g_snapshot.record.ExceptionAddress != pointers->ExceptionRecord->ExceptionAddress)) {
    g_snapshot.frame_count = 0;
    g_snapshot.record = EXCEPTION_RECORD{};
    g_snapshot.context = CONTEXT{};
    g_captured.store(false);
  }
  if (!g_captured.load()) {
    // 没有可用快照（例如不进 VEH 的 fast-fail，或上一步判了作废）：照现在的异常重新展开，
    // 并标明这份 frames 是谁的栈。
    g_snapshot.from_second_chance = true;
    g_snapshot.frame_count = static_cast<USHORT>(::CaptureStackBackTrace(
        0, static_cast<DWORD>(sizeof(g_snapshot.frames) / sizeof(g_snapshot.frames[0])),
        g_snapshot.frames, nullptr));
  }
  Report(pointers);
  // ★ 绝不返回 EXCEPTION_EXECUTE_HANDLER：那等于把崩溃吞掉继续跑。
  // CONTINUE_SEARCH = 交回系统默认处置，进程照原样死（退出码仍然是 0xC0000005）。
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void InstallCrashHandler(const char* program_name, const char* dump_directory) noexcept {
  if (g_installed.exchange(true)) {
    return;
  }
  if (program_name != nullptr && program_name[0] != '\0') {
    std::snprintf(g_program, sizeof(g_program), "%s", program_name);
  }
  if (dump_directory != nullptr) {
    std::snprintf(g_dump_dir, sizeof(g_dump_dir), "%s", dump_directory);
  }
  ::AddVectoredExceptionHandler(1, &VectoredHandler);
  ::SetUnhandledExceptionFilter(&UnhandledFilter);
}

}  // namespace platform
}  // namespace nycdesk
