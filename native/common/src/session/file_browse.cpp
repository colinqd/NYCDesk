// 远端目录浏览与落点解析的实现。设计口径（为什么分纯函数/IO 两半、为什么 '/' 是唯一分隔符）
// 见头文件。

#include "nycdesk/session/file_browse.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "nycdesk/errors_gen.hpp"
#include "nycdesk/platform/file_canonical.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nycdesk {
namespace session {

namespace fs = std::filesystem;

namespace {

// 整机根：Windows 是全部逻辑盘符（盘根），POSIX 只有 "/"。
// 空 root 在 Windows 上走"此电脑"虚拟根；在 POSIX 上等价于 "/"。
std::vector<std::string> FilesystemRoots() {
#if defined(_WIN32)
  wchar_t buffer[512] = {};
  const DWORD length =
      ::GetLogicalDriveStringsW(static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]) - 1), buffer);
  std::vector<std::string> roots;
  if (length == 0 || length >= sizeof(buffer) / sizeof(buffer[0])) {
    return roots;
  }
  for (const wchar_t* cursor = buffer; *cursor != L'\0';
       cursor += std::wcslen(cursor) + 1) {
    const UINT type = ::GetDriveTypeW(cursor);
    if (type == DRIVE_UNKNOWN || type == DRIVE_NO_ROOT_DIR) {
      continue;
    }
    std::string root = fs::path(cursor).u8string();
    if (!root.empty()) {
      roots.push_back(std::move(root));
    }
  }
  return roots;
#else
  return {std::string("/")};
#endif
}

bool IsDriveDesignator(std::string_view part) {
  if (part.size() != 2 || part[1] != ':') {
    return false;
  }
  const unsigned char first = static_cast<unsigned char>(part[0]);
  return std::isalpha(first) != 0;
}

bool IsDriveRooted(const std::string& relative) {
  return relative.size() >= 2 && IsDriveDesignator(std::string_view(relative).substr(0, 2)) &&
         (relative.size() == 2 || relative[2] == '/');
}

#if defined(_WIN32)
bool UsesVirtualRoot(const std::string& root) { return root.empty(); }
#else
bool UsesVirtualRoot(const std::string& /*root*/) { return false; }
#endif

fs::path BuildLexicalPath(const std::string& root, const std::string& relative) {
  if (UsesVirtualRoot(root)) {
    if (relative == ".") {
      return fs::path();
    }
    const std::string drive_root = relative.substr(0, 2) + "\\";
    fs::path path = fs::u8path(drive_root);
    if (relative.size() > 2) {
      path /= fs::u8path(relative.substr(3));
    }
    return path;
  }
  fs::path path = fs::u8path(root.empty() ? std::string("/") : root);
  if (relative != ".") {
    path /= fs::u8path(relative);
  }
  return path;
}

}  // namespace

const char* BrowsePathStatusName(BrowsePathStatus status) noexcept {
  switch (status) {
    case BrowsePathStatus::Ok:
      return "ok";
    case BrowsePathStatus::Empty:
      return "empty";
    case BrowsePathStatus::Absolute:
      return "absolute";
    case BrowsePathStatus::IllegalChar:
      return "illegal_char";
    case BrowsePathStatus::Escape:
      return "escape";
  }
  return "unknown";
}

const char* BrowseFailureName(BrowseFailure failure) noexcept {
  switch (failure) {
    case BrowseFailure::None:
      return "ok";
    case BrowseFailure::Disabled:
      return "disabled";
    case BrowseFailure::NotFound:
      return "not_found";
    case BrowseFailure::AccessDenied:
      return "access_denied";
    case BrowseFailure::IsDirectory:
      return "is_directory";
    case BrowseFailure::NotDirectory:
      return "not_directory";
  }
  return "unknown";
}

bool IsBrowseRootPath(const std::string& normalized_relative) {
  return normalized_relative == "." || IsDriveDesignator(normalized_relative);
}

BrowsePathStatus NormalizeBrowsePath(std::string_view requested, std::string* normalized,
                                     bool allow_drive_prefix) {
  if (normalized == nullptr) {
    return BrowsePathStatus::Empty;
  }
  normalized->clear();
  if (requested.empty()) {
    return BrowsePathStatus::Empty;
  }
  // 先看首字节：'/' 开头就是绝对路径。盘符（`C:`）在整机根模式下只允许作为首段。
  if (requested.front() == '/') {
    return BrowsePathStatus::Absolute;
  }
  std::size_t index = 0;
  for (;;) {
    const std::size_t slash = requested.find('/', index);
    const std::string_view part =
        requested.substr(index, slash == std::string_view::npos ? std::string_view::npos
                                                               : slash - index);
    for (const char raw : part) {
      const unsigned char byte = static_cast<unsigned char>(raw);
      if (byte < 0x20 || byte == 0x7F) {
        return BrowsePathStatus::IllegalChar;
      }
      // '\\' 在本协议里不是"另一种写法"，而是绕过 '/' 归一的入口：
      // `..\..\Windows` 按 '/' 切分是一个普通名字，而 Windows 会把它当两级上跳。
      if (raw == '\\') {
        return BrowsePathStatus::IllegalChar;
      }
    }
    if (allow_drive_prefix && normalized->empty() && IsDriveDesignator(part)) {
      char drive = static_cast<char>(std::toupper(static_cast<unsigned char>(part[0])));
      normalized->push_back(drive);
      normalized->push_back(':');
    } else {
      // 冒号只允许出现在首段盘符里；其余位置（NTFS 数据流 `file.txt:stream`）一律拒绝。
      if (part.find(':') != std::string_view::npos) {
        return BrowsePathStatus::IllegalChar;
      }
      if (part == "..") {
        // 从根上方出去 = 逃逸。`a/../b` 走到这里时栈里只有 "a"：弹一次之后仍非空，合法。
        if (normalized->empty()) {
          return BrowsePathStatus::Escape;
        }
        const std::size_t cut = normalized->rfind('/');
        if (cut == std::string::npos) {
          normalized->clear();
        } else {
          normalized->erase(cut);
        }
      } else if (!part.empty() && part != ".") {
        // 单段长度上限取 Windows 的 255：更长的名字在目标平台上根本建不出来，接受它只会
        // 让错误从"路径非法"漂移到 OS 的怪 errno。
        if (part.size() > 255) {
          return BrowsePathStatus::IllegalChar;
        }
        if (!normalized->empty()) {
          normalized->push_back('/');
        }
        normalized->append(part.data(), part.size());
        if (normalized->size() > kBrowsePathMaxBytes) {
          return BrowsePathStatus::IllegalChar;
        }
      }
    }
    if (slash == std::string_view::npos) {
      break;
    }
    index = slash + 1;
  }
  if (normalized->empty()) {
    *normalized = ".";
  }
  return BrowsePathStatus::Ok;
}

namespace {

// 分档保守的一侧：判不准时按"不许"处理（NotFound 会让客户端以为是"文件没了"而不报越界）。
BrowseFailure FailureFromStatus(Status status, std::string* detail) {
  switch (status) {
    case Status::NotFound:
      return BrowseFailure::NotFound;
    case Status::AccessDenied:
      return BrowseFailure::AccessDenied;
    case Status::Internal:
      if (detail != nullptr) {
        *detail = "internal error while resolving the path";
      }
      return BrowseFailure::AccessDenied;
    default:
      if (detail != nullptr) {
        *detail = std::string("cannot resolve path: ") + StatusName(status);
      }
      return BrowseFailure::AccessDenied;
  }
}

bool ComponentEqual(const fs::path& left, const fs::path& right) {
#if defined(_WIN32)
  // Windows 的文件系统（NTFS 默认）大小写不敏感：`C:\Users` 与 `c:\users` 是同一个目录，
  // 而解析回来的写法由系统给（盘符大写、其余保留原样）。逐段比大小写不敏感才是"同一个目录"。
  const std::string a = left.u8string();
  const std::string b = right.u8string();
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    const unsigned char ca = static_cast<unsigned char>(a[i]);
    const unsigned char cb = static_cast<unsigned char>(b[i]);
    if (std::tolower(ca) != std::tolower(cb)) {
      return false;
    }
  }
  return true;
#else
  return left == right;
#endif
}

// root 是 target 的祖先或本身（逐分量比较）。为什么不用字符串前缀：`C:\Users\ab` 与
// `C:\Users\abc` 是两条不同的路径，字符串前缀比较会把后者判成前者里面。
bool PathWithin(const fs::path& root, const fs::path& target) {
  auto r = root.begin();
  auto t = target.begin();
  for (; r != root.end(); ++r, ++t) {
    if (t == target.end() || !ComponentEqual(*r, *t)) {
      return false;
    }
  }
  return true;
}

bool PathWithinAny(const std::vector<std::string>& roots, const std::string& absolute) {
  const fs::path target = fs::u8path(absolute);
  for (const std::string& root : roots) {
    if (PathWithin(fs::u8path(root), target)) {
      return true;
    }
  }
  return false;
}

bool CaseFoldLess(std::string_view left, std::string_view right) {
  const std::size_t shared = std::min(left.size(), right.size());
  for (std::size_t i = 0; i < shared; ++i) {
    const unsigned char a = static_cast<unsigned char>(left[i]);
    const unsigned char b = static_cast<unsigned char>(right[i]);
    // 只折叠 ASCII：多字节 UTF-8 的每一段都 >= 0x80，按字节比就是确定的序，
    // 对中文/日文文件名仍稳定（稳定比"按 locale 排序"重要，分页依赖它）。
    const int folded_a = a < 0x80 ? std::tolower(a) : a;
    const int folded_b = b < 0x80 ? std::tolower(b) : b;
    if (folded_a != folded_b) {
      return folded_a < folded_b;
    }
  }
  return left.size() < right.size();
}

struct Resolved {
  BrowseFailure failure{BrowseFailure::None};
  std::string relative;
  std::string absolute;  // 符号链接已解析的绝对路径
  std::string root_absolute;  // 显式目录根的解析后绝对路径（仅用于显示；整机根为空）
  bool is_dir{false};
  bool is_regular{false};
  std::string detail;
};

// 归一 → 接到根上 → 问 OS"这个名字最终是什么" → 逐分量检查仍在根内。
//
// 为什么最后一步必须问 OS：`weakly_canonical` 在 MinGW 的 libstdc++ 上只做词法归一、
// 不解析 Windows 符号链接（见 platform/file_canonical.hpp 文件头）。用它判越界，一条指向
// 根外的目录链接会被判成"在根内"，而列表与下载照样能进去。
Resolved ResolveInsideRoot(const std::string& root, const std::string& requested) {
  Resolved out;
  const bool virtual_root = UsesVirtualRoot(root);
  const BrowsePathStatus normalized =
      NormalizeBrowsePath(requested, &out.relative, virtual_root);
  if (normalized != BrowsePathStatus::Ok) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = std::string("rejected path: ") + BrowsePathStatusName(normalized);
    return out;
  }
  if (virtual_root) {
    // "此电脑"本身不是文件系统目录：列它走 ListBrowseDirectory 的盘符分支，
    // 其余操作（下载/上传/写）必须明确选一个盘。
    if (out.relative == ".") {
      out.failure = BrowseFailure::AccessDenied;
      out.detail = "the drive list is not a directory; choose a drive first";
      return out;
    }
    if (!IsDriveRooted(out.relative)) {
      out.failure = BrowseFailure::AccessDenied;
      out.detail = "path must start with a drive (for example C:/)";
      return out;
    }
    const std::string drive = out.relative.substr(0, 2);
    const std::string drive_root = drive + "\\";
    platform::FinalPath drive_final;
    const Status drive_status = platform::FinalPathOfExisting(drive_root, &drive_final);
    if (!IsOk(drive_status)) {
      out.failure = drive_status == Status::NotFound ? BrowseFailure::NotFound
                                                     : FailureFromStatus(drive_status, &out.detail);
      if (out.failure == BrowseFailure::NotFound) {
        out.detail = "drive is not available: " + drive;
      }
      return out;
    }
    fs::path target = fs::u8path(drive_root);
    if (out.relative.size() > 2) {
      target /= fs::u8path(out.relative.substr(3));
    }
    platform::FinalPath target_final;
    const Status target_status = platform::FinalPathOfExisting(target.u8string(), &target_final);
    if (!IsOk(target_status)) {
      out.failure = FailureFromStatus(target_status, &out.detail);
      return out;
    }
    std::vector<std::string> allowed_roots;
    for (const std::string& candidate : FilesystemRoots()) {
      platform::FinalPath candidate_final;
      if (IsOk(platform::FinalPathOfExisting(candidate, &candidate_final))) {
        allowed_roots.push_back(candidate_final.path);
      }
    }
    if (!PathWithinAny(allowed_roots, target_final.path)) {
      out.failure = BrowseFailure::AccessDenied;
      out.detail = "resolved path is outside all drives";
      return out;
    }
    out.absolute = target_final.path;
    out.is_dir = target_final.is_dir;
    out.is_regular = target_final.is_regular;
    return out;
  }
  platform::FinalPath root_final;
  const Status root_status = platform::FinalPathOfExisting(
      root.empty() ? std::string("/") : root, &root_final);
  if (!IsOk(root_status)) {
    out.failure = FailureFromStatus(root_status, &out.detail);
    return out;
  }
  fs::path target = BuildLexicalPath(root, out.relative);
  platform::FinalPath target_final;
  const Status target_status = platform::FinalPathOfExisting(target.u8string(), &target_final);
  if (!IsOk(target_status)) {
    out.failure = FailureFromStatus(target_status, &out.detail);
    return out;
  }
  if (!PathWithin(fs::u8path(root_final.path), fs::u8path(target_final.path))) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = "resolved path is outside the allowed root";
    return out;
  }
  out.absolute = target_final.path;
  out.root_absolute = root_final.path;
  out.is_dir = target_final.is_dir;
  out.is_regular = target_final.is_regular;
  return out;
}

std::size_t ParsePageToken(std::string_view token, std::size_t fallback) {
  if (token.empty()) {
    return 0;
  }
  std::size_t value = 0;
  for (const char raw : token) {
    if (raw < '0' || raw > '9') {
      return fallback;
    }
    value = value * 10 + static_cast<std::size_t>(raw - '0');
    if (value > 1000000000) {
      return fallback;
    }
  }
  return value;
}

struct Row {
  std::string name;
  bool is_dir;
  std::uint64_t size;
};

void FillPage(std::vector<Row>* rows, const std::string& page_token, std::size_t page_items,
              BrowseListing* out) {
  std::sort(rows->begin(), rows->end(), [](const Row& left, const Row& right) {
    if (left.is_dir != right.is_dir) {
      return left.is_dir;
    }
    if (CaseFoldLess(left.name, right.name)) {
      return true;
    }
    if (CaseFoldLess(right.name, left.name)) {
      return false;
    }
    return left.name < right.name;
  });
  const std::size_t start = ParsePageToken(page_token, rows->size());
  if (start >= rows->size() || page_items == 0) {
    return;
  }
  const std::size_t stop = std::min(rows->size(), start + page_items);
  out->entries.reserve(stop - start);
  for (std::size_t i = start; i < stop; ++i) {
    protocol::FileEntry entry{};
    entry.name = (*rows)[i].name;
    entry.size = (*rows)[i].size;
    entry.is_dir = (*rows)[i].is_dir;
    out->entries.push_back(std::move(entry));
  }
  if (stop < rows->size()) {
    out->next_page_token = std::to_string(stop);
  }
}

}  // namespace

BrowseTarget ResolveBrowseTarget(const std::string& root, const std::string& path, bool want_dir) {
  BrowseTarget out;
  const Resolved resolved = ResolveInsideRoot(root, path);
  out.relative = resolved.relative;
  out.detail = resolved.detail;
  if (resolved.failure != BrowseFailure::None) {
    out.failure = resolved.failure;
    return out;
  }
  // 设备名 / FIFO 之类：能点不能传。一律按"无权限"拒绝，而不是当成普通文件去打开。
  if (!resolved.is_dir && !resolved.is_regular) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = "not a regular file or directory";
    return out;
  }
  if (want_dir && !resolved.is_dir) {
    out.failure = BrowseFailure::NotDirectory;
    out.detail = "not a directory";
    return out;
  }
  if (!want_dir && resolved.is_dir) {
    out.failure = BrowseFailure::IsDirectory;
    out.detail = "is a directory";
    return out;
  }
  out.absolute = resolved.absolute;
  return out;
}

BrowseTarget ResolveBrowseFile(const std::string& root, const std::string& path) {
  return ResolveBrowseTarget(root, path, /*want_dir=*/false);
}

BrowseTarget ResolveBrowseDirectory(const std::string& root, const std::string& path) {
  return ResolveBrowseTarget(root, path, /*want_dir=*/true);
}

bool BrowsePathWithin(const std::string& parent, const std::string& target) {
  return PathWithin(fs::u8path(parent), fs::u8path(target));
}

BrowseFailure ResolveBrowseRootScope(const std::string& root, BrowseRootScope* scope,
                                     std::string* detail) {
  if (scope == nullptr) {
    return BrowseFailure::AccessDenied;
  }
  scope->roots.clear();
  scope->whole_machine = UsesVirtualRoot(root);
  if (scope->whole_machine) {
    for (const std::string& candidate : FilesystemRoots()) {
      platform::FinalPath final;
      if (IsOk(platform::FinalPathOfExisting(candidate, &final))) {
        scope->roots.push_back(final.path);
      }
    }
    if (scope->roots.empty()) {
      if (detail != nullptr) {
        *detail = "no drives available on this machine";
      }
      return BrowseFailure::NotFound;
    }
    return BrowseFailure::None;
  }
  platform::FinalPath final;
  const Status status =
      platform::FinalPathOfExisting(root.empty() ? std::string("/") : root, &final);
  if (!IsOk(status)) {
    return FailureFromStatus(status, detail);
  }
  scope->roots.push_back(final.path);
  return BrowseFailure::None;
}

bool BrowseScopeContains(const BrowseRootScope& scope, const std::string& absolute) {
  return PathWithinAny(scope.roots, absolute);
}

BrowseEntryTarget ResolveBrowseEntry(const std::string& root, const std::string& path) {
  BrowseEntryTarget out;
  const Resolved resolved = ResolveInsideRoot(root, path);
  out.relative = resolved.relative;
  out.detail = resolved.detail;
  if (resolved.failure != BrowseFailure::None) {
    out.failure = resolved.failure;
    return out;
  }
  // 词法路径（root + relative）：删除/改名/移动必须作用在**目录项**上。如果这里用
  // resolved.absolute，删一个指向目录的链接就会把那个目录删掉。
  const fs::path lexical = BuildLexicalPath(root, resolved.relative);
  out.absolute = lexical.u8string();
  out.resolved = resolved.absolute;
  out.is_dir = resolved.is_dir;
  out.is_regular = resolved.is_regular;
  if (!resolved.is_dir && !resolved.is_regular) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = "not a regular file or directory";
  }
  return out;
}

BrowseNewTarget ResolveBrowseNewTarget(const std::string& root, const std::string& path,
                                        bool allow_missing_parents) {
  BrowseNewTarget out;
  const BrowsePathStatus normalized =
      NormalizeBrowsePath(path, &out.relative, UsesVirtualRoot(root));
  if (normalized != BrowsePathStatus::Ok) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = std::string("rejected path: ") + BrowsePathStatusName(normalized);
    return out;
  }
  // "a/.." 归一成 "."：那是根本身，不是"在根里建一个叫 … 的东西"。盘根（C:）同理。
  if (IsBrowseRootPath(out.relative)) {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = "refusing to operate on the browse root itself";
    return out;
  }
  const std::size_t slash = out.relative.rfind('/');
  out.parent_relative = slash == std::string::npos ? "." : out.relative.substr(0, slash);
  out.base = slash == std::string::npos ? out.relative : out.relative.substr(slash + 1);
  if (out.base.empty() || out.base == "." || out.base == "..") {
    out.failure = BrowseFailure::AccessDenied;
    out.detail = "invalid destination name";
    return out;
  }
  BrowseTarget parent = ResolveBrowseDirectory(root, out.parent_relative);
  if (parent.failure != BrowseFailure::None) {
    // mkdir -p 是唯一允许父目录不存在的入口。此时沿路径向上找**最近的已存在祖先**，
    // 对它做同一条根内解析：中间那些还不存在的分量不可能含符号链接，所以这是完整的
    // 越界判定；而一旦某个已存在的祖先是指向根外的链接，这里仍然会拒。
    if (!allow_missing_parents || parent.failure != BrowseFailure::NotFound) {
      out.failure = parent.failure;
      out.detail = parent.detail;
      return out;
    }
    std::string probe = out.parent_relative;
    BrowseTarget ancestor = parent;
    while (ancestor.failure == BrowseFailure::NotFound && probe != ".") {
      const std::size_t cut = probe.rfind('/');
      probe = cut == std::string::npos ? "." : probe.substr(0, cut);
      // 整机根的 "." 是盘符列表，不是目录：探到这里说明盘符本身不可用，保留 NotFound。
      if (probe == "." && UsesVirtualRoot(root)) {
        break;
      }
      ancestor = ResolveBrowseDirectory(root, probe);
    }
    if (ancestor.failure != BrowseFailure::None) {
      out.failure = ancestor.failure;
      out.detail = ancestor.detail;
      return out;
    }
    parent = ancestor;
  }
  out.absolute = BuildLexicalPath(root, out.relative).u8string();
  return out;
}

BrowseListing ListBrowseDirectory(const std::string& root, const std::string& path,
                                  const std::string& page_token, std::size_t page_items) {
  BrowseListing out;
#if defined(_WIN32)
  if (UsesVirtualRoot(root)) {
    std::string normalized;
    const BrowsePathStatus status = NormalizeBrowsePath(path, &normalized, true);
    if (status != BrowsePathStatus::Ok) {
      out.path = normalized.empty() ? std::string(".") : normalized;
      out.failure = BrowseFailure::AccessDenied;
      out.detail = std::string("rejected path: ") + BrowsePathStatusName(status);
      return out;
    }
    out.path = normalized;
    if (normalized == ".") {
      out.root.clear();
      std::vector<Row> rows;
      for (const std::string& candidate : FilesystemRoots()) {
        const std::string name = candidate.substr(0, std::min<std::size_t>(2, candidate.size()));
        if (name.size() == 2 && name[1] == ':') {
          rows.push_back(Row{name, true, 0});
        }
      }
      FillPage(&rows, page_token, page_items, &out);
      return out;
    }
  }
#endif
  const Resolved resolved = ResolveInsideRoot(root, path);
  out.path = resolved.relative;
  out.detail = resolved.detail;
  if (resolved.failure != BrowseFailure::None) {
    out.failure = resolved.failure;
    if (out.path.empty()) {
      out.path = ".";
    }
    return out;
  }
  if (!resolved.is_dir) {
    out.failure = BrowseFailure::NotDirectory;
    out.detail = "not a directory";
    return out;
  }
  out.root = resolved.root_absolute;
  // 不跳过无权限的子项：skip_permission_denied 会把"打不开这个目录"变成"这个目录是空的"，
  // 而用户看到的列表会是错的（少了一整片），日志里也没有任何痕迹。
  std::error_code ec;
  const fs::path absolute = fs::u8path(resolved.absolute);
  fs::directory_iterator iterator(absolute, ec);
  if (ec) {
    out.failure = ec == std::errc::permission_denied ? BrowseFailure::AccessDenied
                                                     : BrowseFailure::NotFound;
    out.detail = std::string("cannot open directory: ") + ec.message();
    return out;
  }
  std::vector<Row> rows;
  const fs::directory_iterator end;
  for (; iterator != end; iterator.increment(ec)) {
    if (ec) {
      out.failure = BrowseFailure::AccessDenied;
      out.detail = std::string("cannot read directory entry: ") + ec.message();
      rows.clear();
      return out;
    }
    const fs::directory_entry& entry = *iterator;
    const std::string name = entry.path().filename().u8string();
    if (name.empty()) {
      continue;
    }
    // is_directory 跟随符号链接（协议明文：链接按目标类型报）。取不到状态时按普通文件报
    // —— 列表本身仍然要出来，点进去时那一步会给出真正的错误码。
    std::error_code entry_ec;
    const bool entry_is_dir = entry.is_directory(entry_ec);
    std::uint64_t size = 0;
    if (!entry_is_dir && !entry_ec) {
      const std::uintmax_t bytes = entry.file_size(entry_ec);
      if (!entry_ec) {
        size = static_cast<std::uint64_t>(bytes);
      }
    }
    rows.push_back(Row{name, entry_is_dir, entry_is_dir ? 0 : size});
  }
  FillPage(&rows, page_token, page_items, &out);
  return out;
}

protocol::ErrorCode BrowseFailureCode(BrowseFailure failure) noexcept {
  switch (failure) {
    case BrowseFailure::Disabled:
      return protocol::ErrorCode::FileDenied;
    case BrowseFailure::NotFound:
      return protocol::ErrorCode::FileNotFound;
    case BrowseFailure::AccessDenied:
      return protocol::ErrorCode::FileAccessDenied;
    case BrowseFailure::IsDirectory:
      return protocol::ErrorCode::FileIsDirectory;
    case BrowseFailure::NotDirectory:
      return protocol::ErrorCode::FileNotDirectory;
    case BrowseFailure::None:
      break;
  }
  return protocol::ErrorCode::Internal;
}

namespace {

protocol::ErrorCode FailureCode(BrowseFailure failure) { return BrowseFailureCode(failure); }

void SetFailure(protocol::FileList* response, BrowseFailure failure, const std::string& detail) {
  response->error_code = std::string(protocol::ErrorCodeName(FailureCode(failure)));
  response->message = detail;
  response->entries.clear();
  response->page_token.clear();
}

}  // namespace

FileBrowser::FileBrowser(std::string root, bool enabled)
    : root_(std::move(root)), enabled_(enabled) {}

void FileBrowser::OnList(const protocol::FileList& request, protocol::FileList* response) const {
  if (response == nullptr) {
    return;
  }
  response->path = request.path;
  response->reply = true;
  if (!enabled_) {
    SetFailure(response, BrowseFailure::Disabled,
               "file channel disabled on this host (--allow-file-transfer)");
    return;
  }
  BrowseListing listing = ListBrowseDirectory(root_, request.path, request.page_token);
  if (!listing.path.empty()) {
    response->path = listing.path;
  }
  response->root = listing.root.empty() ? root_ : listing.root;
  if (listing.failure != BrowseFailure::None) {
    SetFailure(response, listing.failure, listing.detail);
    return;
  }
  response->entries = std::move(listing.entries);
  response->page_token = std::move(listing.next_page_token);
  // 成功时显式清掉错误字段：应答对象可能被复用（单测就这么用），留上一轮的错误会让
  // "有 entries 也有 error_code"这种自相矛盾的帧上线。
  response->error_code.clear();
  response->message.clear();
}

bool FileBrowser::OnGet(const protocol::FileGet& request, protocol::FileGet* response,
                        std::string* absolute) const {
  if (response == nullptr) {
    return false;
  }
  response->path = request.path;
  response->reply = true;
  if (!enabled_) {
    response->error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
    response->message = "file channel disabled on this host (--allow-file-transfer)";
    return false;
  }
  const BrowseTarget target = ResolveBrowseFile(root_, request.path);
  if (target.failure != BrowseFailure::None) {
    response->error_code = std::string(protocol::ErrorCodeName(FailureCode(target.failure)));
    response->message = target.detail;
    return false;
  }
  // 成功时清掉错误字段（见 OnList 的同一条理由），并且不填 error_code：调用方据此决定
  // "要不要再回一条"。offer 由 runner 发出 —— 本类不认识发送端（窗口信用只有一份实现，
  // 在 file_transfer.cpp）。
  response->error_code.clear();
  response->message.clear();
  if (absolute != nullptr) {
    *absolute = target.absolute;
  }
  return true;
}

bool BrowseRelativeOf(const std::string& root, const std::string& absolute,
                      std::string* relative) {
  if (relative == nullptr || absolute.empty()) {
    return false;
  }
  relative->clear();
#if defined(_WIN32)
  if (UsesVirtualRoot(root)) {
    platform::FinalPath target_final;
    if (!IsOk(platform::FinalPathOfExisting(absolute, &target_final))) {
      return false;
    }
    const fs::path target_path = fs::u8path(target_final.path);
    auto component = target_path.begin();
    if (component == target_path.end()) {
      return false;
    }
    std::string root_name = component->u8string();
    if (!IsDriveDesignator(root_name)) {
      return false;
    }
    root_name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(root_name[0])));
    ++component;
    if (component == target_path.end() || component->u8string() != "\\") {
      return false;
    }
    ++component;
    std::string result = root_name;
    for (; component != target_path.end(); ++component) {
      const std::string part = component->u8string();
      if (part.empty()) {
        continue;
      }
      result += "/";
      result += part;
    }
    *relative = result;
    return true;
  }
#endif
  platform::FinalPath root_final;
  if (!IsOk(platform::FinalPathOfExisting(root.empty() ? std::string("/") : root, &root_final))) {
    return false;
  }
  platform::FinalPath target_final;
  if (!IsOk(platform::FinalPathOfExisting(absolute, &target_final))) {
    return false;
  }
  const fs::path root_path = fs::u8path(root_final.path);
  const fs::path target_path = fs::u8path(target_final.path);
  if (!PathWithin(root_path, target_path)) {
    return false;
  }
  // 逐分量求相对路径。**不用** fs::relative：它在 MinGW 上同样只做词法归一，
  // 而这里的两个路径都已经由 OS 解析过，逐分量比才是确定的。
  auto r = root_path.begin();
  auto t = target_path.begin();
  while (r != root_path.end() && t != target_path.end()) {
    ++r;
    ++t;
  }
  fs::path result;
  for (; t != target_path.end(); ++t) {
    result /= *t;
  }
  *relative = result.empty() ? std::string(".") : result.generic_u8string();
  return true;
}

bool FileBrowser::ResolveUploadTarget(const std::string& target_dir, std::string* absolute,
                                      protocol::FileRejectReason* reason,
                                      std::string* detail) const {
  if (absolute == nullptr || reason == nullptr || detail == nullptr) {
    return false;
  }
  absolute->clear();
  detail->clear();
  if (target_dir.empty()) {
    return true;  // 空 = 老行为（接收端的默认目录），由接收端自己决定。
  }
  if (!enabled_) {
    *reason = protocol::FileRejectReason::Denied;
    *detail = "file channel disabled on this host (--allow-file-transfer)";
    return false;
  }
  const BrowseTarget target = ResolveBrowseDirectory(root_, target_dir);
  if (target.failure == BrowseFailure::None) {
    *absolute = target.absolute;
    return true;
  }
  // file_reject 的枚举只有五个成员（rev 21 定的语义：换目录 / 开授权 / 重试 / 放弃 / 升级）。
  // 落点不存在、越界、不是目录在用户那里的处置相同：换一个目录 —— 所以统一 Denied，
  // 真正的原因进 detail（日志与界面都读它）。
  *reason = protocol::FileRejectReason::Denied;
  *detail = std::string("target_dir ") + BrowseFailureName(target.failure) + ": " + target.detail;
  return false;
}

}  // namespace session
}  // namespace nycdesk
