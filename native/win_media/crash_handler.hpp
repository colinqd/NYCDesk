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

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_CRASH_HANDLER_HPP_
