// 远端文件管理器的写操作实现。设计口径见头文件与 handoffs/file-manager-contract.md。

#include "nycdesk/session/file_manager.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "nycdesk/errors_gen.hpp"
#include "nycdesk/platform/file_canonical.hpp"
#include "nycdesk/platform/file_ops.hpp"
#include "nycdesk/session/file_browse.hpp"
#include "nycdesk/session/file_transfer.hpp"

namespace nycdesk {
namespace session {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kCopyChunkBytes = 64u * 1024u;

std::string CodeName(protocol::ErrorCode code) {
  return std::string(protocol::ErrorCodeName(code));
}

// OS 状态 → wire 错误码。顺序即优先级，判据是**用户的下一步动作**：
// NotFound 换路径、AccessDenied 停手、Busy 等一会、DiskFull 清空间、其余看 message。
protocol::ErrorCode CodeForStatus(Status status) {
  switch (status) {
    case Status::NotFound:
      return protocol::ErrorCode::FileNotFound;
    case Status::AccessDenied:
      return protocol::ErrorCode::FileAccessDenied;
    case Status::Busy:
      return protocol::ErrorCode::FileBusy;
    case Status::AlreadyExists:
      return protocol::ErrorCode::FileExists;
    case Status::DiskFull:
      return protocol::ErrorCode::FileDiskFull;
    case Status::Ok:
      break;
    default:
      break;
  }
  return protocol::ErrorCode::FileIoError;
}

void SetFailure(protocol::ErrorCode code, const std::string& detail, std::string* error_code,
                std::string* message) {
  if (error_code != nullptr) {
    *error_code = CodeName(code);
  }
  if (message != nullptr) {
    *message = detail;
  }
}

std::string SuffixName(const fs::path& path) {
  const std::string name = path.filename().u8string();
  return name;
}

// 存在性 + 类型。**不用 fs::exists 判断失败**（见 platform/file_ops.hpp 的文件头）：
// symlink_status 带 error_code，NotFound 只对应"确实没有"。符号链接按目标类型报，
// 与 file_list 同一条口径。
bool ProbePath(const std::string& path, bool* exists, bool* is_dir, Status* failure) {
  *exists = false;
  *is_dir = false;
  std::error_code error;
  fs::file_status status = fs::symlink_status(fs::u8path(path), error);
  if (error) {
    if (error == std::errc::no_such_file_or_directory ||
        error == std::errc::not_a_directory) {
      return true;
    }
    *failure = platform::StatusFromErrorCode(error);
    return false;
  }
  if (fs::is_symlink(status)) {
    status = fs::status(fs::u8path(path), error);
    if (error) {
      if (error == std::errc::no_such_file_or_directory) {
        *exists = true;  // 链接本身在；目标没了。删除/改名作用在链接上，仍算存在。
        return true;
      }
      *failure = platform::StatusFromErrorCode(error);
      return false;
    }
  }
  *exists = true;
  *is_dir = fs::is_directory(status);
  return true;
}

bool CountTree(const std::string& absolute, std::uint64_t* entries, std::uint64_t* bytes,
               std::string* detail) {
  std::error_code error;
  const fs::path path = fs::u8path(absolute);
  const fs::file_status status = fs::symlink_status(path, error);
  if (error) {
    *detail = std::string("cannot inspect entry: ") + error.message();
    return false;
  }
  if (fs::is_symlink(status) || !fs::is_directory(status)) {
    ++*entries;
    if (fs::is_regular_file(status)) {
      const std::uintmax_t size = fs::file_size(path, error);
      if (!error) {
        *bytes += static_cast<std::uint64_t>(size);
      }
    }
    return true;
  }
  ++*entries;
  fs::directory_iterator iterator(path, error);
  if (error) {
    *detail = std::string("cannot read directory: ") + error.message();
    return false;
  }
  const fs::directory_iterator end;
  for (; iterator != end; iterator.increment(error)) {
    if (error) {
      *detail = std::string("cannot read directory entry: ") + error.message();
      return false;
    }
    if (!CountTree(iterator->path().u8string(), entries, bytes, detail)) {
      return false;
    }
  }
  return true;
}

// 打开一个"不覆盖"或"覆盖"的目标。MSVC /W4 /WX 把 fopen 判成 C4996 错误；这里按平台
// 走 fopen_s，而不是给整个目标加 _CRT_SECURE_NO_WARNINGS（那会顺带放过别的弃用检查）。
std::FILE* OpenTarget(const std::string& path, bool overwrite) {
#if defined(_MSC_VER)
  std::FILE* file = nullptr;
  if (fopen_s(&file, path.c_str(), overwrite ? "wb" : "wbx") != 0) {
    return nullptr;
  }
  return file;
#else
  return std::fopen(path.c_str(), overwrite ? "wb" : "wbx");
#endif
}

// 复制一整个条目（移动跨卷的退化路径用）。目标已存在即失败，绝不覆盖。
bool CopyTreeSync(const std::string& from, const std::string& to, std::string* detail) {
  std::error_code error;
  const fs::path source = fs::u8path(from);
  const fs::file_status status = fs::symlink_status(source, error);
  if (error) {
    *detail = std::string("cannot inspect source: ") + error.message();
    return false;
  }
  if (fs::is_directory(status) && !fs::is_symlink(status)) {
    if (!fs::create_directory(fs::u8path(to), error) && error) {
      *detail = std::string("cannot create directory: ") + error.message();
      return false;
    }
    fs::directory_iterator iterator(source, error);
    if (error) {
      *detail = std::string("cannot read source directory: ") + error.message();
      return false;
    }
    const fs::directory_iterator end;
    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        *detail = std::string("cannot read source directory: ") + error.message();
        return false;
      }
      const std::string name = iterator->path().filename().u8string();
      if (!CopyTreeSync(iterator->path().u8string(), (fs::u8path(to) / fs::u8path(name)).u8string(),
                        detail)) {
        return false;
      }
    }
    return true;
  }
  std::FILE* input = nullptr;
  std::uint64_t size = 0;
  const Status opened = platform::OpenFile(from, platform::FileOpenMode::Read, &input, &size);
  if (!IsOk(opened)) {
    *detail = std::string("cannot open source: ") + StatusName(opened);
    return false;
  }
  std::FILE* output = OpenTarget(to, false);
  if (output == nullptr) {
    std::fclose(input);
    *detail = "cannot create destination (already exists or access denied)";
    return false;
  }
  std::vector<char> buffer(kCopyChunkBytes);
  bool ok = true;
  for (;;) {
    const std::size_t read = std::fread(buffer.data(), 1, buffer.size(), input);
    if (read > 0 && std::fwrite(buffer.data(), 1, read, output) != read) {
      ok = false;
      *detail = "write failed";
      break;
    }
    if (read < buffer.size()) {
      if (std::ferror(input) != 0) {
        ok = false;
        *detail = "read failed";
      }
      break;
    }
  }
  std::fclose(input);
  if (std::fclose(output) != 0 && ok) {
    ok = false;
    *detail = "close failed";
  }
  if (!ok) {
    std::error_code ignored;
    fs::remove(fs::u8path(to), ignored);
  }
  return ok;
}

std::string JoinRelative(const std::string& parent, const std::string& name) {
  return parent.empty() ? name : parent + "/" + name;
}

}  // namespace

FileManager::FileManager(std::string root, bool enabled)
    : root_(std::move(root)), enabled_(enabled) {}

FileManager::~FileManager() = default;

void FileManager::OnMkdir(const protocol::FileMkdir& request,
                          protocol::FileMkdir* response) const {
  if (response == nullptr) {
    return;
  }
  response->path = request.path;
  response->parents = request.parents;
  response->reply = true;
  response->ok = false;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return;
  }
  const BrowseNewTarget target =
      ResolveBrowseNewTarget(root_, request.path, request.parents);
  if (target.failure != BrowseFailure::None) {
    SetFailure(BrowseFailureCode(target.failure), target.detail, &response->error_code,
               &response->message);
    return;
  }
  bool exists = false;
  bool is_dir = false;
  Status probe_status = Status::Ok;
  if (!ProbePath(target.absolute, &exists, &is_dir, &probe_status)) {
    SetFailure(CodeForStatus(probe_status), std::string("cannot inspect destination: ") +
                                               StatusName(probe_status),
               &response->error_code, &response->message);
    return;
  }
  if (exists) {
    // parents=true 的 mkdir -p 语义：已存在且是目录就是成功（幂等，重试安全）。
    if (is_dir && request.parents) {
      response->ok = true;
      return;
    }
    SetFailure(protocol::ErrorCode::FileExists,
               is_dir ? "destination already exists" : "destination exists and is not a directory",
               &response->error_code, &response->message);
    return;
  }
  std::error_code error;
  if (request.parents) {
    fs::create_directories(fs::u8path(target.absolute), error);
  } else {
    fs::create_directory(fs::u8path(target.absolute), error);
  }
  if (error) {
    if (error == std::errc::file_exists) {
      // 与上面的检查之间被别的进程抢建：仍然按"已存在"回答，而不是盖成 IO 错误。
      if (request.parents) {
        response->ok = true;
        return;
      }
      SetFailure(protocol::ErrorCode::FileExists, "destination already exists",
                 &response->error_code, &response->message);
      return;
    }
    SetFailure(CodeForStatus(platform::StatusFromErrorCode(error)),
               std::string("cannot create directory: ") + error.message(),
               &response->error_code, &response->message);
    return;
  }
  response->ok = true;
}

void FileManager::OnDelete(const protocol::FileDelete& request,
                           protocol::FileDelete* response) const {
  if (response == nullptr) {
    return;
  }
  response->path = request.path;
  response->recursive = request.recursive;
  response->permanent = true;
  response->reply = true;
  response->ok = false;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return;
  }
  const BrowseEntryTarget target = ResolveBrowseEntry(root_, request.path);
  if (target.failure != BrowseFailure::None) {
    SetFailure(BrowseFailureCode(target.failure), target.detail, &response->error_code,
               &response->message);
    return;
  }
  if (target.relative == ".") {
    SetFailure(protocol::ErrorCode::FileAccessDenied, "refusing to delete the browse root",
               &response->error_code, &response->message);
    return;
  }
  if (target.is_dir && !request.recursive) {
    SetFailure(protocol::ErrorCode::FileRecursiveRequired,
               "deleting a directory requires recursive=true",
               &response->error_code, &response->message);
    return;
  }
  std::uint64_t entries = 0;
  std::uint64_t bytes = 0;
  std::string detail;
  if (!CountTree(target.absolute, &entries, &bytes, &detail)) {
    SetFailure(protocol::ErrorCode::FileIoError, detail, &response->error_code,
               &response->message);
    return;
  }
  std::error_code error;
  std::uintmax_t removed = 0;
  if (target.is_dir) {
    removed = fs::remove_all(fs::u8path(target.absolute), error);
  } else {
    const bool ok = fs::remove(fs::u8path(target.absolute), error);
    removed = ok ? 1 : 0;
  }
  if (error) {
    SetFailure(CodeForStatus(platform::StatusFromErrorCode(error)),
               std::string("cannot delete: ") + error.message(), &response->error_code,
               &response->message);
    return;
  }
  if (removed == 0) {
    SetFailure(protocol::ErrorCode::FileNotFound, "the entry disappeared before it was deleted",
               &response->error_code, &response->message);
    return;
  }
  response->ok = true;
  response->entries_removed = static_cast<std::uint32_t>(entries);
  response->bytes_freed = bytes;
}

bool FileManager::MoveAcrossVolumes(const std::string& from_absolute,
                                    const std::string& to_absolute,
                                    std::string* detail) const {
  if (!CopyTreeSync(from_absolute, to_absolute, detail)) {
    return false;
  }
  std::error_code error;
  fs::remove_all(fs::u8path(from_absolute), error);
  if (error) {
    *detail = std::string("copied to the destination but could not remove the source: ") +
              error.message();
    return false;
  }
  return true;
}

bool FileManager::MoveEntry(const std::string& from_relative, const std::string& to_relative,
                            protocol::FileMoveMode* mode, protocol::ErrorCode* failure_code,
                            std::string* detail) const {
  const BrowseEntryTarget source = ResolveBrowseEntry(root_, from_relative);
  if (source.failure != BrowseFailure::None) {
    *failure_code = BrowseFailureCode(source.failure);
    *detail = source.detail;
    return false;
  }
  if (source.relative == ".") {
    *failure_code = protocol::ErrorCode::FileAccessDenied;
    *detail = "refusing to move the browse root";
    return false;
  }
  const BrowseNewTarget dest = ResolveBrowseNewTarget(root_, to_relative);
  if (dest.failure != BrowseFailure::None) {
    *failure_code = BrowseFailureCode(dest.failure);
    *detail = dest.detail;
    return false;
  }
  if (source.relative == dest.relative) {
    *failure_code = protocol::ErrorCode::FileExists;
    *detail = "source and destination are the same path";
    return false;
  }
  if (BrowsePathWithin(source.absolute, dest.absolute)) {
    *failure_code = protocol::ErrorCode::FileAccessDenied;
    *detail = "cannot move a directory into itself";
    return false;
  }
  bool exists = false;
  bool is_dir = false;
  Status probe_status = Status::Ok;
  if (!ProbePath(dest.absolute, &exists, &is_dir, &probe_status)) {
    *failure_code = CodeForStatus(probe_status);
    *detail = std::string("cannot inspect destination: ") + StatusName(probe_status);
    return false;
  }
  if (exists) {
    *failure_code = protocol::ErrorCode::FileExists;
    *detail = "destination already exists";
    return false;
  }
  const Status moved = platform::MoveFileNoReplace(source.absolute, dest.absolute);
  if (IsOk(moved)) {
    *mode = protocol::FileMoveMode::Rename;
    return true;
  }
  if (moved == Status::AlreadyExists) {
    *failure_code = protocol::ErrorCode::FileExists;
    *detail = "destination already exists";
    return false;
  }
  // 只有"跨卷"才值得退化成复制+删源。权限/占用/磁盘满重试同一件事不会变好。
  if (moved == Status::CrossDevice) {
    *mode = protocol::FileMoveMode::CopyDelete;
    if (!MoveAcrossVolumes(source.absolute, dest.absolute, detail)) {
      *failure_code = protocol::ErrorCode::FileIoError;
      return false;
    }
    return true;
  }
  *failure_code = CodeForStatus(moved);
  *detail = std::string("rename failed: ") + StatusName(moved);
  return false;
}

void FileManager::OnMove(const protocol::FileMove& request,
                         protocol::FileMove* response) const {
  if (response == nullptr) {
    return;
  }
  response->from = request.from;
  response->to = request.to;
  response->reply = true;
  response->ok = false;
  response->mode = protocol::FileMoveMode::Rename;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return;
  }
  protocol::FileMoveMode mode = protocol::FileMoveMode::Rename;
  protocol::ErrorCode failure = protocol::ErrorCode::FileIoError;
  std::string detail;
  if (MoveEntry(request.from, request.to, &mode, &failure, &detail)) {
    response->ok = true;
    response->mode = mode;
    return;
  }
  response->mode = mode;
  SetFailure(failure, detail, &response->error_code, &response->message);
}

void FileManager::OnRename(const protocol::FileRename& request,
                           protocol::FileRename* response) const {
  if (response == nullptr) {
    return;
  }
  response->path = request.path;
  response->name = request.name;
  response->reply = true;
  response->ok = false;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return;
  }
  // 新名字必须是**纯基名**：与 rev 21 落盘的 IsSafeFileName 同一把尺子，避免"改名"
  // 变成一条能把文件搬到另一个目录的旁路。
  if (!IsSafeFileName(request.name)) {
    SetFailure(protocol::ErrorCode::FileAccessDenied, "new name must be a plain file name",
               &response->error_code, &response->message);
    return;
  }
  const BrowseEntryTarget source = ResolveBrowseEntry(root_, request.path);
  if (source.failure != BrowseFailure::None) {
    SetFailure(BrowseFailureCode(source.failure), source.detail, &response->error_code,
               &response->message);
    return;
  }
  if (source.relative == ".") {
    SetFailure(protocol::ErrorCode::FileAccessDenied, "refusing to rename the browse root",
               &response->error_code, &response->message);
    return;
  }
  const std::size_t slash = source.relative.rfind('/');
  const std::string parent = slash == std::string::npos ? "" : source.relative.substr(0, slash);
  const std::string target_relative = parent.empty() ? request.name : parent + "/" + request.name;
  protocol::FileMoveMode mode = protocol::FileMoveMode::Rename;
  protocol::ErrorCode failure = protocol::ErrorCode::FileIoError;
  std::string detail;
  if (MoveEntry(source.relative, target_relative, &mode, &failure, &detail)) {
    response->ok = true;
    response->new_path = target_relative;
    return;
  }
  SetFailure(failure, detail, &response->error_code, &response->message);
}

void FileManager::OnStat(const protocol::FileStat& request,
                         protocol::FileStat* response) const {
  if (response == nullptr) {
    return;
  }
  response->reply = true;
  response->ok = false;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return;
  }
  if (request.paths.size() > kStatBatchMax) {
    SetFailure(protocol::ErrorCode::FileIoError,
               "too many paths in one stat request (max 4096)",
               &response->error_code, &response->message);
    return;
  }
  response->stats.reserve(request.paths.size());
  for (const std::string& path : request.paths) {
    protocol::FileStatEntry entry{};
    entry.path = path;
    const BrowseEntryTarget target = ResolveBrowseEntry(root_, path);
    if (target.failure != BrowseFailure::None) {
      entry.exists = false;
      entry.is_dir = false;
      entry.size = 0;
      entry.mtime_ms = 0;
      entry.error_code = CodeName(BrowseFailureCode(target.failure));
      response->stats.push_back(std::move(entry));
      continue;
    }
    platform::PathInfo info{};
    const Status status = platform::QueryPathInfo(target.absolute, &info);
    if (!IsOk(status)) {
      // 解析成功但查属性失败（权限/被占用）：如实分档，不把"查不到"说成"不存在"。
      entry.exists = false;
      entry.error_code = CodeName(CodeForStatus(status));
      response->stats.push_back(std::move(entry));
      continue;
    }
    entry.exists = true;
    entry.is_dir = info.is_dir;
    entry.size = info.is_dir ? 0 : info.size;
    entry.mtime_ms = info.mtime_ms;
    response->stats.push_back(std::move(entry));
  }
  response->ok = true;
}

bool FileManager::EnumerateTree(const std::string& absolute, const std::string& relative,
                                const std::string& dest_suffix, bool is_root,
                                std::uint32_t group, const std::string& root_final,
                                std::string* detail) {
  std::error_code error;
  const fs::path path = fs::u8path(absolute);
  CopyItem item{};
  item.source_absolute = absolute;
  item.relative = relative;
  item.dest_suffix = dest_suffix;
  item.group = group;
  item.is_root = is_root;

  // 「这个名字现在是什么」只能问 OS：MinGW 的 libstdc++ 16 对 Windows 符号链接一律报成目标
  // 本身的类型（实测 symlink_status 的 is_symlink 恒为 false），MSVC 却能报出来。按 is_symlink
  // 分支就是「在一条工具链上守着、在另一条上敞着」，所以这里对**每一个条目**调
  // platform::FinalPathOfExisting，两条工具链走同一套判定：
  //   * 落点在浏览根外 -> 逐条 FILE_ACCESS_DENIED。枚举是直接递归子项的，不经过
  //     ResolveBrowseEntry 的边界检查，一条指向根外的链接就是根外可读文件唯一的出口；
  //   * final.is_reparse 是「这项目录项本身是链接」的**唯一**判据（Windows 看 reparse tag、
  //     Linux 看 lstat）：文件链接按目标内容复制（仅限根内），目录链接一律不跟随 ——
  //     指向祖先的 junction 成环，靠它才拦得住；
  //   * 不能用「词法路径 vs 落点是否相同」去推链接：BrowseEntryTarget::absolute 是词法路径
  //     （file_browse.cpp:317 起），根在 subst/映射盘/junction 下时，每个真实子目录的落点都
  //     与它不同，那样推会把整棵树的目录都拒成 FILE_ACCESS_DENIED；
  //   * 硬链接是同一条文件的另一个目录项，落点就是它自己 -> 按根内普通文件复制。这不是
  //     漏判：硬链接不携带「原路径在根外」这个信息，也没有可判的边界；
  //   * Windows 建符号链接要开发者模式（SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE）或
  //     管理员权限，所以这不是无条件提权；但链接一旦存在就必须判。
  //
  // 逐条目解析的代价是一次属性查询，与随后 fs::file_size 的 syscall 同量级；换来的是
  // 不依赖哪条 STL 认不认符号链接。
  platform::FinalPath final;
  const Status resolved = platform::FinalPathOfExisting(absolute, &final);
  if (!IsOk(resolved)) {
    // 逐条失败，让用户看到是这一条不行而不是整次复制中断。原因照 Status 如实写：
    // 悬空链接是 NotFound、被独占打开/ACL 拒绝是 AccessDenied —— 折叠成一句
    // "dangling link" 会让用户去修一条其实完好的链接。
    item.failure_code = CodeName(CodeForStatus(resolved));
    item.failure_message = std::string("cannot resolve the entry (") + StatusName(resolved) + ")";
    job_->items.push_back(std::move(item));
    return true;
  }
  // 源本身（is_root）已经由 ResolveBrowseEntry 判过根内（它的 absolute 就是解析后的路径），
  // 这里只判子项。
  if (!is_root && !BrowsePathWithin(root_final, final.path)) {
    item.failure_code = CodeName(protocol::ErrorCode::FileAccessDenied);
    item.failure_message = "symlink target is outside the browse root";
    job_->items.push_back(std::move(item));
    return true;
  }
  // 源本身不再看 is_reparse：用户明确选中的那个条目已经由 ResolveBrowseEntry 解析过根内，
  // 与 file_browse 对「条目」的语义一致（能看见的就能当源），否则「点一个 junction 目录
  // 复制」会得到"能列出来、却一条都复制不了"。子项仍然一律不跟随。
  item.is_dir = final.is_dir && (!final.is_reparse || is_root);
  if (!item.is_dir) {
    if (final.is_dir) {
      item.failure_code = CodeName(protocol::ErrorCode::FileAccessDenied);
      item.failure_message = "symlinks to directories are not copied";
    } else if (!final.is_regular) {
      item.failure_code = CodeName(protocol::ErrorCode::FileAccessDenied);
      item.failure_message = "not a regular file or directory";
    } else {
      const std::uintmax_t size = fs::file_size(path, error);
      if (error) {
        item.failure_code = CodeName(protocol::ErrorCode::FileIoError);
        item.failure_message = error.message();
      } else {
        item.size = static_cast<std::uint64_t>(size);
      }
    }
    job_->items.push_back(std::move(item));
    return true;
  }
  job_->items.push_back(std::move(item));
  if (job_->items.size() > 200000) {
    *detail = "source tree has too many entries (max 200000)";
    return false;
  }
  fs::directory_iterator iterator(path, error);
  if (error) {
    *detail = std::string("cannot read source directory: ") + error.message();
    return false;
  }
  const fs::directory_iterator end;
  for (; iterator != end; iterator.increment(error)) {
    if (error) {
      *detail = std::string("cannot read source directory: ") + error.message();
      return false;
    }
    const std::string name = iterator->path().filename().u8string();
    if (name.empty()) {
      continue;
    }
    const std::string child_relative = JoinRelative(relative, name);
    const std::string child_suffix = JoinRelative(dest_suffix, name);
    if (!EnumerateTree(iterator->path().u8string(), child_relative, child_suffix, false, group,
                       root_final, detail)) {
      return false;
    }
  }
  return true;
}

bool FileManager::EnumerateSources(const protocol::FileCopyStart& request,
                                   const std::string& dest_dir_absolute,
                                   protocol::ErrorCode* failure_code, std::string* detail) {
  // 子项的根内判定要用**解析后**的根：逐条解析根等于每个链接一次多余的 syscall，
  // 而根在一次复制里不会变。
  platform::FinalPath root_final;
  const Status root_status = platform::FinalPathOfExisting(root_, &root_final);
  if (!IsOk(root_status)) {
    *failure_code = CodeForStatus(root_status);
    *detail = "cannot resolve the browse root";
    return false;
  }
  for (std::size_t i = 0; i < request.sources.size(); ++i) {
    const BrowseEntryTarget source = ResolveBrowseEntry(root_, request.sources[i]);
    if (source.failure != BrowseFailure::None) {
      *failure_code = BrowseFailureCode(source.failure);
      *detail = source.detail;
      return false;
    }
    if (source.relative == ".") {
      *failure_code = protocol::ErrorCode::FileAccessDenied;
      *detail = "refusing to copy the browse root";
      return false;
    }
    if (source.is_dir && !request.recursive) {
      *failure_code = protocol::ErrorCode::FileRecursiveRequired;
      *detail = "copying a directory requires recursive=true";
      return false;
    }
    // 目标目录在 OnCopyStart 里已经解析过一次：多源复制时逐源重解就是 N 次 syscalls +
    // N 次符号链接解析，而且两次解析之间的结果变化会让「是否复制进自己里面」与真正的
    // 落点不是同一个目录。
    if (BrowsePathWithin(source.absolute, dest_dir_absolute)) {
      *failure_code = protocol::ErrorCode::FileAccessDenied;
      *detail = "cannot copy a directory into itself";
      return false;
    }
    CopyRoot root{};
    root.source_absolute = source.absolute;
    root.relative = source.relative;
    root.name = SuffixName(fs::u8path(source.absolute));
    if (root.name.empty()) {
      *detail = "cannot determine the source file name";
      return false;
    }
    root.dest_absolute = (fs::u8path(dest_dir_absolute) / fs::u8path(root.name)).u8string();
    job_->roots.push_back(root);
    if (!EnumerateTree(source.absolute, source.relative, "", true,
                       static_cast<std::uint32_t>(i), root_final.path, detail)) {
      *failure_code = protocol::ErrorCode::FileAccessDenied;
      return false;
    }
  }
  // 总字节只在枚举全部结束时算一次：进度回调每 200ms 一条，就在回调里遍历 20 万个条目
  // 求和等于每秒 5 次 20 万次累加，而它与复制共用同一个会话线程，直接吃掉复制吞吐。
  for (const CopyItem& item : job_->items) {
    job_->bytes_total += item.size;
  }
  return true;
}

bool FileManager::OnCopyStart(const protocol::FileCopyStart& request,
                              protocol::FileCopyStart* response) {
  if (response == nullptr) {
    return false;
  }
  response->copy_id = request.copy_id;
  response->sources = request.sources;
  response->dest_dir = request.dest_dir;
  response->recursive = request.recursive;
  response->conflict = request.conflict;
  response->reply = true;
  response->ok = false;
  response->root = root_;
  if (!enabled_) {
    SetFailure(protocol::ErrorCode::FileDenied,
               "file channel disabled on this host (--allow-file-transfer)",
               &response->error_code, &response->message);
    return false;
  }
  if (request.copy_id.empty() || request.sources.empty()) {
    SetFailure(protocol::ErrorCode::FileIoError, "copy_id and at least one source are required",
               &response->error_code, &response->message);
    return false;
  }
  if (job_ != nullptr) {
    SetFailure(protocol::ErrorCode::FileBusy, "another copy is already in progress",
               &response->error_code, &response->message);
    return false;
  }
  std::unique_ptr<CopyJob> job(new CopyJob());
  job->id = request.copy_id;
  job->conflict = request.conflict;
  const BrowseTarget dest = ResolveBrowseDirectory(root_, request.dest_dir);
  if (dest.failure != BrowseFailure::None) {
    SetFailure(BrowseFailureCode(dest.failure), dest.detail, &response->error_code,
               &response->message);
    return false;
  }
  job->dest_dir_absolute = dest.absolute;
  job_ = std::move(job);
  std::string detail;
  protocol::ErrorCode failure = protocol::ErrorCode::FileAccessDenied;
  if (!EnumerateSources(request, job_->dest_dir_absolute, &failure, &detail)) {
    job_.reset();
    SetFailure(failure, detail, &response->error_code, &response->message);
    return false;
  }
  response->ok = true;
  return true;
}

std::string FileManager::ResolveDestSuffix(const std::string& suffix) const {
  if (job_ == nullptr) {
    return suffix;
  }
  std::string best_from;
  std::string best_to;
  for (const auto& rule : job_->remaps) {
    const std::string& from = rule.first;
    if (suffix.size() < from.size()) {
      continue;
    }
    if (suffix.compare(0, from.size(), from) != 0) {
      continue;
    }
    if (suffix.size() != from.size() && suffix[from.size()] != '/') {
      continue;
    }
    if (from.size() >= best_from.size()) {
      best_from = from;
      best_to = rule.second;
    }
  }
  if (best_from.empty()) {
    return suffix;
  }
  return best_to + suffix.substr(best_from.size());
}

bool FileManager::SuffixSkipped(const std::string& suffix) const {
  if (job_ == nullptr) {
    return false;
  }
  for (const std::string& prefix : job_->skip_prefixes) {
    if (suffix == prefix) {
      return true;
    }
    if (suffix.size() > prefix.size() && suffix.compare(0, prefix.size(), prefix) == 0 &&
        suffix[prefix.size()] == '/') {
      return true;
    }
  }
  return false;
}

std::string FileManager::UniqueDest(const std::string& absolute, bool is_dir) const {
  const fs::path path = fs::u8path(absolute);
  const std::string stem = is_dir ? path.filename().u8string() : path.stem().u8string();
  const std::string extension = is_dir ? "" : path.extension().u8string();
  for (int index = 1; index < 10000; ++index) {
    const std::string candidate =
        stem + " (" + std::to_string(index) + ")" + extension;
    const fs::path target = path.parent_path() / fs::u8path(candidate);
    bool exists = false;
    bool dir = false;
    Status failure = Status::Ok;
    if (!ProbePath(target.u8string(), &exists, &dir, &failure)) {
      return target.u8string();
    }
    if (!exists) {
      return target.u8string();
    }
  }
  return absolute;
}

void FileManager::StartItem(std::uint64_t now_ms) {
  (void)now_ms;
  if (job_ == nullptr || job_->index >= job_->items.size()) {
    return;
  }
  CopyItem& item = job_->items[job_->index];
  CopyRoot& root = job_->roots[item.group];
  if (!root.resolved) {
    root.resolved = true;
    root.dest_absolute = job_->dest_dir_absolute.empty()
                             ? root.dest_absolute
                             : (fs::u8path(job_->dest_dir_absolute) /
                                fs::u8path(root.name))
                                   .u8string();
    bool exists = false;
    bool is_dir = false;
    Status failure = Status::Ok;
    if (!ProbePath(root.dest_absolute, &exists, &is_dir, &failure)) {
      root.blocked = true;
      root.blocked_is_failure = true;
      item.failure_code = CodeName(CodeForStatus(failure));
      item.failure_message = "cannot inspect the destination";
    } else if (exists) {
      // 目录源落进一个已存在的目录 = 合并，不是冲突。若把它当成"目标已存在"整组拒绝，
      // 用户最常见的场景（上次复制了一半、这次接着拷）就会被一条 FILE_EXISTS 全挡掉，
      // 而"逐条冲突"本来就是为了让剩下的条目继续。
      const bool merge_directory = item.is_dir && is_dir;
      if (merge_directory) {
        // 保持现有目标目录，不重命名、不阻断。
      } else {
        switch (job_->conflict) {
          case protocol::FileConflictPolicy::Fail:
            root.blocked = true;
            root.blocked_is_failure = true;
            item.failure_code = CodeName(protocol::ErrorCode::FileExists);
            item.failure_message = "destination already exists";
            break;
          case protocol::FileConflictPolicy::Skip:
            root.blocked = true;
            break;
          case protocol::FileConflictPolicy::Overwrite:
            if (item.is_dir) {
              std::error_code remove_error;
              fs::remove(fs::u8path(root.dest_absolute), remove_error);
              if (remove_error) {
                root.blocked = true;
                root.blocked_is_failure = true;
                item.failure_code = CodeName(protocol::ErrorCode::FileIoError);
                item.failure_message = remove_error.message();
              }
            } else if (is_dir) {
              root.blocked = true;
              root.blocked_is_failure = true;
              item.failure_code = CodeName(protocol::ErrorCode::FileExists);
              item.failure_message = "a directory exists where a file should go";
            }
            break;
          case protocol::FileConflictPolicy::Rename:
            root.dest_absolute = UniqueDest(root.dest_absolute, item.is_dir);
            break;
        }
      }
    }
  }
  if (root.blocked) {
    if (root.blocked_is_failure && !item.failure_code.empty()) {
      job_->failures.push_back(
          protocol::FileOpFailure{item.relative, item.failure_code, item.failure_message});
      ++job_->failed;
    }
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  const std::string suffix = ResolveDestSuffix(item.dest_suffix);
  if (SuffixSkipped(suffix)) {
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  // 空后缀时不能拿 `path / path()` 拼：那会得到一个带尾分隔符的路径，而 fopen/
  // create_directory 对 `...\a.txt\` 一律失败（实测：整批复制全部记成 cannot create）。
  const std::string dest =
      suffix.empty() ? root.dest_absolute
                     : (fs::u8path(root.dest_absolute) / fs::u8path(suffix)).u8string();
  job_->current_relative = item.relative;
  job_->current_dest = dest;
  if (!item.failure_code.empty()) {
    job_->failures.push_back(
        protocol::FileOpFailure{item.relative, item.failure_code, item.failure_message});
    ++job_->failed;
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  bool exists = false;
  bool dest_is_dir = false;
  Status failure = Status::Ok;
  if (!ProbePath(dest, &exists, &dest_is_dir, &failure)) {
    job_->failures.push_back(protocol::FileOpFailure{
        item.relative, CodeName(CodeForStatus(failure)), "cannot inspect the destination"});
    ++job_->failed;
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  if (item.is_dir) {
    if (exists) {
      if (!dest_is_dir) {
        if (job_->conflict == protocol::FileConflictPolicy::Skip) {
          job_->skip_prefixes.push_back(suffix);
          ++job_->entries_done;
          ++job_->index;
          return;
        }
        if (job_->conflict == protocol::FileConflictPolicy::Overwrite) {
          std::error_code remove_error;
          fs::remove(fs::u8path(dest), remove_error);
          if (remove_error) {
            job_->failures.push_back(protocol::FileOpFailure{
                item.relative, CodeName(protocol::ErrorCode::FileIoError),
                remove_error.message()});
            ++job_->failed;
            job_->skip_prefixes.push_back(suffix);
            ++job_->entries_done;
            ++job_->index;
            return;
          }
        } else if (job_->conflict == protocol::FileConflictPolicy::Rename) {
          const std::string renamed = UniqueDest(dest, true);
          job_->remaps.emplace_back(
              suffix, renamed.substr(root.dest_absolute.size() + 1));
          job_->current_dest = renamed;
        } else {
          job_->failures.push_back(protocol::FileOpFailure{
              item.relative, CodeName(protocol::ErrorCode::FileExists),
              "a file exists where a directory should go"});
          ++job_->failed;
          job_->skip_prefixes.push_back(suffix);
          ++job_->entries_done;
          ++job_->index;
          return;
        }
      }
    }
    const std::string created = job_->current_dest;
    std::error_code error;
    fs::create_directories(fs::u8path(created), error);
    if (error) {
      job_->failures.push_back(protocol::FileOpFailure{
          item.relative, CodeName(CodeForStatus(platform::StatusFromErrorCode(error))),
          error.message()});
      ++job_->failed;
      job_->skip_prefixes.push_back(suffix);
    }
    ++job_->entries_done;
    ++job_->index;
    return;
  }

  // 文件：先开源，再按冲突策略开目标。
  std::FILE* input = nullptr;
  std::uint64_t size = 0;
  const Status opened = platform::OpenFile(item.source_absolute,
                                           platform::FileOpenMode::Read, &input, &size);
  if (!IsOk(opened)) {
    job_->failures.push_back(protocol::FileOpFailure{
        item.relative, CodeName(CodeForStatus(opened)), std::string(StatusName(opened))});
    ++job_->failed;
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  if (exists) {
    if (dest_is_dir) {
      std::fclose(input);
      job_->failures.push_back(protocol::FileOpFailure{
          item.relative, CodeName(protocol::ErrorCode::FileExists),
          "a directory exists where a file should go"});
      ++job_->failed;
      ++job_->entries_done;
      ++job_->index;
      return;
    }
    if (job_->conflict == protocol::FileConflictPolicy::Fail) {
      std::fclose(input);
      job_->failures.push_back(protocol::FileOpFailure{
          item.relative, CodeName(protocol::ErrorCode::FileExists),
          "destination already exists"});
      ++job_->failed;
      ++job_->entries_done;
      ++job_->index;
      return;
    }
    if (job_->conflict == protocol::FileConflictPolicy::Skip) {
      std::fclose(input);
      ++job_->entries_done;
      ++job_->index;
      return;
    }
    if (job_->conflict == protocol::FileConflictPolicy::Rename) {
      job_->current_dest = UniqueDest(job_->current_dest, false);
    }
  }
  const bool overwrite = job_->conflict == protocol::FileConflictPolicy::Overwrite;
  std::FILE* output = OpenTarget(job_->current_dest, overwrite);
  // Rename 策略下唯一名也可能在两次调用之间被抢走：换下一个候选名重试，不覆盖。
  if (output == nullptr && job_->conflict == protocol::FileConflictPolicy::Rename) {
    for (int attempt = 0; attempt < 16 && output == nullptr; ++attempt) {
      job_->current_dest = UniqueDest(job_->current_dest, false);
      output = OpenTarget(job_->current_dest, false);
    }
  }
  if (output == nullptr) {
    std::fclose(input);
    job_->failures.push_back(protocol::FileOpFailure{
        item.relative, CodeName(protocol::ErrorCode::FileIoError),
        "cannot create the destination file"});
    ++job_->failed;
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  job_->input = input;
  job_->output = output;
  job_->current_file_bytes = 0;
}

bool FileManager::PumpCurrentFile(std::uint64_t max_bytes) {
  if (job_ == nullptr || job_->input == nullptr || job_->output == nullptr) {
    return false;
  }
  std::vector<char> buffer(kCopyChunkBytes);
  std::uint64_t copied = 0;
  while (copied < max_bytes) {
    const std::size_t want = static_cast<std::size_t>(
        std::min<std::uint64_t>(buffer.size(), max_bytes - copied));
    const std::size_t read = std::fread(buffer.data(), 1, want, job_->input);
    if (read > 0) {
      if (std::fwrite(buffer.data(), 1, read, job_->output) != read) {
        const protocol::ErrorCode code = errno == ENOSPC ? protocol::ErrorCode::FileDiskFull
                                                         : protocol::ErrorCode::FileIoError;
        FinishCurrentItem(false, CodeName(code), "write failed");
        return false;
      }
      copied += read;
      job_->current_file_bytes += read;
    }
    if (read < want) {
      if (std::ferror(job_->input) != 0) {
        FinishCurrentItem(false, CodeName(protocol::ErrorCode::FileIoError), "read failed");
        return false;
      }
      FinishCurrentItem(true, "", "");
      return false;
    }
  }
  return true;
}

void FileManager::FinishCurrentItem(bool success, const std::string& error_code,
                                    const std::string& detail) {
  if (job_ == nullptr) {
    return;
  }
  if (job_->input != nullptr) {
    std::fclose(job_->input);
    job_->input = nullptr;
  }
  if (job_->output != nullptr) {
    std::fclose(job_->output);
    job_->output = nullptr;
  }
  if (success) {
    job_->bytes_done += job_->current_file_bytes;
  } else {
    std::error_code ignored;
    if (!job_->current_dest.empty()) {
      fs::remove(fs::u8path(job_->current_dest), ignored);
    }
    job_->failures.push_back(
        protocol::FileOpFailure{job_->current_relative, error_code, detail});
    ++job_->failed;
  }
  job_->current_file_bytes = 0;
  ++job_->entries_done;
  ++job_->index;
}

void FileManager::EmitProgress(std::uint64_t now_ms, bool force,
                               const ProgressSink& on_progress) {
  if (job_ == nullptr || !on_progress) {
    return;
  }
  if (!force && now_ms < job_->last_progress_ms + kCopyProgressIntervalMs) {
    return;
  }
  job_->last_progress_ms = now_ms;
  protocol::FileCopyProgress progress{};
  progress.copy_id = job_->id;
  progress.entries_done = job_->entries_done;
  progress.entries_total = static_cast<std::uint32_t>(job_->items.size());
  progress.bytes_done = job_->bytes_done + job_->current_file_bytes;
  progress.bytes_total = job_->bytes_total;
  progress.current = job_->current_relative;
  progress.failed = job_->failed;
  on_progress(progress);
}

void FileManager::FinishJob(const DoneSink& on_done, bool ok, bool partial) {
  if (job_ == nullptr) {
    return;
  }
  protocol::FileCopyDone done{};
  done.copy_id = job_->id;
  done.ok = ok && job_->failures.empty();
  done.partial = partial || (!job_->failures.empty() && job_->entries_done > job_->failures.size());
  done.entries_done = job_->entries_done;
  done.entries_total = static_cast<std::uint32_t>(job_->items.size());
  done.bytes_done = job_->bytes_done;
  done.bytes_total = job_->bytes_total;
  done.failures = job_->failures;
  job_.reset();
  if (on_done) {
    on_done(done);
  }
}

void FileManager::PumpCopy(std::uint64_t now_ms, std::uint64_t budget_us,
                           const ProgressSink& on_progress, const DoneSink& on_done) {
  if (job_ == nullptr) {
    return;
  }
  const auto started = std::chrono::steady_clock::now();
  const auto deadline = started + std::chrono::microseconds(budget_us == 0 ? 1 : budget_us);
  std::uint64_t bytes_this_pump = 0;
  for (;;) {
    if (job_->index >= job_->items.size() && job_->input == nullptr) {
      EmitProgress(now_ms, true, on_progress);
      FinishJob(on_done, job_->failures.empty(), !job_->failures.empty());
      return;
    }
    if (job_->input == nullptr) {
      StartItem(now_ms);
      // 刚处理掉的可能是目录/跳过/失败；逐条目完成必须让客户端看见（合同 §2.6）。
      if (job_ != nullptr && job_->input == nullptr) {
        EmitProgress(now_ms, true, on_progress);
      }
    } else {
      const std::uint64_t remaining =
          bytes_this_pump >= kCopyPumpBytes ? 0 : kCopyPumpBytes - bytes_this_pump;
      const std::uint64_t before = job_->current_file_bytes;
      PumpCurrentFile(remaining);
      if (job_ != nullptr) {
        bytes_this_pump += job_->current_file_bytes - before;
        if (job_->input == nullptr) {
          EmitProgress(now_ms, true, on_progress);
        }
      }
    }
    if (job_ == nullptr) {
      return;
    }
    if (bytes_this_pump >= kCopyPumpBytes || std::chrono::steady_clock::now() >= deadline) {
      EmitProgress(now_ms, false, on_progress);
      return;
    }
  }
}

void FileManager::CancelCopy(const ProgressSink& on_progress, const DoneSink& on_done,
                             std::uint64_t now_ms) {
  if (job_ == nullptr) {
    return;
  }
  if (job_->input != nullptr) {
    std::fclose(job_->input);
    job_->input = nullptr;
  }
  if (job_->output != nullptr) {
    std::fclose(job_->output);
    job_->output = nullptr;
  }
  if (!job_->current_dest.empty()) {
    std::error_code ignored;
    fs::remove(fs::u8path(job_->current_dest), ignored);
  }
  job_->failures.push_back(protocol::FileOpFailure{
      job_->current_relative, CodeName(protocol::ErrorCode::FileIoError),
      "copy cancelled"});
  ++job_->failed;
  EmitProgress(now_ms, true, on_progress);
  FinishJob(on_done, false, true);
}

}  // namespace session
}  // namespace nycdesk
