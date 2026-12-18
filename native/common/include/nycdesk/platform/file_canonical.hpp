// 规范路径与真实类型（schema_rev 30，NYCD-234 起用）。
//
// 为什么不能问 std::filesystem：MinGW 的 libstdc++（16 这一代）把 `canonical` / `weakly_canonical`
// **实现成纯词法归一**（`GetFullPathName` 语义），根本不解析 Windows 符号链接 —— 实测
// `create_directory_symlink` 在那边直接返回 ENOSYS("Function not implemented")，而
// `weakly_canonical` 对一条指向根外的目录链接会原样返回"根内"的路径。用它当越界判据就是
// 一条**看起来在工作**的安全边界（本功能的第一版正是这么写的，被
// tests/native/file_browse_test.cpp 里用 Win32 建出来的链接当场顶红）。
//
// 所以"这个名字现在是什么"必须问操作系统：Windows 走 CreateFileW + GetFinalPathNameByHandleW
// （句柄级解析，junction / symlink / subst 一并展开），Linux 走 realpath(3)。
//
// 契约：调用前名字必须**存在**。不存在不是"猜一个路径"而是 NotFound —— 本功能的三个消费者
// （列目录、取文件、上传落点）都只在目标已存在时才有意义，没有一条需要"不存在的尾部的词法路径"。

#ifndef NYCDESK_PLATFORM_FILE_CANONICAL_HPP_
#define NYCDESK_PLATFORM_FILE_CANONICAL_HPP_

#include <string>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace platform {

struct FinalPath {
  // 规范化后的绝对路径（符号链接已解析成最终目标）。UTF-8，与仓库其余路径字符串同口径。
  // 注意它是**落点**：调用方不能拿它跟词法路径比"是否相等"来推断这项目录项是不是链接 ——
  // 浏览根在 subst/映射盘/junction 下时，源路径是词法的，每个真实子目录的落点都会不同，
  // 那条推理会把整棵树的目录都判成链接。要判链接只看 is_reparse。
  std::string path;
  bool is_dir{false};
  // 普通文件（目录之外唯一允许被传输的类型）。设备名 / FIFO / socket 一律 false：
  // 能列出来但不能当文件传，调用方据此拒绝而不是"打开它试试"。
  bool is_regular{false};
  // 这个**目录项本身**是链接（符号链接 / junction / Linux 符号链接），不是它指向的东西。
  // Windows 按 reparse tag 判（SYMLINK / MOUNT_POINT）：云占位文件（OneDrive Files
  // On-Demand）同样带 FILE_ATTRIBUTE_REPARSE_POINT 却不是链接，只看那一位会让
  // "复制我的文档"把云上文件整批拒掉。Linux 用 lstat 的 S_ISLNK。
  // 它同时是"不跟随"的唯一依据：指向祖先的 junction 成环，靠它才拦得住。
  bool is_reparse{false};
};

// 返回 Status::NotFound / AccessDenied / IoError（四档中的三档；Busy 不在这里判 ——
// 那要真的打开文件，属于 file_ops 的职责）。
Status FinalPathOfExisting(const std::string& path, FinalPath* out);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_FILE_CANONICAL_HPP_
