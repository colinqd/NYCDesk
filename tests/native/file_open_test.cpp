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
