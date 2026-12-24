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
// 递归深度上限：正常目录树远达不到，只用来把恶意构造的深树/成环挡在栈溢出之前。
constexpr std::size_t kMaxTreeDepth = 128;
// 与 EnumerateTree 同一条上限：删除前计数也不能被一棵几十万条目的树拖住会话线程。
constexpr std::size_t kMaxTreeEntries = 200000;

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
// 统一问 platform::FinalPathOfExisting，NotFound 只对应"确实没有"，符号链接按目标类型报
// （与 file_list 同一条口径）。不能再用 fs::symlink_status + is_symlink：MinGW 的
// libstdc++ 对 Windows 链接恒报目标类型且 is_symlink=false，两条工具链会得到不同答案。
bool ProbePath(const std::string& path, bool* exists, bool* is_dir, bool* is_reparse,
               Status* failure) {
  *exists = false;
  *is_dir = false;
  *is_reparse = false;
  platform::FinalPath final;
  const Status status = platform::FinalPathOfExisting(path, &final);
  if (!IsOk(status)) {
    if (status == Status::NotFound) {
      // 悬空链接：跟随失败报 NotFound，但目录项本身存在且是链接。目标侧 Overwrite
      // 必须看见它，否则 fopen("wb") 会顺着悬空链接在根外创建目标文件。
      platform::EntryInfo entry{};
      const Status entry_status = platform::QueryEntryInfo(path, &entry);
      if (!IsOk(entry_status)) {
        *failure = entry_status;
        return false;
      }
      if (entry.exists) {
        *exists = true;
        *is_reparse = entry.is_reparse;
        *is_dir = entry.is_dir && !entry.is_reparse;
      }
      return true;
    }
    *failure = status;
    return false;
  }
  *exists = true;
  *is_dir = final.is_dir;
  *is_reparse = final.is_reparse;
  return true;
}

bool CountTree(const std::string& absolute, std::uint64_t* entries, std::uint64_t* bytes,
               std::size_t depth, std::string* detail) {
  if (depth > kMaxTreeDepth) {
    *detail = "directory tree is too deep (max " + std::to_string(kMaxTreeDepth) + ")";
    return false;
  }
  platform::FinalPath final;
  const Status resolved = platform::FinalPathOfExisting(absolute, &final);
  if (!IsOk(resolved)) {
    if (resolved == Status::NotFound) {
      // 悬空链接或并发消失：不跟随，按一个叶子计入；删除阶段会再试一次。
      ++*entries;
      return true;
    }
    *detail = std::string("cannot inspect entry: ") + StatusName(resolved);
    return false;
  }
  ++*entries;
  if (*entries > kMaxTreeEntries) {
    *detail = "directory tree has too many entries (max " + std::to_string(kMaxTreeEntries) + ")";
    return false;
  }
  // 链接只算一个条目、绝不进目标：目录链接跟进去会读到根外甚至成环，文件链接跟进去
  // 会把目标大小算进来。判链接只看 FinalPath.is_reparse —— MinGW 的 symlink_status
  // 对目录链接报的是普通目录（实测），靠 is_symlink 在那边永远是 false。
  if (final.is_reparse || !final.is_dir) {
    if (!final.is_reparse && final.is_regular) {
      std::error_code error;
      const std::uintmax_t size = fs::file_size(fs::u8path(absolute), error);
      if (!error) {
        *bytes += static_cast<std::uint64_t>(size);
      }
    }
    return true;
  }
  std::error_code error;
  fs::directory_iterator iterator(fs::u8path(absolute), error);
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
    if (!CountTree(iterator->path().u8string(), entries, bytes, depth + 1, detail)) {
      return false;
    }
  }
  return true;
}

// 删除一个目录项，**绝不跟随链接**：链接只删链接本身。为什么不用 fs::remove_all：
// MinGW（libstdc++ 16）的 remove_all 会顺着目录链接把目标里的文件一起删掉（实测：
// 删一个指向目录的 junction 会删光目标内容），MSVC 只删链接本身。同一个操作在两条
// 工具链上一个安全一个毁数据，只能按 FinalPath.is_reparse 自己递归。
Status RemoveTree(const std::string& absolute, std::uintmax_t* removed, std::size_t depth,
                  std::string* detail) {
  if (depth > kMaxTreeDepth) {
    *detail = "directory tree is too deep (max " + std::to_string(kMaxTreeDepth) + ")";
    return Status::IoError;
  }
  platform::FinalPath final;
  const Status resolved = platform::FinalPathOfExisting(absolute, &final);
  if (!IsOk(resolved)) {
    if (resolved == Status::NotFound) {
      // 悬空链接与"已经消失"在这里分不开；交给 remove 试一次：删得掉就是悬空链接，
      // 删不掉按 NotFound 如实报。
      std::error_code error;
      if (fs::remove(fs::u8path(absolute), error)) {
        ++*removed;
        return Status::Ok;
      }
      if (!error) {
        return Status::NotFound;
      }
      *detail = error.message();
      const Status status = platform::StatusFromErrorCode(error);
      return status == Status::Ok ? Status::IoError : status;
    }
    *detail = std::string("cannot inspect entry: ") + StatusName(resolved);
    return resolved;
  }
  if (!final.is_reparse && final.is_dir) {
    std::error_code error;
    fs::directory_iterator iterator(fs::u8path(absolute), error);
    if (error) {
      *detail = std::string("cannot read directory: ") + error.message();
      const Status status = platform::StatusFromErrorCode(error);
      return status == Status::Ok ? Status::IoError : status;
    }
    const fs::directory_iterator end;
    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        *detail = std::string("cannot read directory entry: ") + error.message();
        const Status status = platform::StatusFromErrorCode(error);
        return status == Status::Ok ? Status::IoError : status;
      }
      const Status child = RemoveTree(iterator->path().u8string(), removed, depth + 1, detail);
      if (!IsOk(child)) {
        return child;
      }
    }
  }
  std::error_code error;
  if (!fs::remove(fs::u8path(absolute), error)) {
    if (!error) {
      return Status::NotFound;
    }
    *detail = error.message();
    const Status status = platform::StatusFromErrorCode(error);
    return status == Status::Ok ? Status::IoError : status;
  }
  ++*removed;
  return Status::Ok;
}

// 以"不覆盖"打开目标。先按目录项本身判存在：Windows CRT 的 "x" 只按跟随后的目标
// 判独占，悬空链接会被它当成"不存在"并顺着链接在根外建出文件（实测），所以不能只靠
// O_EXCL。MSVC /W4 /WX 把 fopen 判成 C4996 错误；这里按平台走 fopen_s，而不是给整个
// 目标加 _CRT_SECURE_NO_WARNINGS（那会顺带放过别的弃用检查）。
std::FILE* OpenTargetExclusive(const std::string& path, int* error_out) {
  platform::EntryInfo entry{};
  const Status probed = platform::QueryEntryInfo(path, &entry);
  if (!IsOk(probed)) {
    if (error_out != nullptr) {
      *error_out = EIO;
    }
    return nullptr;
  }
  if (entry.exists) {
    if (error_out != nullptr) {
      *error_out = EEXIST;
    }
    return nullptr;
  }
#if defined(_MSC_VER)
  std::FILE* file = nullptr;
  const errno_t error = fopen_s(&file, path.c_str(), "wbx");
  if (error_out != nullptr) {
    *error_out = static_cast<int>(error);
  }
  return error == 0 ? file : nullptr;
#else
  errno = 0;
  std::FILE* file = std::fopen(path.c_str(), "wbx");
  if (error_out != nullptr) {
    *error_out = file != nullptr ? 0 : errno;
  }
  return file;
#endif
}

// Overwrite 策略下的目标打开：绝不跟随目标侧已存在的链接。先按目录项本身判存在
// （OpenTargetExclusive），存在时只删目录项本身（fs::remove 删链接不删目标），再重试。
// 这样普通文件、符号链接、悬空链接走同一条不跟随的路。
std::FILE* OpenOverwriteTarget(const std::string& path) {
  for (int attempt = 0; attempt < 4; ++attempt) {
    int error = 0;
    std::FILE* file = OpenTargetExclusive(path, &error);
    if (file != nullptr) {
      return file;
    }
    if (error != EEXIST) {
      return nullptr;
    }
    platform::EntryInfo entry{};
    if (!IsOk(platform::QueryEntryInfo(path, &entry))) {
      return nullptr;
    }
    if (!entry.exists) {
      continue;
    }
    if (entry.is_dir && !entry.is_reparse) {
      return nullptr;  // 真目录不删：文件覆盖不该删掉一个目录
    }
    std::error_code remove_error;
    fs::remove(fs::u8path(path), remove_error);
    if (remove_error) {
      return nullptr;
    }
  }
  return nullptr;
}

// 复制一整个条目（移动跨卷的退化路径用）。目标已存在即失败，绝不覆盖。
// 边界与 EnumerateTree 同一套：逐项 FinalPathOfExisting + is_reparse 判链接，
// BrowsePathWithin(root_final, ...) 判根内；目录链接一律拒绝，文件链接按目标内容复制。
Status CopyTreeSync(const std::string& from, const std::string& to, const std::string& root_final,
                    std::size_t depth, std::string* detail) {
  if (depth > kMaxTreeDepth) {
    *detail = "source tree is too deep (max " + std::to_string(kMaxTreeDepth) + ")";
    return Status::IoError;
  }
  platform::FinalPath final;
  const Status resolved = platform::FinalPathOfExisting(from, &final);
  if (!IsOk(resolved)) {
    *detail = std::string("cannot inspect source: ") + StatusName(resolved);
    return resolved;
  }
  if (!BrowsePathWithin(root_final, final.path)) {
    *detail = "symlink target is outside the browse root";
    return Status::AccessDenied;
  }
  if (final.is_reparse && final.is_dir) {
    // 跟进去既可能把根外整棵子树搬走，也可能撞上指向祖先的环；MinGW 的 symlink_status
    // 会把目录链接报成普通目录，只能看 FinalPath.is_reparse。
    *detail = "symlinks to directories are not copied";
    return Status::AccessDenied;
  }
  if (final.is_dir) {
    std::error_code error;
    if (!fs::create_directory(fs::u8path(to), error) && error) {
      *detail = std::string("cannot create directory: ") + error.message();
      const Status status = platform::StatusFromErrorCode(error);
      return status == Status::Ok ? Status::IoError : status;
    }
    fs::directory_iterator iterator(fs::u8path(from), error);
    if (error) {
      *detail = std::string("cannot read source directory: ") + error.message();
      const Status status = platform::StatusFromErrorCode(error);
      return status == Status::Ok ? Status::IoError : status;
    }
    const fs::directory_iterator end;
    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        *detail = std::string("cannot read source directory: ") + error.message();
        const Status status = platform::StatusFromErrorCode(error);
        return status == Status::Ok ? Status::IoError : status;
      }
      const std::string name = iterator->path().filename().u8string();
      const Status child = CopyTreeSync(iterator->path().u8string(),
                                        (fs::u8path(to) / fs::u8path(name)).u8string(),
                                        root_final, depth + 1, detail);
      if (!IsOk(child)) {
        return child;
      }
    }
    return Status::Ok;
  }
  if (!final.is_regular) {
    *detail = "not a regular file or directory";
    return Status::AccessDenied;
  }
  std::FILE* input = nullptr;
  std::uint64_t size = 0;
  const Status opened = platform::OpenFile(from, platform::FileOpenMode::Read, &input, &size);
  if (!IsOk(opened)) {
    *detail = std::string("cannot open source: ") + StatusName(opened);
    return opened;
  }
  std::FILE* output = OpenTargetExclusive(to, nullptr);
  if (output == nullptr) {
    std::fclose(input);
    *detail = "cannot create destination (already exists or access denied)";
    return Status::IoError;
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
    return Status::IoError;
  }
  return Status::Ok;
}

std::string JoinRelative(const std::string& parent, const std::string& name) {
  return parent.empty() ? name : parent + "/" + name;
}

}  // namespace

FileManager::FileManager(std::string root, bool enabled)
    : root_(std::move(root)), enabled_(enabled) {}

FileManager::~FileManager() {
  // 宿主在 peer_bye / 通道关闭等出口会直接 return，不一定走到 CancelCopy；析构时
  // 兜底关掉在途文件并删半成品，否则对端断开会在磁盘上留下截断的目标文件。
  (void)CloseInFlightFile();
  job_.reset();
}

bool FileManager::CloseInFlightFile() {
  if (job_ == nullptr) {
    return false;
  }
  const bool in_flight = job_->input != nullptr || job_->output != nullptr;
  if (job_->input != nullptr) {
    std::fclose(job_->input);
    job_->input = nullptr;
  }
  if (job_->output != nullptr) {
    std::fclose(job_->output);
    job_->output = nullptr;
  }
  if (in_flight && !job_->current_dest.empty()) {
    std::error_code ignored;
    fs::remove(fs::u8path(job_->current_dest), ignored);
  }
  return in_flight;
}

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
  bool is_reparse = false;
  Status probe_status = Status::Ok;
  if (!ProbePath(target.absolute, &exists, &is_dir, &is_reparse, &probe_status)) {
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
  if (!CountTree(target.absolute, &entries, &bytes, 0, &detail)) {
    SetFailure(protocol::ErrorCode::FileIoError, detail, &response->error_code,
               &response->message);
    return;
  }
  std::uintmax_t removed = 0;
  const Status removed_status = RemoveTree(target.absolute, &removed, 0, &detail);
  if (!IsOk(removed_status)) {
    SetFailure(CodeForStatus(removed_status), std::string("cannot delete: ") + detail,
               &response->error_code, &response->message);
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

namespace detail {

bool FlushAndCloseOutput(std::FILE* output, int* error_number) {
  if (output == nullptr) {
    if (error_number != nullptr) {
      *error_number = 0;
    }
    return true;
  }
  errno = 0;
  const bool flush_failed = std::fflush(output) != 0;
  const int flush_error = errno;
  errno = 0;
  const bool close_failed = std::fclose(output) != 0;
  const int close_error = errno;
  if (error_number != nullptr) {
    *error_number = flush_failed ? flush_error : close_error;
  }
  return !flush_failed && !close_failed;
}

Status MoveTreeAcrossVolumes(const std::string& root, const std::string& from_absolute,
                             const std::string& to_absolute, std::string* detail) {
  platform::FinalPath root_final;
  const Status root_status = platform::FinalPathOfExisting(root, &root_final);
  if (!IsOk(root_status)) {
    *detail = "cannot resolve the browse root";
    return root_status;
  }
  const Status copied = CopyTreeSync(from_absolute, to_absolute, root_final.path, 0, detail);
  if (!IsOk(copied)) {
    return copied;
  }
  std::uintmax_t removed = 0;
  std::string remove_detail;
  const Status removed_status = RemoveTree(from_absolute, &removed, 0, &remove_detail);
  if (!IsOk(removed_status)) {
    *detail = std::string("copied to the destination but could not remove the source: ") +
              remove_detail;
    return removed_status;
  }
  return Status::Ok;
}

}  // namespace detail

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
  bool is_reparse = false;
  Status probe_status = Status::Ok;
  if (!ProbePath(dest.absolute, &exists, &is_dir, &is_reparse, &probe_status)) {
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
    const Status copied = detail::MoveTreeAcrossVolumes(root_, source.absolute, dest.absolute,
                                                        detail);
    if (!IsOk(copied)) {
      *failure_code = CodeForStatus(copied);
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
                                std::size_t depth, std::string* detail) {
  if (depth > kMaxTreeDepth) {
    *detail = "source tree is too deep (max " + std::to_string(kMaxTreeDepth) + ")";
    return false;
  }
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
                       root_final, depth + 1, detail)) {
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
                       static_cast<std::uint32_t>(i), root_final.path, 0, detail)) {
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
    bool reparse = false;
    Status failure = Status::Ok;
    if (!ProbePath(target.u8string(), &exists, &dir, &reparse, &failure)) {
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
  job_->current_dest.clear();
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
    bool is_reparse = false;
    Status failure = Status::Ok;
    if (!ProbePath(root.dest_absolute, &exists, &is_dir, &is_reparse, &failure)) {
      root.blocked = true;
      root.blocked_is_failure = true;
      item.failure_code = CodeName(CodeForStatus(failure));
      item.failure_message = "cannot inspect the destination";
    } else if (exists) {
      // 目录源落进一个已存在的目录 = 合并，不是冲突。若把它当成"目标已存在"整组拒绝，
      // 用户最常见的场景（上次复制了一半、这次接着拷）就会被一条 FILE_EXISTS 全挡掉，
      // 而"逐条冲突"本来就是为了让剩下的条目继续。目标本身是链接时不合并：跟进去会把
      // 文件写进链接指向的目录（可能在根外）。
      const bool merge_directory = item.is_dir && is_dir && !is_reparse;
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
              // 链接（含悬空）只删链接本身；普通文件也删掉再建目录。
              std::error_code remove_error;
              fs::remove(fs::u8path(root.dest_absolute), remove_error);
              if (remove_error) {
                root.blocked = true;
                root.blocked_is_failure = true;
                item.failure_code = CodeName(protocol::ErrorCode::FileIoError);
                item.failure_message = remove_error.message();
              }
            } else if (is_dir) {
              if (is_reparse) {
                // 指向目录的链接：Overwrite 只删链接本身，不跟进去写目标目录。
                std::error_code remove_error;
                fs::remove(fs::u8path(root.dest_absolute), remove_error);
                if (remove_error) {
                  root.blocked = true;
                  root.blocked_is_failure = true;
                  item.failure_code = CodeName(protocol::ErrorCode::FileIoError);
                  item.failure_message = remove_error.message();
                }
              } else {
                root.blocked = true;
                root.blocked_is_failure = true;
                item.failure_code = CodeName(protocol::ErrorCode::FileExists);
                item.failure_message = "a directory exists where a file should go";
              }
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
  bool dest_is_reparse = false;
  Status failure = Status::Ok;
  if (!ProbePath(dest, &exists, &dest_is_dir, &dest_is_reparse, &failure)) {
    job_->failures.push_back(protocol::FileOpFailure{
        item.relative, CodeName(CodeForStatus(failure)), "cannot inspect the destination"});
    ++job_->failed;
    ++job_->entries_done;
    ++job_->index;
    return;
  }
  if (item.is_dir) {
    // 目标是一个文件或链接（含指向目录的链接）：绝不合并进链接目标。
    if (exists && (!dest_is_dir || dest_is_reparse)) {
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
            dest_is_dir ? "destination already exists"
                        : "a file exists where a directory should go"});
        ++job_->failed;
        job_->skip_prefixes.push_back(suffix);
        ++job_->entries_done;
        ++job_->index;
        return;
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
      if (dest_is_reparse && job_->conflict == protocol::FileConflictPolicy::Overwrite) {
        // 指向目录的链接：Overwrite 只删链接本身，不跟进去写目标目录。
        std::error_code remove_error;
        fs::remove(fs::u8path(job_->current_dest), remove_error);
        if (remove_error) {
          std::fclose(input);
          job_->failures.push_back(protocol::FileOpFailure{
              item.relative, CodeName(protocol::ErrorCode::FileIoError),
              remove_error.message()});
          ++job_->failed;
          ++job_->entries_done;
          ++job_->index;
          return;
        }
      } else {
        std::fclose(input);
        job_->failures.push_back(protocol::FileOpFailure{
            item.relative, CodeName(protocol::ErrorCode::FileExists),
            "a directory exists where a file should go"});
        ++job_->failed;
        ++job_->entries_done;
        ++job_->index;
        return;
      }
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
  std::FILE* output = overwrite ? OpenOverwriteTarget(job_->current_dest)
                                : OpenTargetExclusive(job_->current_dest, nullptr);
  // Rename 策略下唯一名也可能在两次调用之间被抢走：换下一个候选名重试，不覆盖。
  if (output == nullptr && job_->conflict == protocol::FileConflictPolicy::Rename) {
    for (int attempt = 0; attempt < 16 && output == nullptr; ++attempt) {
      job_->current_dest = UniqueDest(job_->current_dest, false);
      output = OpenTargetExclusive(job_->current_dest, nullptr);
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
  if (job_->copy_buffer.size() != kCopyChunkBytes) {
    job_->copy_buffer.resize(kCopyChunkBytes);
  }
  std::vector<char>& buffer = job_->copy_buffer;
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
      // 短读且既非错误也非 EOF：不能当成"文件读完了"记成功，否则目标会被截断。
      if (std::feof(job_->input) == 0) {
        FinishCurrentItem(false, CodeName(protocol::ErrorCode::FileIoError), "short read");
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
  bool ok = success;
  std::string code = error_code;
  std::string message = detail;
  if (job_->input != nullptr) {
    if (std::fclose(job_->input) != 0 && ok) {
      // 输入关闭失败只记录：目标已经写完，读侧收尾失败不该把已落盘的数据判成失败。
      std::fprintf(stderr, "file_manager: input close failed\n");
    }
    job_->input = nullptr;
  }
  if (job_->output != nullptr) {
    // 写缓冲的最终刷盘错误只在 fflush/fclose 露出：不检查就会把截断文件记成成功。
    int close_error = 0;
    const bool closed = detail::FlushAndCloseOutput(job_->output, &close_error);
    job_->output = nullptr;
    if (ok && !closed) {
      ok = false;
      code = CodeName(close_error == ENOSPC ? protocol::ErrorCode::FileDiskFull
                                            : protocol::ErrorCode::FileIoError);
      message = "close failed";
    }
  }
  if (ok) {
    job_->bytes_done += job_->current_file_bytes;
  } else {
    std::error_code ignored;
    if (!job_->current_dest.empty()) {
      fs::remove(fs::u8path(job_->current_dest), ignored);
    }
    job_->failures.push_back(
        protocol::FileOpFailure{job_->current_relative, code, message});
    ++job_->failed;
  }
  job_->current_file_bytes = 0;
  job_->current_dest.clear();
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
      // partial 由 FinishJob 按「有成功也有失败」计算：全失败时不能报 partial。
      FinishJob(on_done, job_->failures.empty(), false);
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
  // 只有真的打开着输入/输出（在途文件）才删目标、记失败：条目之间的 current_dest
  // 可能还指着上一项（成功落盘的文件或刚建好的目录），无条件删会把已完成的数据删掉。
  const bool in_flight = CloseInFlightFile();
  if (in_flight) {
    job_->failures.push_back(protocol::FileOpFailure{
        job_->current_relative, CodeName(protocol::ErrorCode::FileIoError),
        "copy cancelled"});
    ++job_->failed;
  }
  EmitProgress(now_ms, true, on_progress);
  FinishJob(on_done, false, true);
}

}  // namespace session
}  // namespace nycdesk
