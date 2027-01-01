// 文件管理器的写操作（schema_rev 31，NYCD-264）：建目录 / 删除 / 移动 / 改名 / 批量 stat /
// 目录复制（进度、逐条失败、冲突策略）与越权反例。
//
// 判据的选择：
//   * 每条操作都有**正例**与**反例**。只有反例的实现（"什么都不做也全部拒绝"）会让越权
//     用例全绿，所以"好路径必须真的生效"与"坏路径必须真的被拒"成对出现。
//   * 越权用例断言的是**效果**（根外没有新东西、目标文件内容没变），不是错误码文案。
//   * 复制的 partial 用"符号链接指向目录"制造：它是真实可复现的逐条失败，不是 mock。

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/session/file_browse.hpp"
#include "nycdesk/session/file_manager.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::protocol::FileConflictPolicy;
using nycdesk::protocol::FileCopyDone;
using nycdesk::protocol::FileCopyProgress;
using nycdesk::protocol::FileCopyStart;
using nycdesk::protocol::FileDelete;
using nycdesk::protocol::FileMkdir;
using nycdesk::protocol::FileMove;
using nycdesk::protocol::FileMoveMode;
using nycdesk::protocol::FileRename;
using nycdesk::protocol::FileStat;
using nycdesk::session::FileManager;
using nycdesk::test::CreateDirectoryJunction;
using nycdesk::test::CreateDirectoryLink;
using nycdesk::test::CreateFileLink;
using nycdesk::test::PathExists;
using nycdesk::test::ReadRawFile;
using nycdesk::test::RemoveScratchDirectory;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::WriteRawFile;

struct Fixture : nycdesk::test::ScratchDirectory {
  explicit Fixture(const std::string& tag) : ScratchDirectory(tag) {
    ok = nycdesk::test::PopulateFixtureTree(
        root, {{"a.txt", "12345"}, {"b.txt", "abc"}, {"sub/c.txt", "xyz"}}, {"sub", "empty"});
  }
};

FileMkdir MakeMkdir(const std::string& path, bool parents) {
  FileMkdir request{};
  request.path = path;
  request.parents = parents;
  request.reply = false;
  return request;
}

FileDelete MakeDelete(const std::string& path, bool recursive) {
  FileDelete request{};
  request.path = path;
  request.recursive = recursive;
  request.permanent = true;
  request.reply = false;
  return request;
}

FileMove MakeMove(const std::string& from, const std::string& to) {
  FileMove request{};
  request.from = from;
  request.to = to;
  request.reply = false;
  return request;
}

FileRename MakeRename(const std::string& path, const std::string& name) {
  FileRename request{};
  request.path = path;
  request.name = name;
  request.reply = false;
  return request;
}

FileCopyStart MakeCopy(const std::string& id, std::vector<std::string> sources,
                       const std::string& dest, bool recursive,
                       FileConflictPolicy conflict) {
  FileCopyStart request{};
  request.copy_id = id;
  request.sources = std::move(sources);
  request.dest_dir = dest;
  request.recursive = recursive;
  request.conflict = conflict;
  request.reply = false;
  return request;
}

struct CopyRun {
  std::vector<FileCopyProgress> progress;
  FileCopyDone done{};
  bool finished{false};
};

CopyRun RunCopy(FileManager& manager, std::uint64_t* now_ms) {
  CopyRun run;
  for (int round = 0; round < 200000 && manager.copy_active(); ++round) {
    *now_ms += 10;
    manager.PumpCopy(
        *now_ms, 4000,
        [&run](const FileCopyProgress& progress) { run.progress.push_back(progress); },
        [&run](const FileCopyDone& done) {
          run.done = done;
          run.finished = true;
        });
  }
  return run;
}

}  // namespace

// ---------------------------------------------------------------------------
// 建目录
// ---------------------------------------------------------------------------

TEST(file_manager_mkdir_creates_and_is_idempotent) {
  Fixture fixture("file-manager-mkdir");
  CHECK(fixture.ok);
  FileManager manager(fixture.utf8(), true);

  FileMkdir request = MakeMkdir("a/b", true);
  FileMkdir response{};
  manager.OnMkdir(request, &response);
  CHECK(response.ok);
  CHECK(response.reply);
  CHECK(response.error_code.empty());
  CHECK(PathExists(fixture.root / "a" / "b"));

  // mkdir -p 的幂等：已存在且是目录 -> 成功（客户端重试安全）。
  FileMkdir again{};
  manager.OnMkdir(request, &again);
  CHECK(again.ok);

  // parents=false 且目标已存在 -> FILE_EXISTS，不是"成功"。
  FileMkdir existing{};
  manager.OnMkdir(MakeMkdir("a/b", false), &existing);
  CHECK(!existing.ok);
  CHECK_EQ(existing.error_code, std::string("FILE_EXISTS"));

  // 父目录不存在 -> FILE_NOT_FOUND（不隐式建父目录）。
  FileMkdir no_parent{};
  manager.OnMkdir(MakeMkdir("x/y", false), &no_parent);
  CHECK(!no_parent.ok);
  CHECK_EQ(no_parent.error_code, std::string("FILE_NOT_FOUND"));
}

TEST(file_manager_mkdir_rejects_escape_and_root) {
  Fixture fixture("file-manager-mkdir-deny");
  CHECK(fixture.ok);
  FileManager manager(fixture.utf8(), true);

  const fs::path outside = fixture.root.parent_path() / "file-manager-escape-should-not-exist";
  std::error_code ignored;
  fs::remove_all(outside, ignored);

  FileMkdir response{};
  manager.OnMkdir(MakeMkdir("../file-manager-escape-should-not-exist", true), &response);
  CHECK(!response.ok);
  CHECK_EQ(response.error_code, std::string("FILE_ACCESS_DENIED"));
  CHECK(!PathExists(outside));  // 判效果，不判文案

  FileMkdir root_response{};
  manager.OnMkdir(MakeMkdir(".", true), &root_response);
  CHECK(!root_response.ok);
  CHECK_EQ(root_response.error_code, std::string("FILE_ACCESS_DENIED"));

  // 通道关闭时连根目录都不许写。
  FileManager disabled(fixture.utf8(), false);
  FileMkdir closed{};
  disabled.OnMkdir(MakeMkdir("should-not-exist", true), &closed);
  CHECK(!closed.ok);
  CHECK_EQ(closed.error_code, std::string("FILE_DENIED"));
  CHECK(!PathExists(fixture.root / "should-not-exist"));
}

// ---------------------------------------------------------------------------
// 删除
// ---------------------------------------------------------------------------

TEST(file_manager_delete_requires_recursive_and_reports_counts) {
  Fixture fixture("file-manager-delete");
  CHECK(fixture.ok);
  FileManager manager(fixture.utf8(), true);

  // 目录没给 recursive：必须拒绝，且**目录还在**（不是"先删了再说"）。
  FileDelete response{};
  manager.OnDelete(MakeDelete("sub", false), &response);
  CHECK(!response.ok);
  CHECK_EQ(response.error_code, std::string("FILE_RECURSIVE_REQUIRED"));
  CHECK(response.permanent);  // 应答必须如实说明"直接删"
  CHECK(PathExists(fixture.root / "sub" / "c.txt"));

  // 目录 recursive=true：条目数含目录自身（sub + c.txt = 2），字节数 = 3。
  FileDelete dir_response{};
  manager.OnDelete(MakeDelete("sub", true), &dir_response);
  CHECK(dir_response.ok);
  CHECK_EQ(dir_response.entries_removed, static_cast<std::uint32_t>(2));
  CHECK_EQ(dir_response.bytes_freed, static_cast<std::uint64_t>(3));
  CHECK(!PathExists(fixture.root / "sub"));

  // 单文件：条目 1，字节 = 内容长度。
  FileDelete file_response{};
  manager.OnDelete(MakeDelete("b.txt", false), &file_response);
  CHECK(file_response.ok);
  CHECK_EQ(file_response.entries_removed, static_cast<std::uint32_t>(1));
  CHECK_EQ(file_response.bytes_freed, static_cast<std::uint64_t>(3));
  CHECK(!PathExists(fixture.root / "b.txt"));

  // 删不存在的：FILE_NOT_FOUND，不是"成功"。
  FileDelete missing{};
  manager.OnDelete(MakeDelete("b.txt", false), &missing);
  CHECK(!missing.ok);
  CHECK_EQ(missing.error_code, std::string("FILE_NOT_FOUND"));

  // 根本身不可删。
  FileDelete root_delete{};
  manager.OnDelete(MakeDelete(".", true), &root_delete);
  CHECK(!root_delete.ok);
  CHECK_EQ(root_delete.error_code, std::string("FILE_ACCESS_DENIED"));

  // 越界：根外那个名字必须还在。
  const fs::path outside = fixture.root.parent_path() / "file-manager-delete-outside";
  WriteRawFile(outside, "keep me");
  FileDelete escape{};
  manager.OnDelete(MakeDelete("../file-manager-delete-outside", false), &escape);
  CHECK(!escape.ok);
  CHECK_EQ(escape.error_code, std::string("FILE_ACCESS_DENIED"));
  CHECK(PathExists(outside));
  RemoveScratchDirectory(outside);
}

// 删除目录树时目录链接（junction/symlink）只删链接本身，绝不进目标：MinGW 的
// fs::remove_all 会顺着目录链接把目标里的文件一起删掉（实测），MSVC 只删链接。
// 判据是效果：根内/根外两个目标的内容都必须原样还在。
TEST(file_manager_delete_does_not_follow_directory_links) {
  Fixture fixture("file-manager-delete-link");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "keep", ignored);
  CHECK(WriteRawFile(fixture.root / "keep" / "inside.txt", "keep"));
  fs::create_directories(fixture.root / "tree", ignored);
  CHECK(WriteRawFile(fixture.root / "tree" / "real.txt", "real"));
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  fs::create_directories(outside, ignored);
  CHECK(WriteRawFile(outside / "secret.txt", "should survive"));

  CHECK(CreateDirectoryJunction(fixture.root / "tree" / "link-in", fixture.root / "keep"));
  CHECK(CreateDirectoryJunction(fixture.root / "tree" / "link-out", outside));
  const fs::path standalone = fixture.root / "standalone-link";
  CHECK(CreateDirectoryJunction(standalone, fixture.root / "keep"));

  FileManager manager(fixture.utf8(), true);
  FileDelete tree_response{};
  manager.OnDelete(MakeDelete("tree", true), &tree_response);
  CHECK(tree_response.ok);
  // tree + real.txt + 两条链接；字节只算真实文件 real.txt。
  CHECK_EQ(tree_response.entries_removed, static_cast<std::uint32_t>(4));
  CHECK_EQ(tree_response.bytes_freed, static_cast<std::uint64_t>(4));
  CHECK(!PathExists(fixture.root / "tree"));
  CHECK_EQ(ReadRawFile(fixture.root / "keep" / "inside.txt"), std::string("keep"));
  CHECK_EQ(ReadRawFile(outside / "secret.txt"), std::string("should survive"));

  // 直接删链接本身：只删链接，目标目录与内容不动。
  FileDelete link_response{};
  manager.OnDelete(MakeDelete("standalone-link", true), &link_response);
  CHECK(link_response.ok);
  CHECK_EQ(link_response.entries_removed, static_cast<std::uint32_t>(1));
  CHECK_EQ(link_response.bytes_freed, static_cast<std::uint64_t>(0));
  CHECK(!PathExists(standalone));
  CHECK_EQ(ReadRawFile(fixture.root / "keep" / "inside.txt"), std::string("keep"));

  RemoveScratchDirectory(outside);
}

// 递归深度上限（NYCD-349 S-18）：恶意构造的深树必须在栈溢出之前被拒，且**一个条目都不删**。
// 为什么只在 POSIX 跑：129 层目录的路径长度超过 Windows MAX_PATH（260），Windows 上建不出来；
// 上限本身在 file_manager.cpp 里是平台无关的，Linux 车道验它。
// 边界成对：129 层被拒（反例），128 层删干净（正对照）——「什么都不删」的实现过不了正对照。
#if !defined(_WIN32)
TEST(file_manager_delete_rejects_tree_deeper_than_limit) {
  Fixture fixture("file-manager-delete-deep");
  CHECK(fixture.ok);
  std::error_code ignored;
  const auto make_chain = [&fixture, &ignored](const std::string& top, int levels) {
    fs::path current = fixture.root / top;
    fs::create_directories(current, ignored);
    for (int i = 0; i < levels; ++i) {
      current /= "d";
      fs::create_directories(current, ignored);
    }
    return current;
  };

  // 129 层：最深目录相对目标 depth=129 > 128 → 拒绝，且整棵树原样还在。
  const fs::path too_deep_leaf = make_chain("deep", 129);
  CHECK(PathExists(too_deep_leaf));
  FileManager manager(fixture.utf8(), true);
  FileDelete rejected{};
  manager.OnDelete(MakeDelete("deep", true), &rejected);
  CHECK(!rejected.ok);
  CHECK_EQ(rejected.error_code, std::string("FILE_IO_ERROR"));
  CHECK(rejected.message.find("too deep") != std::string::npos);
  CHECK(PathExists(too_deep_leaf));

  // 128 层：正好在上限内 → 删干净。
  const fs::path ok_leaf = make_chain("shallow", 128);
  CHECK(PathExists(ok_leaf));
  FileDelete accepted{};
  manager.OnDelete(MakeDelete("shallow", true), &accepted);
  CHECK(accepted.ok);
  CHECK(!PathExists(fixture.root / "shallow"));
}

// S-18：复制枚举同样必须有深度上限（129 层拒绝、128 层正对照）。
TEST(file_manager_copy_rejects_tree_deeper_than_limit) {
  Fixture fixture("file-manager-copy-deep");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  const auto make_chain = [&fixture, &ignored](const std::string& top, int levels) {
    fs::path current = fixture.root / top;
    fs::create_directories(current, ignored);
    for (int i = 0; i < levels; ++i) {
      current /= "d";
      fs::create_directories(current, ignored);
    }
    return current;
  };
  const fs::path too_deep_leaf = make_chain("deep", 129);
  CHECK(PathExists(too_deep_leaf));
  FileManager manager(fixture.utf8(), true);
  FileCopyStart rejected{};
  CHECK(!manager.OnCopyStart(
      MakeCopy("copy-deep", {"deep"}, "dest", true, FileConflictPolicy::Fail), &rejected));
  CHECK(!rejected.ok);
  CHECK(rejected.message.find("too deep") != std::string::npos);
  CHECK(!manager.copy_active());

  const fs::path ok_leaf = make_chain("shallow", 128);
  CHECK(PathExists(ok_leaf));
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-shallow", {"shallow"}, "dest", true, FileConflictPolicy::Fail), &accepted));
  CHECK(accepted.ok);
  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.ok);
  CHECK(PathExists(fixture.root / "dest" / "shallow" / "d" / "d"));
}
#endif

// ---------------------------------------------------------------------------
// 移动 / 改名
// ---------------------------------------------------------------------------

TEST(file_manager_move_renames_and_refuses_conflicts) {
  Fixture fixture("file-manager-move");
  CHECK(fixture.ok);
  FileManager manager(fixture.utf8(), true);

  FileMove response{};
  manager.OnMove(MakeMove("a.txt", "sub/a.txt"), &response);
  CHECK(response.ok);
  CHECK_EQ(response.mode, FileMoveMode::Rename);
  CHECK(!PathExists(fixture.root / "a.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "sub" / "a.txt"), std::string("12345"));

  // 目标已存在：拒绝，**源原地不动**。
  FileMove conflict{};
  manager.OnMove(MakeMove("sub/a.txt", "sub/c.txt"), &conflict);
  CHECK(!conflict.ok);
  CHECK_EQ(conflict.error_code, std::string("FILE_EXISTS"));
  CHECK(PathExists(fixture.root / "sub" / "a.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "sub" / "c.txt"), std::string("xyz"));

  // 源不存在。
  FileMove missing{};
  manager.OnMove(MakeMove("nope.txt", "x.txt"), &missing);
  CHECK(!missing.ok);
  CHECK_EQ(missing.error_code, std::string("FILE_NOT_FOUND"));

  // 移动目录进自己：必须拒（否则会把树搬丢）。
  FileMove into_self{};
  manager.OnMove(MakeMove("sub", "sub/inside"), &into_self);
  CHECK(!into_self.ok);
  CHECK_EQ(into_self.error_code, std::string("FILE_ACCESS_DENIED"));

  // 越界目标。
  FileMove escape{};
  manager.OnMove(MakeMove("sub/a.txt", "../moved-outside.txt"), &escape);
  CHECK(!escape.ok);
  CHECK_EQ(escape.error_code, std::string("FILE_ACCESS_DENIED"));
  CHECK(!PathExists(fixture.root.parent_path() / "moved-outside.txt"));

  // 改名：同目录新基名。
  FileRename renamed{};
  manager.OnRename(MakeRename("sub/a.txt", "d.txt"), &renamed);
  CHECK(renamed.ok);
  CHECK_EQ(renamed.new_path, std::string("sub/d.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "sub" / "d.txt"), std::string("12345"));

  FileRename bad_name{};
  manager.OnRename(MakeRename("sub/d.txt", "../evil"), &bad_name);
  CHECK(!bad_name.ok);
  CHECK_EQ(bad_name.error_code, std::string("FILE_ACCESS_DENIED"));
}

// 目录改名（R-03）。上面的用例只搬文件，于是「POSIX 的 link() 建不了目录硬链接」这条
// 平台事实在本机（Windows）永远不红：Windows 侧 MoveFileExW 本来就搬目录。
// 判据是**效果**：树随名字走，旧名字下什么都不剩。
TEST(file_manager_move_renames_directory) {
  Fixture fixture("file-manager-move-dir");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "sub" / "deep", ignored);
  CHECK(WriteRawFile(fixture.root / "sub" / "deep" / "leaf.txt", "leaf"));

  FileManager manager(fixture.utf8(), true);
  FileMove response{};
  manager.OnMove(MakeMove("sub", "renamed"), &response);
  CHECK(response.ok);
  CHECK_EQ(response.mode, FileMoveMode::Rename);
  CHECK(!PathExists(fixture.root / "sub"));
  CHECK_EQ(ReadRawFile(fixture.root / "renamed" / "deep" / "leaf.txt"), std::string("leaf"));
}

// 目录跨目录移动：目标父目录已存在、且不是同一层，走的仍是同一次改名（不是复制+删源），
// 所以 mode 必须是 Rename —— 这正是「跨卷」与「跨目录」的分界。
TEST(file_manager_move_moves_directory_between_directories) {
  Fixture fixture("file-manager-move-dir-across");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "empty" / "landing", ignored);

  FileManager manager(fixture.utf8(), true);
  FileMove response{};
  manager.OnMove(MakeMove("sub", "empty/landing/sub"), &response);
  CHECK(response.ok);
  CHECK_EQ(response.mode, FileMoveMode::Rename);
  CHECK(!PathExists(fixture.root / "sub"));
  CHECK_EQ(ReadRawFile(fixture.root / "empty" / "landing" / "sub" / "c.txt"), std::string("xyz"));

  // 反例：目标位置已有同名目录，必须原样拒绝，两棵树都不动。
  std::error_code second;
  fs::create_directories(fixture.root / "empty" / "landing" / "spare", second);
  FileMove conflict{};
  manager.OnMove(MakeMove("empty/landing/spare", "empty/landing/sub"), &conflict);
  CHECK(!conflict.ok);
  CHECK_EQ(conflict.error_code, std::string("FILE_EXISTS"));
  CHECK(PathExists(fixture.root / "empty" / "landing" / "spare"));
  CHECK_EQ(ReadRawFile(fixture.root / "empty" / "landing" / "sub" / "c.txt"), std::string("xyz"));
}

// 移动符号链接 = 移动**链接本身**。link(2) 在 Linux 上不跟随链接、在别的 POSIX 上跟随，
// 这条可移植性差异会把「移动链接」变成「把目标硬链接过来再删掉链接」—— 所以判据里
// 必须有「移动后还是链接」「目标文件还在原处」两条。
TEST(file_manager_move_moves_symlink_itself) {
  Fixture fixture("file-manager-move-link");
  CHECK(fixture.ok);
  const fs::path link = fixture.root / "link-to-a";
  CHECK(CreateFileLink(link, fixture.root / "a.txt"));

  FileManager manager(fixture.utf8(), true);
  FileMove response{};
  manager.OnMove(MakeMove("link-to-a", "sub/link-to-a"), &response);
  CHECK(response.ok);
  CHECK_EQ(response.mode, FileMoveMode::Rename);
  CHECK(!PathExists(link));
  const fs::path moved = fixture.root / "sub" / "link-to-a";
  CHECK(nycdesk::test::IsLinkEntry(moved));
  // 链接的目标没被搬走，内容照旧可读。
  CHECK(PathExists(fixture.root / "a.txt"));
  CHECK_EQ(ReadRawFile(moved), std::string("12345"));
}

// ---------------------------------------------------------------------------
// 批量 stat
// ---------------------------------------------------------------------------

TEST(file_manager_stat_batch_keeps_order_and_reports_missing) {
  Fixture fixture("file-manager-stat");
  CHECK(fixture.ok);
  FileManager manager(fixture.utf8(), true);

  FileStat request{};
  request.paths = {"a.txt", "missing.txt", "sub", "../outside"};
  request.reply = false;
  FileStat response{};
  manager.OnStat(request, &response);

  CHECK(response.ok);  // 单条失败不改整体 ok
  CHECK_EQ(response.stats.size(), static_cast<std::size_t>(4));
  if (response.stats.size() == 4) {
    CHECK_EQ(response.stats[0].path, std::string("a.txt"));
    CHECK(response.stats[0].exists);
    CHECK(!response.stats[0].is_dir);
    CHECK_EQ(response.stats[0].size, static_cast<std::uint64_t>(5));
    CHECK(response.stats[0].mtime_ms > 0);

    CHECK_EQ(response.stats[1].path, std::string("missing.txt"));
    CHECK(!response.stats[1].exists);
    CHECK_EQ(response.stats[1].error_code, std::string("FILE_NOT_FOUND"));

    CHECK(response.stats[2].exists);
    CHECK(response.stats[2].is_dir);
    CHECK_EQ(response.stats[2].size, static_cast<std::uint64_t>(0));

    CHECK(!response.stats[3].exists);
    CHECK_EQ(response.stats[3].error_code, std::string("FILE_ACCESS_DENIED"));
  }

  FileStat too_many{};
  too_many.paths.resize(nycdesk::session::kStatBatchMax + 1, "a.txt");
  FileStat too_many_response{};
  manager.OnStat(too_many, &too_many_response);
  CHECK(!too_many_response.ok);
  CHECK_EQ(too_many_response.error_code, std::string("FILE_IO_ERROR"));
}

// ---------------------------------------------------------------------------
// 复制
// ---------------------------------------------------------------------------

TEST(file_manager_copy_files_reports_progress_and_done) {
  Fixture fixture("file-manager-copy");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  FileManager manager(fixture.utf8(), true);

  FileCopyStart request =
      MakeCopy("copy-1", {"a.txt", "b.txt"}, "dest", false, FileConflictPolicy::Fail);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(request, &accepted));
  CHECK(accepted.ok);
  CHECK(accepted.reply);

  std::uint64_t now = 1000;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.ok);
  CHECK(!run.done.partial);
  CHECK_EQ(run.done.entries_total, static_cast<std::uint32_t>(2));
  CHECK_EQ(run.done.entries_done, static_cast<std::uint32_t>(2));
  CHECK_EQ(run.done.bytes_total, static_cast<std::uint64_t>(8));
  CHECK_EQ(run.done.bytes_done, static_cast<std::uint64_t>(8));
  CHECK(run.done.failures.empty());
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "b.txt"), std::string("abc"));

  CHECK(!run.progress.empty());
  std::uint32_t last_entries = 0;
  std::uint64_t last_bytes = 0;
  for (const FileCopyProgress& progress : run.progress) {
    CHECK_EQ(progress.copy_id, std::string("copy-1"));
    // current 是协议判别键且解码器要求非空：条目完成后清 current_dest 时不能顺手把它也清掉，
    // 否则每条「条目完成」进度都会被对端当坏包丢掉（file_op_dropped kind=copy_progress）。
    CHECK(!progress.current.empty());
    // bytes_total 枚举结束就定了：任何一条进度里的值都必须是最终总数（R-07）。
    CHECK_EQ(progress.bytes_total, static_cast<std::uint64_t>(8));
    CHECK(progress.entries_done >= last_entries);
    CHECK(progress.bytes_done >= last_bytes);
    last_entries = progress.entries_done;
    last_bytes = progress.bytes_done;
  }
  CHECK_EQ(run.progress.back().entries_done, static_cast<std::uint32_t>(2));
}

TEST(file_manager_copy_directory_keeps_completed_entries_and_reports_partial) {
  Fixture fixture("file-manager-copy-tree");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "tree" / "nested", ignored);
  CHECK(WriteRawFile(fixture.root / "tree" / "one.txt", "111"));
  CHECK(WriteRawFile(fixture.root / "tree" / "nested" / "two.txt", "2222"));
  // 让一个条目在目标侧已经存在：Fail 策略下它必须逐条失败，而其余条目照常完成。
  // 这比符号链接更接近真实场景（部分文件已拷过、部分没有），也不依赖建链接的权限。
  fs::create_directories(fixture.root / "dest" / "tree", ignored);
  CHECK(WriteRawFile(fixture.root / "dest" / "tree" / "one.txt", "OLD"));
  FileManager manager(fixture.utf8(), true);

  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-tree", {"tree"}, "dest", true, FileConflictPolicy::Fail), &accepted));
  CHECK(accepted.ok);

  std::uint64_t now = 1000;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(!run.done.ok);
  CHECK(run.done.partial);
  CHECK_EQ(run.done.failures.size(), static_cast<std::size_t>(1));
  if (!run.done.failures.empty()) {
    CHECK_EQ(run.done.failures[0].path, std::string("tree/one.txt"));
    CHECK_EQ(run.done.failures[0].error_code, std::string("FILE_EXISTS"));
  }
  // 失败条目不动、已完成条目保留：one.txt 还是旧内容，nested/two.txt 已经到位。
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "one.txt"), std::string("OLD"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "nested" / "two.txt"), std::string("2222"));
}

TEST(file_manager_copy_requires_recursive_and_applies_conflict_policy) {
  Fixture fixture("file-manager-copy-conflict");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  CHECK(WriteRawFile(fixture.root / "dest" / "a.txt", "OLD"));
  FileManager manager(fixture.utf8(), true);

  // 目录源没给 recursive：整条请求拒绝，不是"复制了里面几个文件"。
  FileCopyStart rejected{};
  CHECK(!manager.OnCopyStart(
      MakeCopy("copy-deny", {"sub"}, "dest", false, FileConflictPolicy::Fail), &rejected));
  CHECK(!rejected.ok);
  CHECK_EQ(rejected.error_code, std::string("FILE_RECURSIVE_REQUIRED"));
  CHECK(!PathExists(fixture.root / "dest" / "sub"));

  // Fail：目标已存在的文件逐条失败，done 不是 ok。
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-fail", {"a.txt"}, "dest", false, FileConflictPolicy::Fail), &accepted));
  std::uint64_t now = 0;
  CopyRun fail_run = RunCopy(manager, &now);
  CHECK(!fail_run.done.ok);
  CHECK_EQ(fail_run.done.failures.size(), static_cast<std::size_t>(1));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("OLD"));

  // Overwrite：内容真的被替换。
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-over", {"a.txt"}, "dest", false, FileConflictPolicy::Overwrite),
      &accepted));
  CopyRun over_run = RunCopy(manager, &now);
  CHECK(over_run.done.ok);
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));

  // Skip：目标内容不变，done 仍然 ok（用户选择了跳过）。
  CHECK(WriteRawFile(fixture.root / "a.txt", "NEW"));
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-skip", {"a.txt"}, "dest", false, FileConflictPolicy::Skip), &accepted));
  CopyRun skip_run = RunCopy(manager, &now);
  CHECK(skip_run.done.ok);
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));

  // Rename：自动后缀，目标不被覆盖。
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-rename", {"a.txt"}, "dest", false, FileConflictPolicy::Rename),
      &accepted));
  CopyRun rename_run = RunCopy(manager, &now);
  CHECK(rename_run.done.ok);
  CHECK(PathExists(fixture.root / "dest" / "a (1).txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));

  // 复制进自己的子树：拒绝（否则枚举与写入会互相看见）。
  FileCopyStart into_self{};
  CHECK(!manager.OnCopyStart(
      MakeCopy("copy-self", {"sub"}, "sub", true, FileConflictPolicy::Fail), &into_self));
  CHECK(!into_self.ok);
  CHECK_EQ(into_self.error_code, std::string("FILE_ACCESS_DENIED"));

  // 越界源：拒绝，且不会在根外留下任何东西。
  FileCopyStart escape{};
  CHECK(!manager.OnCopyStart(
      MakeCopy("copy-escape", {"../outside.txt"}, "dest", false, FileConflictPolicy::Fail),
      &escape));
  CHECK(!escape.ok);
  CHECK_EQ(escape.error_code, std::string("FILE_ACCESS_DENIED"));
}

// S-20b：全部条目都失败时 done.partial 必须是 false（协议口径：partial = 有失败也有成功）。
TEST(file_manager_copy_all_failed_is_not_partial) {
  Fixture fixture("file-manager-all-failed");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  CHECK(WriteRawFile(fixture.root / "dest" / "a.txt", "OLD"));
  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-all-failed", {"a.txt"}, "dest", false, FileConflictPolicy::Fail),
      &accepted));
  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(!run.done.ok);
  CHECK(!run.done.partial);
  CHECK_EQ(run.done.failures.size(), static_cast<std::size_t>(1));
  CHECK_EQ(run.done.entries_done, static_cast<std::uint32_t>(1));
}

// 目标侧已存在链接在 Overwrite 下绝不能被跟随（NYCD-361 follow-up）：文件链接、悬空链接、
// 目录 junction 都只删链接本身，链接目标（可能在根外）不受影响。
TEST(file_manager_copy_overwrite_does_not_follow_target_links) {
  Fixture fixture("file-manager-overwrite-links");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  fs::create_directories(fixture.root / "tree", ignored);
  CHECK(WriteRawFile(fixture.root / "tree" / "one.txt", "one"));
  CHECK(WriteRawFile(fixture.root / "c.txt", "ccc"));
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  fs::create_directories(outside, ignored);
  CHECK(WriteRawFile(outside / "victim.txt", "victim"));
  fs::create_directories(outside / "tree-target", ignored);
  CHECK(WriteRawFile(outside / "tree-target" / "marker.txt", "keep"));

  CHECK(CreateFileLink(fixture.root / "dest" / "a.txt", outside / "victim.txt"));
  CHECK(CreateFileLink(fixture.root / "dest" / "b.txt", outside / "created.txt"));
  CHECK(CreateDirectoryJunction(fixture.root / "dest" / "c.txt", outside / "tree-target"));
  CHECK(CreateDirectoryJunction(fixture.root / "dest" / "tree", outside / "tree-target"));

  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-overwrite-links", {"a.txt", "b.txt", "c.txt", "tree"}, "dest", true,
               FileConflictPolicy::Overwrite),
      &accepted));
  CHECK(accepted.ok);
  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.ok);
  CHECK(run.done.failures.empty());

  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));
  CHECK(!nycdesk::test::IsLinkEntry(fixture.root / "dest" / "a.txt"));
  CHECK_EQ(ReadRawFile(outside / "victim.txt"), std::string("victim"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "b.txt"), std::string("abc"));
  CHECK(!nycdesk::test::IsLinkEntry(fixture.root / "dest" / "b.txt"));
  CHECK(!PathExists(outside / "created.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "c.txt"), std::string("ccc"));
  CHECK(!nycdesk::test::IsLinkEntry(fixture.root / "dest" / "c.txt"));
  CHECK(!PathExists(outside / "tree-target" / "c.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "one.txt"), std::string("one"));
  CHECK(!nycdesk::test::IsLinkEntry(fixture.root / "dest" / "tree"));
  CHECK(!PathExists(outside / "tree-target" / "one.txt"));
  CHECK_EQ(ReadRawFile(outside / "tree-target" / "marker.txt"), std::string("keep"));

  RemoveScratchDirectory(outside);
}

// 悬空链接在 Fail/Rename 下也必须被当成"已存在"：Fail 报 FILE_EXISTS，Rename 换下一个名字。
TEST(file_manager_copy_dangling_link_conflict_policies) {
  Fixture fixture("file-manager-dangling-policy");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  fs::create_directories(outside, ignored);
  CHECK(CreateFileLink(fixture.root / "dest" / "a.txt", outside / "missing.txt"));

  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-dangling-fail", {"a.txt"}, "dest", false, FileConflictPolicy::Fail),
      &accepted));
  std::uint64_t now = 0;
  CopyRun fail_run = RunCopy(manager, &now);
  CHECK(!fail_run.done.ok);
  CHECK_EQ(fail_run.done.failures.size(), static_cast<std::size_t>(1));
  if (!fail_run.done.failures.empty()) {
    CHECK_EQ(fail_run.done.failures[0].error_code, std::string("FILE_EXISTS"));
  }
  CHECK(nycdesk::test::IsLinkEntry(fixture.root / "dest" / "a.txt"));
  CHECK(!PathExists(outside / "missing.txt"));

  CHECK(manager.OnCopyStart(
      MakeCopy("copy-dangling-rename", {"a.txt"}, "dest", false, FileConflictPolicy::Rename),
      &accepted));
  CopyRun rename_run = RunCopy(manager, &now);
  CHECK(rename_run.done.ok);
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a (1).txt"), std::string("12345"));
  CHECK(nycdesk::test::IsLinkEntry(fixture.root / "dest" / "a.txt"));
  CHECK(!PathExists(outside / "missing.txt"));
  RemoveScratchDirectory(outside);
}

#if !defined(_WIN32)
// S-15：/dev/full 让小写入进 stdio 缓冲、fflush/fclose 才报 ENOSPC —— 正是旧实现吞掉的路径。
TEST(file_manager_flush_and_close_reports_write_error) {
  std::FILE* full = std::fopen("/dev/full", "wb");
  CHECK(full != nullptr);
  if (full != nullptr) {
    const char payload[] = "small";
    CHECK_EQ(std::fwrite(payload, 1, sizeof(payload) - 1, full),
             static_cast<std::size_t>(sizeof(payload) - 1));
    int error_number = 0;
    CHECK(!nycdesk::session::detail::FlushAndCloseOutput(full, &error_number));
    CHECK_EQ(error_number, ENOSPC);
  }
  ScratchDirectory dir("file-manager-flush-ok");
  CHECK(dir.ok);
  std::FILE* ok_file = std::fopen((dir.root / "ok.bin").u8string().c_str(), "wb");
  CHECK(ok_file != nullptr);
  if (ok_file != nullptr) {
    const char payload[] = "ok";
    CHECK_EQ(std::fwrite(payload, 1, sizeof(payload) - 1, ok_file),
             static_cast<std::size_t>(sizeof(payload) - 1));
    int error_number = -1;
    CHECK(nycdesk::session::detail::FlushAndCloseOutput(ok_file, &error_number));
    CHECK_EQ(error_number, 0);
  }
}
#endif

TEST(file_manager_copy_refuses_symlink_leaving_the_root) {
  Fixture fixture("file-manager-copy-link");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  fs::create_directories(fixture.root / "tree", ignored);
  CHECK(WriteRawFile(fixture.root / "tree" / "inner.txt", "inner"));

  // 根外的一棵树：链接指向它，它的内容绝不允许出现在目标目录里。
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  fs::create_directories(outside, ignored);
  CHECK(WriteRawFile(outside / "secret.txt", "should not be copied"));

  const fs::path escape_link = fixture.root / "tree" / "secret.txt";
  // 造不出坏输入就不能算验证过：链接建不起来这里必须硬失败（Windows 需要开发者模式）。
  CHECK(CreateFileLink(escape_link, outside / "secret.txt"));
  // 正对照：同一条树里指向根内的链接必须照常复制 —— 否则「一条链接都不复制」也能让
  // 下面的 failures 断言变绿，那验的就不是边界。
  const fs::path inside_link = fixture.root / "tree" / "inside.txt";
  CHECK(CreateFileLink(inside_link, fixture.root / "b.txt"));
  // 目录链接是同一个洞的更大版本：跟随它就把根外整棵子树搬走。它也必须在枚举阶段被拒。
  const fs::path tree_link = fixture.root / "tree" / "outside-dir";
  CHECK(CreateDirectoryLink(tree_link, outside));

  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-link", {"tree"}, "dest", true, FileConflictPolicy::Fail), &accepted));
  CHECK(accepted.ok);

  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(!run.done.ok);
  CHECK(run.done.partial);
  // 两条越界链接各记一条失败：文件链接与目录链接。目录遍历顺序由文件系统给，所以按
  // 名字查而不是按下标 —— 否则这条用例在换一个文件系统时红得莫名。
  CHECK_EQ(run.done.failures.size(), static_cast<std::size_t>(2));
  for (const nycdesk::protocol::FileOpFailure& failure : run.done.failures) {
    CHECK(failure.path == "tree/secret.txt" || failure.path == "tree/outside-dir");
    CHECK_EQ(failure.error_code, std::string("FILE_ACCESS_DENIED"));
  }
  // 判效果：根外那份内容没有落到目标目录里。
  CHECK(!PathExists(fixture.root / "dest" / "tree" / "secret.txt"));
  CHECK(!PathExists(fixture.root / "dest" / "tree" / "outside-dir"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "inside.txt"), std::string("abc"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "inner.txt"), std::string("inner"));

  fs::remove(escape_link, ignored);
  fs::remove(inside_link, ignored);
  fs::remove(tree_link, ignored);
  RemoveScratchDirectory(outside);
}

TEST(file_manager_copy_refuses_directory_link_cycle) {
  Fixture fixture("file-manager-copy-cycle");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  fs::create_directories(fixture.root / "tree", ignored);
  CHECK(WriteRawFile(fixture.root / "tree" / "inner.txt", "inner"));

  // 指向**祖先**的目录链接：跟随它就会从根重新枚举一遍，直到撞 200000 条上限，
  // 结果整批被拒成一条 FILE_ACCESS_DENIED —— 用户看到的是一次复制直接失败。
  const fs::path cycle = fixture.root / "tree" / "loop";
  CHECK(CreateDirectoryLink(cycle, fixture.root));

  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-cycle", {"tree"}, "dest", true, FileConflictPolicy::Fail), &accepted));
  CHECK(accepted.ok);  // 受理：环是**逐条**失败，不是整条请求失败

  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.partial);
  CHECK_EQ(run.done.failures.size(), static_cast<std::size_t>(1));
  if (run.done.failures.size() == 1) {
    CHECK_EQ(run.done.failures[0].path, std::string("tree/loop"));
    CHECK_EQ(run.done.failures[0].error_code, std::string("FILE_ACCESS_DENIED"));
  }
  CHECK(!PathExists(fixture.root / "dest" / "tree" / "loop"));
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "tree" / "inner.txt"), std::string("inner"));

  fs::remove(cycle, ignored);
}

TEST(file_manager_copy_from_directory_link_keeps_real_children) {
  Fixture fixture("file-manager-copy-link-source");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  fs::create_directories(fixture.root / "real" / "sub", ignored);
  CHECK(WriteRawFile(fixture.root / "real" / "sub" / "deep.txt", "deep"));

  // 源本身是根内的目录链接：浏览上"能看见就能当源"，所以它必须能被复制。它的**真实子目录**
  // 不能因为路径解析而与词法路径不同就被判成链接 —— 根在 subst/映射盘/junction 下时，
  // 那正是每个子目录的普遍状态。
  const fs::path source_link = fixture.root / "src";
  CHECK(CreateDirectoryLink(source_link, fixture.root / "real"));

  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-link-src", {"src"}, "dest", true, FileConflictPolicy::Fail), &accepted));
  CHECK(accepted.ok);

  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.ok);
  CHECK(run.done.failures.empty());
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "src" / "sub" / "deep.txt"), std::string("deep"));

  fs::remove(source_link, ignored);
}

// 跨卷移动的退化路径（复制树 + 删源）：单卷测试机造不出 ERROR_NOT_SAME_DEVICE，
// 直接调 detail::MoveTreeAcrossVolumes。正对照是普通树真的搬成；反例是目录链接
// （根内/根外）与根外文件链接必须整次拒绝，目标内容不进目的地、源与目标都不许动。
TEST(file_manager_move_across_volumes_copies_tree_and_refuses_links) {
  Fixture fixture("file-manager-across");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "src" / "nested", ignored);
  CHECK(WriteRawFile(fixture.root / "src" / "one.txt", "one"));
  CHECK(WriteRawFile(fixture.root / "src" / "nested" / "two.txt", "two"));
  fs::create_directories(fixture.root / "keep", ignored);
  CHECK(WriteRawFile(fixture.root / "keep" / "inside.txt", "keep"));
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  fs::create_directories(outside, ignored);
  CHECK(WriteRawFile(outside / "secret.txt", "should not be copied"));

  std::string detail;
  nycdesk::Status status = nycdesk::session::detail::MoveTreeAcrossVolumes(
      fixture.utf8(), (fixture.root / "src").u8string(), (fixture.root / "dst").u8string(),
      &detail);
  CHECK(nycdesk::IsOk(status));
  CHECK_EQ(ReadRawFile(fixture.root / "dst" / "nested" / "two.txt"), std::string("two"));
  CHECK(!PathExists(fixture.root / "src"));

  fs::create_directories(fixture.root / "linked", ignored);
  CHECK(WriteRawFile(fixture.root / "linked" / "real.txt", "real"));
  CHECK(CreateDirectoryJunction(fixture.root / "linked" / "link-in", fixture.root / "keep"));
  CHECK(CreateDirectoryJunction(fixture.root / "linked" / "link-out", outside));
  detail.clear();
  status = nycdesk::session::detail::MoveTreeAcrossVolumes(
      fixture.utf8(), (fixture.root / "linked").u8string(), (fixture.root / "moved").u8string(),
      &detail);
  CHECK(status == nycdesk::Status::AccessDenied);
  CHECK(!PathExists(fixture.root / "moved" / "link-in"));
  CHECK(!PathExists(fixture.root / "moved" / "link-out"));
  CHECK(PathExists(fixture.root / "linked" / "real.txt"));
  CHECK_EQ(ReadRawFile(fixture.root / "keep" / "inside.txt"), std::string("keep"));
  CHECK_EQ(ReadRawFile(outside / "secret.txt"), std::string("should not be copied"));

  // 源本身就是目录链接：同样拒绝，不能把目标内容搬走再删掉。
  const fs::path source_link = fixture.root / "source-link";
  CHECK(CreateDirectoryJunction(source_link, fixture.root / "keep"));
  detail.clear();
  status = nycdesk::session::detail::MoveTreeAcrossVolumes(
      fixture.utf8(), source_link.u8string(), (fixture.root / "source-link-dst").u8string(),
      &detail);
  CHECK(status == nycdesk::Status::AccessDenied);
  CHECK(!PathExists(fixture.root / "source-link-dst"));
  CHECK(PathExists(source_link));
  CHECK_EQ(ReadRawFile(fixture.root / "keep" / "inside.txt"), std::string("keep"));

  // 根外文件链接拒绝；根内文件链接按目标内容复制（与 EnumerateTree 同一口径），
  // 删源时只删链接本身，目标文件还在。
  fs::create_directories(fixture.root / "files", ignored);
  CHECK(CreateFileLink(fixture.root / "files" / "escape.txt", outside / "secret.txt"));
  detail.clear();
  status = nycdesk::session::detail::MoveTreeAcrossVolumes(
      fixture.utf8(), (fixture.root / "files").u8string(),
      (fixture.root / "files-dst").u8string(), &detail);
  CHECK(status == nycdesk::Status::AccessDenied);
  CHECK(!PathExists(fixture.root / "files-dst" / "escape.txt"));
  CHECK(PathExists(fixture.root / "files" / "escape.txt"));

  fs::create_directories(fixture.root / "filelink-src", ignored);
  CHECK(CreateFileLink(fixture.root / "filelink-src" / "alias.txt", fixture.root / "a.txt"));
  detail.clear();
  status = nycdesk::session::detail::MoveTreeAcrossVolumes(
      fixture.utf8(), (fixture.root / "filelink-src").u8string(),
      (fixture.root / "filelink-dst").u8string(), &detail);
  CHECK(nycdesk::IsOk(status));
  CHECK_EQ(ReadRawFile(fixture.root / "filelink-dst" / "alias.txt"), std::string("12345"));
  CHECK(!nycdesk::test::IsLinkEntry(fixture.root / "filelink-dst" / "alias.txt"));
  CHECK(!PathExists(fixture.root / "filelink-src"));
  CHECK_EQ(ReadRawFile(fixture.root / "a.txt"), std::string("12345"));

  RemoveScratchDirectory(outside);
}

#if defined(_WIN32)
// NYCD-512：整机根（空 root）下的写操作要能到达任意盘符/目录，盘根本身必须受保护。
TEST(file_manager_whole_machine_operates_across_drive_roots) {
  Fixture fixture("file-manager-whole-machine");
  CHECK(fixture.ok);
  const std::string absolute = fs::weakly_canonical(fixture.root).u8string();
  CHECK(absolute.size() > 2 && absolute[1] == ':');
  const std::string drive = absolute.substr(0, 2);
  std::string relative = drive;
  for (std::size_t i = 2; i < absolute.size(); ++i) {
    relative.push_back(absolute[i] == '\\' ? '/' : absolute[i]);
  }
  FileManager manager("", true);

  FileMkdir mk = MakeMkdir(relative + "/newdir", false);
  FileMkdir mk_resp{};
  manager.OnMkdir(mk, &mk_resp);
  CHECK(mk_resp.ok);
  CHECK(fs::is_directory(fixture.root / "newdir"));

  FileRename rn = MakeRename(relative + "/a.txt", "renamed.txt");
  FileRename rn_resp{};
  manager.OnRename(rn, &rn_resp);
  CHECK(rn_resp.ok);
  CHECK_EQ(rn_resp.new_path, relative + "/renamed.txt");
  CHECK(PathExists(fixture.root / "renamed.txt"));

  FileMove mv = MakeMove(relative + "/renamed.txt", relative + "/sub/moved.txt");
  FileMove mv_resp{};
  manager.OnMove(mv, &mv_resp);
  CHECK(mv_resp.ok);
  CHECK(PathExists(fixture.root / "sub" / "moved.txt"));

  FileStat stat{};
  stat.paths = {relative + "/sub/moved.txt", relative + "/nope.txt"};
  stat.reply = false;
  FileStat stat_resp{};
  manager.OnStat(stat, &stat_resp);
  CHECK(stat_resp.ok);
  CHECK_EQ(stat_resp.stats.size(), static_cast<std::size_t>(2));
  CHECK(stat_resp.stats[0].exists);
  CHECK(!stat_resp.stats[1].exists);

  fs::create_directories(fixture.root / "copy-dest");
  FileCopyStart copy = MakeCopy("whole-copy", {relative + "/sub/moved.txt"},
                                relative + "/copy-dest", false, FileConflictPolicy::Fail);
  FileCopyStart copy_resp{};
  CHECK(manager.OnCopyStart(copy, &copy_resp));
  CHECK(copy_resp.ok);
  std::uint64_t now = 0;
  CopyRun run = RunCopy(manager, &now);
  CHECK(run.finished);
  CHECK(run.done.ok);
  CHECK_EQ(ReadRawFile(fixture.root / "copy-dest" / "moved.txt"), std::string("12345"));

  FileDelete del = MakeDelete(relative + "/copy-dest/moved.txt", false);
  FileDelete del_resp{};
  manager.OnDelete(del, &del_resp);
  CHECK(del_resp.ok);
  CHECK(!PathExists(fixture.root / "copy-dest" / "moved.txt"));

  // 跨卷移动退化路径在整机根下同样按"全部盘符"判根内（不因 root 为空而失败）。
  fs::create_directories(fixture.root / "mv-src");
  CHECK(WriteRawFile(fixture.root / "mv-src" / "one.txt", "one"));
  std::string detail;
  CHECK(nycdesk::IsOk(nycdesk::session::detail::MoveTreeAcrossVolumes(
      "", (fixture.root / "mv-src").u8string(), (fixture.root / "mv-dst").u8string(), &detail)));
  CHECK_EQ(ReadRawFile(fixture.root / "mv-dst" / "one.txt"), std::string("one"));
  CHECK(!PathExists(fixture.root / "mv-src"));

  // 盘根（如 C:）与虚拟根（.）不是普通目录：删除/改名/移动/复制/新建全部拒绝。
  FileDelete del_drive = MakeDelete(drive, true);
  FileDelete del_drive_resp{};
  manager.OnDelete(del_drive, &del_drive_resp);
  CHECK(!del_drive_resp.ok);
  CHECK_EQ(del_drive_resp.error_code, std::string("FILE_ACCESS_DENIED"));

  FileRename rn_drive = MakeRename(drive, "x");
  FileRename rn_drive_resp{};
  manager.OnRename(rn_drive, &rn_drive_resp);
  CHECK(!rn_drive_resp.ok);
  CHECK_EQ(rn_drive_resp.error_code, std::string("FILE_ACCESS_DENIED"));

  FileMove mv_drive = MakeMove(drive, drive + "/x");
  FileMove mv_drive_resp{};
  manager.OnMove(mv_drive, &mv_drive_resp);
  CHECK(!mv_drive_resp.ok);
  CHECK_EQ(mv_drive_resp.error_code, std::string("FILE_ACCESS_DENIED"));

  FileCopyStart copy_drive =
      MakeCopy("whole-copy-drive", {drive}, relative, true, FileConflictPolicy::Fail);
  FileCopyStart copy_drive_resp{};
  CHECK(!manager.OnCopyStart(copy_drive, &copy_drive_resp));
  CHECK(!copy_drive_resp.ok);
  CHECK(!manager.copy_active());

  FileMkdir mk_drive = MakeMkdir(drive, false);
  FileMkdir mk_drive_resp{};
  manager.OnMkdir(mk_drive, &mk_drive_resp);
  CHECK(!mk_drive_resp.ok);

  FileMkdir mk_virtual = MakeMkdir(".", false);
  FileMkdir mk_virtual_resp{};
  manager.OnMkdir(mk_virtual, &mk_virtual_resp);
  CHECK(!mk_virtual_resp.ok);
}
#endif

// 取消复制：第一项已经成功落盘、第二项还没开始时取消，绝不能把上一项删掉或记成失败。
TEST(file_manager_cancel_after_completed_item_keeps_finished_file) {
  Fixture fixture("file-manager-cancel-done");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  FileManager manager(fixture.utf8(), true);

  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-cancel", {"a.txt", "b.txt"}, "dest", false, FileConflictPolicy::Fail),
      &accepted));
  CHECK(accepted.ok);

  CopyRun run;
  bool cancelled = false;
  std::uint64_t now = 1000;
  for (int round = 0; round < 20 && manager.copy_active(); ++round) {
    now += 10;
    manager.PumpCopy(
        now, 4000,
        [&](const FileCopyProgress& progress) {
          run.progress.push_back(progress);
          if (!cancelled && progress.entries_done == 1) {
            cancelled = true;
            manager.CancelCopy(
                [&run](const FileCopyProgress& p) { run.progress.push_back(p); },
                [&run](const FileCopyDone& done) {
                  run.done = done;
                  run.finished = true;
                },
                now);
          }
        },
        [&run](const FileCopyDone& done) {
          run.done = done;
          run.finished = true;
        });
  }
  CHECK(run.finished);
  CHECK(cancelled);
  CHECK(!run.done.ok);
  CHECK(run.done.partial);
  CHECK_EQ(run.done.entries_done, static_cast<std::uint32_t>(1));
  CHECK(run.done.failures.empty());
  CHECK(!run.progress.empty());
  if (!run.progress.empty()) {
    CHECK_EQ(run.progress.back().current, std::string("a.txt"));
  }
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));
  CHECK(!PathExists(fixture.root / "dest" / "b.txt"));
}

// 取消在途文件：半成品目标必须删掉并记一条 copy cancelled，源文件不受影响。
TEST(file_manager_cancel_in_flight_removes_only_partial_file) {
  Fixture fixture("file-manager-cancel-partial");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  // 5 MiB > kCopyPumpBytes（4 MiB）：一次 PumpCopy 一定搬不完，取消时它确实在途。
  const std::string payload(5u * 1024u * 1024u, 'x');
  CHECK(WriteRawFile(fixture.root / "big.bin", payload));
  FileManager manager(fixture.utf8(), true);
  FileCopyStart accepted{};
  CHECK(manager.OnCopyStart(
      MakeCopy("copy-partial", {"big.bin"}, "dest", false, FileConflictPolicy::Fail),
      &accepted));
  CHECK(accepted.ok);

  CopyRun run;
  std::uint64_t now = 1000;
  manager.PumpCopy(
      now, 4000,
      [&run](const FileCopyProgress& progress) { run.progress.push_back(progress); },
      [&run](const FileCopyDone& done) {
        run.done = done;
        run.finished = true;
      });
  CHECK(manager.copy_active());
  CHECK(PathExists(fixture.root / "dest" / "big.bin"));
  manager.CancelCopy(
      [&run](const FileCopyProgress& progress) { run.progress.push_back(progress); },
      [&run](const FileCopyDone& done) {
        run.done = done;
        run.finished = true;
      },
      now + 10);
  CHECK(run.finished);
  CHECK(!run.done.ok);
  CHECK(run.done.partial);
  CHECK_EQ(run.done.entries_done, static_cast<std::uint32_t>(0));
  CHECK_EQ(run.done.failures.size(), static_cast<std::size_t>(1));
  if (!run.done.failures.empty()) {
    CHECK_EQ(run.done.failures[0].path, std::string("big.bin"));
    CHECK_EQ(run.done.failures[0].message, std::string("copy cancelled"));
  }
  CHECK(!PathExists(fixture.root / "dest" / "big.bin"));
  CHECK_EQ(ReadRawFile(fixture.root / "big.bin").size(), payload.size());
}

// 宿主在 peer_bye / 通道关闭出口直接 return，不会调 CancelCopy；析构必须兜底删掉在途
// 半成品，同时保留已经完成的条目。
TEST(file_manager_destructor_cleans_in_flight_partial) {
  Fixture fixture("file-manager-destructor-partial");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "dest", ignored);
  const std::string payload(5u * 1024u * 1024u, 'x');
  CHECK(WriteRawFile(fixture.root / "big.bin", payload));
  {
    FileManager manager(fixture.utf8(), true);
    FileCopyStart accepted{};
    CHECK(manager.OnCopyStart(
        MakeCopy("copy-dtor", {"a.txt", "big.bin"}, "dest", false, FileConflictPolicy::Fail),
        &accepted));
    CHECK(accepted.ok);
    CopyRun run;
    manager.PumpCopy(
        1000, 4000,
        [&run](const FileCopyProgress& progress) { run.progress.push_back(progress); },
        [&run](const FileCopyDone& done) {
          run.done = done;
          run.finished = true;
        });
    CHECK(manager.copy_active());
    CHECK(PathExists(fixture.root / "dest" / "a.txt"));
    CHECK(PathExists(fixture.root / "dest" / "big.bin"));
  }
  CHECK_EQ(ReadRawFile(fixture.root / "dest" / "a.txt"), std::string("12345"));
  CHECK(!PathExists(fixture.root / "dest" / "big.bin"));
  CHECK_EQ(ReadRawFile(fixture.root / "big.bin").size(), payload.size());
}

// ---------------------------------------------------------------------------
// 1000 个文件的复制（慢用例；报告写轮次）
// ---------------------------------------------------------------------------

TEST(file_manager_copy_1000_files_50_rounds) {
  Fixture fixture("file-manager-copy-1000");
  CHECK(fixture.ok);
  std::error_code ignored;
  fs::create_directories(fixture.root / "bulk", ignored);
  for (int index = 0; index < 1000; ++index) {
    char name[32];
    std::snprintf(name, sizeof(name), "f%04d.txt", index);
    CHECK(WriteRawFile(fixture.root / "bulk" / name, std::to_string(index)));
  }
  FileManager manager(fixture.utf8(), true);
  std::uint64_t now = 0;
  constexpr int kRounds = 50;
  int completed = 0;
  for (int round = 0; round < kRounds; ++round) {
    char dest[32];
    std::snprintf(dest, sizeof(dest), "out%02d", round);
    fs::create_directories(fixture.root / dest, ignored);
    FileCopyStart accepted{};
    CHECK(manager.OnCopyStart(
        MakeCopy("bulk-" + std::to_string(round), {"bulk"}, dest, true,
                 FileConflictPolicy::Fail),
        &accepted));
    CHECK(accepted.ok);
    CopyRun run = RunCopy(manager, &now);
    CHECK(run.finished);
    CHECK(run.done.ok);
    CHECK_EQ(run.done.entries_total, static_cast<std::uint32_t>(1001));  // 目录 + 1000 文件
    // 文件字节之和（目录计 0）：0..999 十进制长度 = 10*1 + 90*2 + 900*3。
    CHECK_EQ(run.done.bytes_total, static_cast<std::uint64_t>(2890));
    if (run.done.ok && run.done.entries_total == 1001) {
      ++completed;
    }
  }
  std::printf("  copy_1000 rounds=%d completed=%d\n", kRounds, completed);
  CHECK_EQ(completed, kRounds);
}
