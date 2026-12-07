// 路径字符串的两个纯函数：拼「目录 + 名字」，取路径的最后一段。
//
// 为什么收在 common：平台层的宿主单实例实现（Linux / Windows）都要「把元数据目录与文件名
// 拼起来」和「从可执行文件路径取文件名」，各写一份的结果是两侧对分隔符的判断不一致 ——
// 一侧只认 '/'，另一侧认 '/' 与 '\\'。这类差异不会让编译失败，只会让「同一份记录文件」
// 在两个平台上落到不同名字上，然后表现成「锁明明在，下一任却捡不到」。
//
// 只做字符串处理，不碰文件系统：调用方拿到的仍是字符串，怎么用（ReadWholeFile / open）
// 留在各自的平台文件里。

#ifndef NYCDESK_COMMON_PATH_UTIL_HPP_
#define NYCDESK_COMMON_PATH_UTIL_HPP_

#include <cstddef>
#include <string>

namespace nycdesk {

// directory + '/' + name；directory 为空时直接返回 name，末尾已有分隔符时不重复补。
// 两个分隔符都认：Win32 的文件 API 与 std::filesystem 都接受 '/'，而 POSIX 侧出现 '\\'
// 只可能来自别人给的字符串 —— 认它不会让任何合法路径变错。
inline std::string JoinPath(const std::string& directory, const std::string& name) {
  if (directory.empty()) {
    return name;
  }
  std::string path = directory;
  if (path.back() != '/' && path.back() != '\\') {
    path.push_back('/');
  }
  path += name;
  return path;
}

// 路径的最后一段（含扩展名）；没有分隔符时原样返回。
inline std::string FileNameOf(const std::string& path) {
  const std::size_t at = path.find_last_of("/\\");
  return at == std::string::npos ? path : path.substr(at + 1);
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_PATH_UTIL_HPP_
