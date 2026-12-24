// OS 级文件操作：带原因分类的「打开」与「不覆盖」的改名。
//
// 为什么这一层必须存在（NYCD-86 的根因，2026-12-02 实测）：
//   `std::filesystem::exists(path, ec)` 在 MinGW（libstdc++ 16）与 MSVC（14.44）上
//   **都不会报告错误**——不存在的名字、路径中段是普通文件、目标被别的进程独占、
//   DACL 拒绝读属性，四种状态一律 `ec == 0` 且返回 false。于是
//   `if (fs::exists(p, ec) && !error)` 里的 `&& !error` 是**死代码**：它看起来在处理
//   「查不出来」，实际一次也没执行过。
//   `fs::file_size` 会带 errno 级别的错误码，但它在 Windows 上来自目录项而不是打开
//   句柄——权限位与共享冲突都不参与判断，所以「有权限」「被占用」「不存在」它分不开。
//   结论：**文件状态不能问 std::filesystem 要，只能问操作系统要**。
//
// 契约（调用方必须遵守，否则这件事又会被折叠回去）：
//   * NotFound      —— 操作系统明确回答「这个名字不存在」。只有这一档可以当成「没有」。
//   * AccessDenied  —— 名字在，当前用户没权限。
//   * Busy          —— 名字在，被别的进程占用；稍后重试可能成功。
//   * IoError       —— 其余一切（中段不是目录、介质错误、认不出的错误码）。
//   四档**不许互相折叠**，尤其不许把后三档折叠成 NotFound：那会让续传从头开始、
//   让落盘覆盖用户同名文件、让日志把权限问题说成「文件不见了」。

#ifndef NYCDESK_PLATFORM_FILE_OPS_HPP_
#define NYCDESK_PLATFORM_FILE_OPS_HPP_

#include <cstdint>
#include <cstdio>
#include <string>
#include <system_error>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace platform {

enum class FileOpenMode : std::uint8_t {
  // 只读；不存在即 NotFound。
  Read,
  // 读写；不存在则创建，已存在则**保留内容**，并把写位置放到末尾（= *size）。
  ReadWrite,
};

// 打开一个二进制文件。成功时 *file 有效（调用方负责 fclose），*size 是**打开那一刻**
// 的字节数：续传的起点只能从这里取。
// 为什么要从打开的句柄取大小，而不是先 stat 再 open：两次系统调用之间别的进程可以
// 换掉或截断这个文件，而「续传起点」与「实际写入位置」必须是同一个事实。
// 失败时 *file 不被改动，返回值是四档之一（见文件头契约）。
Status OpenFile(const std::string& path, FileOpenMode mode, std::FILE** file,
                std::uint64_t* size);

// 把 from 改名成 to。to 已存在时返回 AlreadyExists，**源（文件/目录/链接）原地不动**。
// 目录与符号链接同样适用。两条前提如实写在这里，别当成无条件承诺：
//   * 「不覆盖」的**原子性**只在拿得到内核原语时成立（Windows = MoveFileExW；
//     Linux = renameat2(RENAME_NOREPLACE)）。内核没有这条原语、或当前挂载点不认这个标志时，
//     退化为「先判目标不存在、再 rename」——那中间**有窗口**，并发下目标可能被换掉。
//     窗口在实现里写明了为什么存在，不是忘了。
//   * 符号链接搬的是**链接本身**，不是它指向的东西。所以一个**相对目标**的链接换到别的
//     目录后按新位置解析，可能变成悬空链接——这是搬链接的必然结果，不是丢数据。
// 为什么不用 fs::rename：它在两个平台上都是「静默替换」
// （Windows = MoveFileExW(MOVEFILE_REPLACE_EXISTING)，POSIX = rename(2)），
// 于是「先看名字空不空、再改名」中间那一瞬间用户新建的同名文件会被覆盖——
// 实测就是这么丢的（见 NYCD-86 报告）。落盘必须用「目标存在即失败」的原语，
// 由调用方换下一个候选名，于是名字的占用与否由**改名本身**回答，不再有窗口。
Status MoveFileNoReplace(const std::string& from, const std::string& to);

#if !defined(_WIN32)
// 仅供单测与诊断：当前进程是否**仍**在用内核的 renameat2(RENAME_NOREPLACE)。
//
// 为什么必须能问：EINVAL 是按挂载点给的，而且「目录移进自己」也用它（POSIX 的 EINVAL
// 定义）。它绝不能被记成「这台机器没有这条原语」——那会让此后所有目录/链接移动静默
// 退化到有竞争窗口的那条路，且没有任何日志。而「有没有退化」在**行为上不可区分**
// （两条路都改名成功），单测只能问这个状态。只有 Linux 有这条原语，别的 POSIX 恒 false。
namespace detail {
bool RenameNoReplaceKernelPathEnabled();
}  // namespace detail
#endif

// 一个路径的**目标**属性（跟随符号链接，与 file_list 的口径一致）。exists=false 只对应
// NotFound；其余失败照样分档（权限/被占用/I/O），不折叠。
struct PathInfo {
  bool is_dir{false};
  bool is_regular{false};
  std::uint64_t size{0};
  std::uint64_t mtime_ms{0};  // Unix 毫秒；0 = 未知
};

Status QueryPathInfo(const std::string& path, PathInfo* info);

// 一个**目录项本身**的存在性与类型（不跟随链接）。与 FinalPathOfExisting 的分工：
// 后者跟随链接、悬空链接报 NotFound；这里回答「这个名字在不在、它自己是不是链接」。
// 目标侧 Overwrite 必须靠它才能在不跟随链接的前提下处理悬空链接（否则 fopen("wb")
// 会顺着悬空链接在根外创建目标文件）。
struct EntryInfo {
  bool exists{false};
  bool is_reparse{false};
  bool is_dir{false};
};

Status QueryEntryInfo(const std::string& path, EntryInfo* info);

// std::error_code → Status。供只拿到 error_code 的调用方（std::filesystem）使用；分类口径
// 必须与上面几个 OS 级函数一致，否则同一件事在两条路径上会得到不同的用户提示。
Status StatusFromErrorCode(const std::error_code& error);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_FILE_OPS_HPP_
