// 单测共用的小工具：临时目录与原始文件写入。
//
// 为什么不用系统 TEMP：本仓库的命令执行环境对 %TEMP% 的写入策略不一致
// （同一二进制在 ctest 与手工 shell 下行为不同），测试不该依赖宿主临时目录的权限。
// ctest 的 cwd 是构建目录，天然可写，所以统一在 cwd 下建独立子目录。
//
// 本头只被测试使用，不进入产品构建。

#ifndef NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_
#define NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX  // MinGW 的 c++config.h 已预定义；MSVC 需要显式关掉 min/max 宏
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nycdesk {
namespace test {

// 这项目录项**本身**是不是链接（不是它指向的东西）。
// 为什么不能用 fs::symlink_status().is_symlink() 当判据：MinGW 的 libstdc++ 在 Windows 上
// 恒报 false（产品侧 file_manager.cpp 里已经记过同一条事实），于是「链接被当成普通文件搬走」
// 这类缺陷在 MinGW 车道永远看不见 —— 检查器先瞎了。Windows 侧问 reparse 位（本夹具只用
// 本机磁盘上的 scratch 目录，不涉及云占位文件那条 tag 例外），POSIX 侧问 lstat。
inline bool IsLinkEntry(const std::filesystem::path& path) {
#if defined(_WIN32)
  const DWORD attributes = ::GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  std::error_code error;
  return std::filesystem::is_symlink(std::filesystem::symlink_status(path, error)) && !error;
#endif
}

// 删除一棵测试目录树，**不跟随链接**：链接只删链接本身。
// 为什么不用 fs::remove_all：MinGW 的 remove_all 会顺着目录链接删掉目标内容（S-04 实测），
// 夹具自己建过 junction 时会把根外的东西一起删掉，还会留下删不掉的链接让下一次
// MakeScratchDirectory 撞上「已存在」。
inline void RemoveScratchDirectory(const std::filesystem::path& directory) {
  if (directory.empty()) {
    return;
  }
  std::error_code error;
  if (IsLinkEntry(directory)) {
    std::filesystem::remove(directory, error);
    return;
  }
  std::filesystem::directory_iterator iterator(directory, error);
  if (!error) {
    const std::filesystem::directory_iterator end;
    for (; iterator != end; iterator.increment(error)) {
      if (error) {
        break;
      }
      RemoveScratchDirectory(iterator->path());
    }
  }
  error.clear();
  std::filesystem::remove(directory, error);
}

// 删除并重建 cwd 下名为 name 的子目录。
inline std::filesystem::path MakeScratchDirectory(const std::string& name) {
  std::error_code error;
  const std::filesystem::path cwd = std::filesystem::current_path(error);
  if (error) {
    return {};
  }
  const std::filesystem::path directory = cwd / name;
  RemoveScratchDirectory(directory);
  std::filesystem::create_directories(directory, error);
  if (error) {
    return {};
  }
  return directory;
}

// 一棵测试用的临时目录：构造时建、析构时删（用例失败或异常退出也会清）。
//
// 为什么带 ok：建目录失败不该让用例带着一个空路径往下跑 —— 那时每条断言都在验空气，
// 而验空气的用例永远绿。放这里而不是各用例文件：file_browse / file_manager 两份 Fixture
// 的这段（非拷贝构造、析构删目录、utf8()）原本逐字相同。
struct ScratchDirectory {
  explicit ScratchDirectory(std::string_view tag) : root(MakeScratchDirectory(std::string(tag))) {
    ok = !root.empty();
  }
  ~ScratchDirectory() { RemoveScratchDirectory(root); }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;

  std::filesystem::path root;
  bool ok{false};

  std::string utf8() const { return root.u8string(); }
};

// 写原始字节（测试坏文件时用；产品路径只走 secure_file 的原子写）。
inline bool WriteRawFile(const std::filesystem::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  output.flush();
  return static_cast<bool>(output);
}

// 在一棵 scratch 根下造夹具树：先建目录，再按「相对路径 → 内容」写文件。
//
// 为什么集中在这里：file_browse 与 file_manager 的 Fixture 原本各抄一遍同一串
// WriteRawFile / create_directories，dup 门禁把它们算成重复块；目录先建、文件后写
// 也保证「写在子目录里的文件」不会因调用方漏建目录而静默失败。
inline bool PopulateFixtureTree(
    const std::filesystem::path& root,
    const std::vector<std::pair<std::string, std::string>>& files,
    const std::vector<std::string>& directories = {}) {
  std::error_code ignored;
  for (const std::string& directory : directories) {
    std::filesystem::create_directories(root / directory, ignored);
  }
  bool ok = true;
  for (const auto& file : files) {
    ok = ok && WriteRawFile(root / file.first, file.second);
  }
  return ok;
}

// 读一个原始文件（坏文件/二进制夹具的断言用）。
inline std::string ReadRawFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

// 文件/目录是否存在（不抛异常；判效果不判错误码的用例都用它）。
inline bool PathExists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(path, error) && !error;
}

// 建一个指向目录的符号链接。
//
// 为什么不直接用 fs::create_directory_symlink：MinGW 的 libstdc++（16 这一代）里它一律返回
// ENOSYS，而 Windows 自己完全支持。夹具走 CreateSymbolicLinkW；被测代码读的仍是
// std::filesystem 的解析路径 —— 验的是**边界**，不是链接怎么建的。
inline bool CreateDirectoryLink(const std::filesystem::path& link,
                                const std::filesystem::path& target) {
#if defined(_WIN32)
  const DWORD flags = SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2 /*ALLOW_UNPRIVILEGED_CREATE*/;
  return ::CreateSymbolicLinkW(link.c_str(), target.c_str(), flags) != 0;
#else
  std::error_code error;
  std::filesystem::create_directory_symlink(target, link, error);
  return !error;
#endif
}

// 建一个指向**文件**的符号链接。与 CreateDirectoryLink 同一条理由：MinGW 的
// std::filesystem 在 Windows 上建链接不可靠，而这里要验的是「解析后是否越界」，不是链接怎么建。
inline bool CreateFileLink(const std::filesystem::path& link,
                           const std::filesystem::path& target) {
#if defined(_WIN32)
  // 0x2 = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE：只在「开发者模式」或管理员下生效。
  const DWORD flags = 0x2;
  return ::CreateSymbolicLinkW(link.c_str(), target.c_str(), flags) != 0;
#else
  std::error_code error;
  std::filesystem::create_symlink(target, link, error);
  return !error;
#endif
}

// 建一个目录 junction（Windows）/ 目录符号链接（POSIX）。
// 为什么单列：junction 不需要开发者模式或管理员权限，而且 MinGW 的 fs::symlink_status
// 对 junction 与符号链接一样恒报目标类型；S-04 的删除/跨卷移动缺陷必须用真实目录链接验。
inline bool CreateDirectoryJunction(const std::filesystem::path& link,
                                    const std::filesystem::path& target) {
#if defined(_WIN32)
  const std::wstring command =
      L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul 2>nul";
  return ::_wsystem(command.c_str()) == 0;
#else
  std::error_code error;
  std::filesystem::create_directory_symlink(target, link, error);
  return !error;
#endif
}

// 目录下的直接子项数量（断言「没有 .tmp/.lock 残留」）。
inline std::size_t CountEntries(const std::filesystem::path& directory) {
  std::error_code error;
  std::size_t count = 0;
  for (std::filesystem::directory_iterator iterator(directory, error);
       !error && iterator != std::filesystem::directory_iterator(); iterator.increment(error)) {
    ++count;
  }
  return count;
}

// 一次性临时文件：建目录 + 写入内容，析构时整棵树删掉。
//
// 抽出来的理由不是"省两行"，而是这段样板每抄一次就有一份自己的清理路径：
// 失败路径上忘了 RemoveScratchDirectory，就会在构建目录里留垃圾（本机 C: 曾经只剩
// 8 GB）。RAII 之后「清理」只有一处，新用例也没有机会抄错。
class ScratchFile {
 public:
  ScratchFile(const std::string& tag, const std::string& name, const std::string& content)
      : directory_(MakeScratchDirectory(tag)), content_(content) {
    if (!directory_.empty()) {
      path_ = directory_ / std::filesystem::u8path(name);
      ok_ = WriteRawFile(path_, content);
    }
  }
  ~ScratchFile() { RemoveScratchDirectory(directory_); }
  ScratchFile(const ScratchFile&) = delete;
  ScratchFile& operator=(const ScratchFile&) = delete;

  bool ok() const { return ok_; }
  const std::filesystem::path& path() const { return path_; }
  const std::string& content() const { return content_; }

 private:
  std::filesystem::path directory_;
  std::filesystem::path path_;
  std::string content_;
  bool ok_{false};
};

// 临时改文件权限并在析构时恢复成 owner_all。
//
// 为什么要 RAII：Windows 上带只读属性的文件**删不掉**，`remove_all` 会静默失败，
// 残留就留在构建目录里（CREW 2026-11-26「测试不许在用户机器上留持久状态」）；
// POSIX 上 000 权限的文件在 `remove_all` 里也可能先删目录项失败。恢复动作必须在
// 失败路径上也执行，所以放在析构里。
class ScopedPermissions {
 public:
  ScopedPermissions(const std::filesystem::path& path, std::filesystem::perms perms)
      : path_(path) {
    ok_ = Apply(perms);
  }
  ~ScopedPermissions() { (void)Apply(std::filesystem::perms::owner_all); }
  ScopedPermissions(const ScopedPermissions&) = delete;
  ScopedPermissions& operator=(const ScopedPermissions&) = delete;

  bool ok() const { return ok_; }

 private:
  bool Apply(std::filesystem::perms perms) {
    std::error_code error;
    std::filesystem::permissions(path_, perms, std::filesystem::perm_options::replace, error);
    return !error;
  }

  std::filesystem::path path_;
  bool ok_{false};
};

#if defined(_WIN32)
// 用「独占打开」（share = 0）占住文件，制造「被别的进程占用」这个真实状态：
// 期间任何别的打开（含属性查询、改名、删除）都会被内核拒绝。
// POSIX 没有强制锁，构造不出等价状态，所以这份夹具只在 Windows 上存在。
class ExclusiveFileLock {
 public:
  explicit ExclusiveFileLock(const std::filesystem::path& path)
      : handle_(::CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0,
                              nullptr)) {
    if (handle_ == INVALID_HANDLE_VALUE) {
      handle_ = nullptr;
    }
  }
  ~ExclusiveFileLock() {
    if (handle_ != nullptr) {
      ::CloseHandle(static_cast<HANDLE>(handle_));
    }
  }
  ExclusiveFileLock(const ExclusiveFileLock&) = delete;
  ExclusiveFileLock& operator=(const ExclusiveFileLock&) = delete;

  bool ok() const { return handle_ != nullptr; }

 private:
  void* handle_{nullptr};
};
#endif

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_
