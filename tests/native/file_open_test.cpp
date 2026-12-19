// platform::OpenFile / MoveFileNoReplace 的失败分类与「不覆盖」语义。
//
// 为什么单独有这个套件（NYCD-86）：这两个原语是整个仓库里唯一回答「这个名字现在
// 是什么状态」的地方。std::filesystem 答不了这个问题（exists 在两条 STL 上都不报错，
// file_size 分不开权限与共享冲突，数据见 platform/file_ops.hpp 的文件头），所以
// 分类本身必须被钉住——上层（file_transfer / bmp）只负责把原因原样上抛。
//
// 夹具都是真实的目录/文件状态，不用 mock：分类的价值就在于它与内核的真实回答一致。

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/platform/file_ops.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::platform::FileOpenMode;
using nycdesk::platform::MoveFileNoReplace;
using nycdesk::platform::OpenFile;

std::string ReadFileText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string ReadAll(std::FILE* file) {
  std::string out;
  char buffer[256];
  for (;;) {
    const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
    if (got == 0) {
      break;
    }
    out.append(buffer, got);
  }
  return out;
}

}  // namespace

TEST(file_ops_open_missing_file_is_not_found) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("open-missing");
  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  // 只读模式：名字不存在即 NotFound（不创建）。
  CHECK_EQ(OpenFile((directory / "absent.bin").u8string(), FileOpenMode::Read, &file, &size),
           Status::NotFound);
  CHECK(file == nullptr);
  // 读写模式在**父目录也不在**时才是 NotFound（创建失败），与「名字不在、可以创建」分开。
  CHECK_EQ(OpenFile((directory / "no-such-dir" / "absent.bin").u8string(),
                    FileOpenMode::ReadWrite, &file, &size),
           Status::NotFound);
  CHECK(file == nullptr);
  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(file_ops_open_read_write_creates_then_reports_existing_size) {
  const nycdesk::test::ScratchFile scratch("open-resume", "resume.part", "");
  CHECK(scratch.ok());
  const fs::path path = scratch.path();
  const std::string first = "0123456789";

  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::ReadWrite, &file, &size), Status::Ok);
  CHECK_EQ(size, static_cast<std::uint64_t>(0));
  CHECK_EQ(std::fwrite(first.data(), 1, first.size(), file), first.size());
  std::fclose(file);

  // 第二次打开：内容必须在，*size 是已有的字节数，写位置在末尾（续传语义）。
  CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::ReadWrite, &file, &size), Status::Ok);
  CHECK_EQ(size, static_cast<std::uint64_t>(first.size()));
  CHECK_EQ(std::fwrite("abc", 1, 3, file), static_cast<std::size_t>(3));
  std::fclose(file);

  CHECK_EQ(ReadFileText(path), first + "abc");
}

TEST(file_ops_open_read_returns_content_and_size) {
  const nycdesk::test::ScratchFile scratch("open-read", "payload.bin", "hello bmp");
  CHECK(scratch.ok());

  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  CHECK_EQ(OpenFile(scratch.path().u8string(), FileOpenMode::Read, &file, &size), Status::Ok);
  CHECK_EQ(size, static_cast<std::uint64_t>(scratch.content().size()));
  CHECK_EQ(ReadAll(file), scratch.content());
  std::fclose(file);
}

// 只读文件（Windows 只读属性 / POSIX 0444）以读写方式打开必须报 AccessDenied，
// **不是** NotFound，也不是 Ok。这就是「权限错被折叠成不存在」的那条分界。
TEST(file_ops_open_read_write_denied_when_read_only) {
  const nycdesk::test::ScratchFile scratch("open-denied", "locked.part", "keep me");
  CHECK(scratch.ok());
  const fs::path path = scratch.path();

  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  {
    const nycdesk::test::ScopedPermissions locked(path, fs::perms::owner_read);
    CHECK(locked.ok());
    CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::ReadWrite, &file, &size),
             Status::AccessDenied);
    CHECK(file == nullptr);
  }
  // 只读不影响读：同一份内容仍然读得到（证明「打不开」只发生在写方向上）。
  CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::Read, &file, &size), Status::Ok);
  std::fclose(file);
}

// 路径中段是普通文件 → 这个嵌套名字确实不存在（NotFound）。这条与上面一条一起
// 说明分类不是「任何失败都叫同一个」：中间层用文件占位是可诊断的输入错误。
TEST(file_ops_open_path_through_a_file_is_not_found) {
  const nycdesk::test::ScratchFile scratch("open-notdir", "plain.bin", "x");
  CHECK(scratch.ok());

  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  CHECK_EQ(OpenFile((scratch.path() / "child.bin").u8string(), FileOpenMode::Read, &file, &size),
           Status::NotFound);
}

#if defined(_WIN32)
// 被别的进程独占（share = 0）→ Busy，与「没权限」分开：这一档可以重试。
TEST(file_ops_open_locked_file_is_busy) {
  const nycdesk::test::ScratchFile scratch("open-busy", "held.part", "in use");
  CHECK(scratch.ok());
  const fs::path path = scratch.path();

  std::FILE* file = nullptr;
  std::uint64_t size = 0;
  {
    const nycdesk::test::ExclusiveFileLock lock(path);
    CHECK(lock.ok());
    CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::Read, &file, &size), Status::Busy);
    CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::ReadWrite, &file, &size), Status::Busy);
  }
  CHECK_EQ(OpenFile(path.u8string(), FileOpenMode::Read, &file, &size), Status::Ok);
  std::fclose(file);
}
#endif

TEST(file_ops_move_no_replace_moves_when_target_is_free) {
  const nycdesk::test::ScratchFile scratch("move-free", "report.txt.part", "payload");
  CHECK(scratch.ok());
  const fs::path from = scratch.path();
  const fs::path to = from.parent_path() / "report.txt";

  CHECK_EQ(MoveFileNoReplace(from.u8string(), to.u8string()), Status::Ok);
  CHECK(!fs::exists(from));
  CHECK_EQ(nycdesk::test::CountEntries(from.parent_path()), static_cast<std::size_t>(1));
}

// 目标已存在时**必须**失败且两个文件都不动。旧路径（fs::rename）在这里会把
// 用户的文件换掉——这就是 NYCD-86 那处数据损失，所以这条用例是那个修复的判据。
TEST(file_ops_move_no_replace_refuses_existing_target) {
  const nycdesk::test::ScratchFile scratch("move-taken", "report.txt.part",
                                          "freshly received bytes");
  CHECK(scratch.ok());
  const fs::path from = scratch.path();
  const fs::path to = from.parent_path() / "report.txt";
  CHECK(nycdesk::test::WriteRawFile(to, "user's own file"));

  CHECK_EQ(MoveFileNoReplace(from.u8string(), to.u8string()), Status::AlreadyExists);

  CHECK_EQ(ReadFileText(to), std::string("user's own file"));
  CHECK_EQ(ReadFileText(from), std::string("freshly received bytes"));
}

// 目录也必须搬得动（R-03）：POSIX 禁止对目录建硬链接，所以「link()+unlink()」这条
// 全 POSIX 的「不覆盖改名」在目录上恒失败 —— Windows 车道看不出来，因为它走 MoveFileExW。
TEST(file_ops_move_no_replace_moves_directory) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("move-dir");
  CHECK(!directory.empty());
  std::error_code error;
  fs::create_directories(directory / "src" / "deep", error);
  CHECK(nycdesk::test::WriteRawFile(directory / "src" / "deep" / "leaf.txt", "leaf"));

  CHECK_EQ(MoveFileNoReplace((directory / "src").u8string(), (directory / "dst").u8string()),
           Status::Ok);

  CHECK(!fs::exists(directory / "src"));
  CHECK_EQ(nycdesk::test::CountEntries(directory / "dst" / "deep"), static_cast<std::size_t>(1));
  CHECK_EQ(ReadFileText(directory / "dst" / "deep" / "leaf.txt"), std::string("leaf"));
}

// 「不覆盖」在目录上同样要有断言：目标目录已存在时必须 AlreadyExists，源树原地不动。
// 单有上面那条正例的话，「先删目标再改名」这种实现也能全绿。
TEST(file_ops_move_no_replace_refuses_existing_directory_target) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("move-dir-taken");
  CHECK(!directory.empty());
  std::error_code error;
  fs::create_directories(directory / "src", error);
  fs::create_directories(directory / "dst", error);
  CHECK(nycdesk::test::WriteRawFile(directory / "src" / "leaf.txt", "leaf"));

  CHECK_EQ(MoveFileNoReplace((directory / "src").u8string(), (directory / "dst").u8string()),
           Status::AlreadyExists);

  CHECK(fs::exists(directory / "src" / "leaf.txt"));
  CHECK_EQ(nycdesk::test::CountEntries(directory / "dst"), static_cast<std::size_t>(0));
}

// EINVAL 不许把内核原语判死（人审 NYCD-301 的 medium）。
//
// 判别力全在**能力状态**那两条断言上：「EINVAL 那次调用失败」和「之后的改名成功」在
// 「退化 / 没退化」两种实现下都成立，所以它们只能当正对照。真正要钉的是
// detail::RenameNoReplaceKernelPathEnabled() 在这次 EINVAL 之后仍然为真。
//
// 这里造的是真实的 EINVAL，不是注入：renameat2 对「目录移进自己」返回 EINVAL（POSIX 的
// EINVAL 定义；本机 6.18 内核实测 rc=-1 errno=22）。用户点一次「把文件夹移进自己」就把
// 之后所有目录/链接移动永久降级到有竞争窗口的 lstat+rename —— 那正是要拦住的。
#if defined(__linux__)
TEST(file_ops_move_no_replace_einval_does_not_pin_the_fallback) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("move-einval");
  CHECK(!directory.empty());
  std::error_code error;
  fs::create_directories(directory / "into", error);
  CHECK(nycdesk::test::WriteRawFile(directory / "into" / "leaf.txt", "leaf"));

  // 前提：这台机器的内核原语本来可用，否则下面的断言没有判别力。
  CHECK(nycdesk::platform::detail::RenameNoReplaceKernelPathEnabled());

  CHECK_EQ(MoveFileNoReplace((directory / "into").u8string(),
                            (directory / "into" / "newchild").u8string()),
           Status::IoError);
  CHECK_EQ(ReadFileText(directory / "into" / "leaf.txt"), std::string("leaf"));

  // 判据：这次 EINVAL 没有把内核原语记成「这台机器没有」。
  CHECK(nycdesk::platform::detail::RenameNoReplaceKernelPathEnabled());

  // 正对照：紧接着的正常目录改名照旧成功，内容随名字走。
  CHECK_EQ(MoveFileNoReplace((directory / "into").u8string(), (directory / "moved").u8string()),
           Status::Ok);
  CHECK_EQ(ReadFileText(directory / "moved" / "leaf.txt"), std::string("leaf"));
}
#endif

// 符号链接按「移动链接本身」处理：link(2) 在 Linux 上不跟随、在别的 POSIX 上跟随目标，
// 那条差异会把这次改名变成「把目标硬链接过来」。判据：移动后仍是链接，目标还在原处。
TEST(file_ops_move_no_replace_moves_symlink_itself) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("move-link");
  CHECK(!directory.empty());
  CHECK(nycdesk::test::WriteRawFile(directory / "target.txt", "target bytes"));
  CHECK(nycdesk::test::CreateFileLink(directory / "link.txt", directory / "target.txt"));

  CHECK_EQ(MoveFileNoReplace((directory / "link.txt").u8string(),
                             (directory / "moved.txt").u8string()),
           Status::Ok);

  CHECK(!fs::exists(directory / "link.txt"));
  // 判「还是链接」必须用 IsLinkEntry：MinGW 的 symlink_status 在 Windows 上恒报非链接。
  CHECK(nycdesk::test::IsLinkEntry(directory / "moved.txt"));
  std::error_code error;
  CHECK(fs::is_regular_file(fs::symlink_status(directory / "target.txt", error)));
  CHECK_EQ(ReadFileText(directory / "target.txt"), std::string("target bytes"));
  CHECK_EQ(nycdesk::test::CountEntries(directory), static_cast<std::size_t>(2));
}
