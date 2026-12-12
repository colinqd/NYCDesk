// 顶层异常取证：进程死之前把「死在哪里」写下来。
//
// 为什么需要它（NYCD-136）：真机崩溃现场只留下 Windows 事件日志的一行
// `异常代码 0xc0000005 / 故障模块 unknown / 故障偏移 0x2`。这一行说的是「CPU 跳到了地址 0x2」，
// 它既不是某条指令的地址，也没有调用方 —— 光凭它无法指认是哪个对象、哪次虚调用。
// 本机又没有 cdb/windbg，25 MB 的转储拿不到符号就只是一堆数字。
//
// 所以取证必须在进程内做，而且必须在**异常刚发生的那一刻**做：只有那一刻的 CONTEXT
// 里 RSP 还指着「这次调用压进来的返回地址」，栈还没被展开、还没被别人的帧覆盖。
// 事后再从转储里猜调用方，看到的全是上一次调用留下的陈旧返回地址（本任务实测过）。
//
// 边界（这些不是风格问题，写错就等于没有取证）：
//   * **只取证，不接管**：打完日志照样让进程按系统默认方式死，绝不返回「已处理」。
//     一个「吞掉崩溃继续跑」的宿主比崩掉更糟 —— 画面继续走，状态已经不自洽了。
//   * **没有开关**：这是可执行文件的固定行为，不是调试选项。一个默认关闭的取证路径
//     在真机上等于不存在。
//   * 不在这里做任何业务判断（落哪一层见 README 的四层归属表：这里全是 OS API）。

#ifndef NYCDESK_WIN_MEDIA_CRASH_HANDLER_HPP_
#define NYCDESK_WIN_MEDIA_CRASH_HANDLER_HPP_

namespace nycdesk {
namespace platform {

// program_name：日志行首与转储文件名的前缀（"nycdesk_host"）。
// dump_directory：转储落到哪里；空串 = 只打日志不写盘（没有私有目录时才这样）。
// 重复调用无副作用（只装一次）。
void InstallCrashHandler(const char* program_name, const char* dump_directory) noexcept;

// 崩溃转储由**另一个进程**写（2026-12-12）：本进程在异常里调 MiniDumpWriteDump 时，
// 如果阻塞中的线程正握着 dbghelp 需要的锁（现场是 0 字节 dump + 进程永不退出），
// 崩溃取证就把整台宿主变成了僵尸。转储助手是同一个 exe 的 `--crash-dump-helper` 模式，
// 由崩溃线程拉起后等待；助手自己有 30 秒看门狗，超时就终止目标进程 ——
// 取证可以失败，但**不许**让进程无限期挂着。
//
// 用法：main 的**第一行**调用；返回 >=0 表示本次进程就是助手，main 直接返回这个退出码。
// 返回 -1 = 不是助手模式，继续正常启动。
int RunCrashDumpHelperIfRequested(int argc, char** argv) noexcept;

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_CRASH_HANDLER_HPP_
