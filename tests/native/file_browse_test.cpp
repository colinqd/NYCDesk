// 文件管理器（schema_rev 30，NYCD-234）：协议路径的归一、根内解析、目录分页与错误码翻译。
//
// 为什么单独一个套件：这一层是本功能的**安全边界**。`..` 逃逸与符号链接跳出在这里判，
// 而它们一旦漏掉一次，"看远端目录"就变成"看整台机器"。逃逸用例必须有存量（每条攻击串
// 一条断言），且**好输入也必须通过** —— 只断言"坏的被拒"的检查，在"什么都没实现"时
// 同样会绿（CREW 2026-11-27「没有坏东西」必须配「好东西存在」）。
//
// 夹具是真实目录：越界判定依赖 OS 的符号链接解析，mock 掉它就等于没验。

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/session/file_browse.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::session::BrowseFailure;
using nycdesk::session::BrowseListing;
using nycdesk::session::BrowsePathStatus;
using nycdesk::session::BrowseRelativeOf;
using nycdesk::session::BrowseRootScope;
using nycdesk::session::BrowseScopeContains;
using nycdesk::session::BrowseTarget;
using nycdesk::session::IsBrowseRootPath;
using nycdesk::session::ResolveBrowseRootScope;
using nycdesk::session::FileBrowser;
using nycdesk::session::ListBrowseDirectory;
using nycdesk::session::NormalizeBrowsePath;
using nycdesk::session::ResolveBrowseDirectory;
using nycdesk::session::ResolveBrowseFile;
using nycdesk::test::CreateDirectoryLink;
using nycdesk::test::RemoveScratchDirectory;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::WriteRawFile;

std::string Normalized(const std::string& input) {
  std::string out;
  if (NormalizeBrowsePath(input, &out) != BrowsePathStatus::Ok) {
    return std::string("<") + nycdesk::session::BrowsePathStatusName(
                                  NormalizeBrowsePath(input, &out)) +
           ">";
  }
  return out;
}

// 一棵固定的夹具树：a.txt(5B) / B.txt(3B) / sub/c.txt(1B) / zdir（空目录）。
struct Fixture : nycdesk::test::ScratchDirectory {
  Fixture() : ScratchDirectory("file-browse") {
    ok = nycdesk::test::PopulateFixtureTree(
        root,
        {{"a.txt", "12345"}, {"B.txt", "abc"}, {"c.txt", "x"}, {"sub/c.txt", "y"}},
        {"sub", "zdir"});
  }
};

}  // namespace

TEST(file_browse_normalize_accepts_good_paths) {
  // 好输入必须成立：否则"全部拒绝"的实现也能让逃逸用例全绿。
  CHECK_EQ(Normalized("."), std::string("."));
  CHECK_EQ(Normalized("./"), std::string("."));
  CHECK_EQ(Normalized("a"), std::string("a"));
  CHECK_EQ(Normalized("./a//b/"), std::string("a/b"));
  CHECK_EQ(Normalized("a/../b"), std::string("b"));
  CHECK_EQ(Normalized("a/b/.."), std::string("a"));
  CHECK_EQ(Normalized("中文目录/文件.txt"), std::string("中文目录/文件.txt"));
}

TEST(file_browse_normalize_rejects_escape_and_dodges) {
  std::string out;
  CHECK_EQ(NormalizeBrowsePath("..", &out), BrowsePathStatus::Escape);
  CHECK_EQ(NormalizeBrowsePath("../x", &out), BrowsePathStatus::Escape);
  CHECK_EQ(NormalizeBrowsePath("a/../../x", &out), BrowsePathStatus::Escape);
  // 绝对路径与"另一种分隔符"都是绕过 '/' 归一的入口，必须与逃逸分档（它们不是"用户上跳"）。
  CHECK_EQ(NormalizeBrowsePath("/etc/passwd", &out), BrowsePathStatus::Absolute);
  CHECK_EQ(NormalizeBrowsePath("C:/Windows", &out), BrowsePathStatus::IllegalChar);
  // `..\..\Windows` 按 '/' 切分只是一个普通名字，而 Windows 会把它当两级上跳 —— 这就是
  // 反斜杠必须被拒（而不是"顺便接受"）的理由。
  CHECK_EQ(NormalizeBrowsePath("..\\..\\Windows", &out), BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath("a\\b", &out), BrowsePathStatus::IllegalChar);
  // NTFS 数据流（file.txt:stream）与盘符共用冒号。
  CHECK_EQ(NormalizeBrowsePath("a.txt:stream", &out), BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath(std::string("a") + '\x01' + "b", &out),
           BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath("", &out), BrowsePathStatus::Empty);
}

// S-18：单段 255 只挡单个名字，总长也必须设上限；边界成对（4095 合法 / 4351 拒绝）。
TEST(file_browse_normalize_accepts_drive_prefix_only_at_head) {
  std::string out;
  CHECK_EQ(NormalizeBrowsePath("C:", &out, true), BrowsePathStatus::Ok);
  CHECK_EQ(out, std::string("C:"));
  CHECK_EQ(NormalizeBrowsePath("c:/Users//me", &out, true), BrowsePathStatus::Ok);
  CHECK_EQ(out, std::string("C:/Users/me"));
  CHECK_EQ(NormalizeBrowsePath("C:/../D:/x", &out, true), BrowsePathStatus::Ok);
  CHECK_EQ(out, std::string("D:/x"));
  CHECK_EQ(NormalizeBrowsePath("C:/..", &out, true), BrowsePathStatus::Ok);
  CHECK_EQ(out, std::string("."));
  // 冒号只允许首段盘符；NTFS 数据流与盘符相对写法（C:foo）仍然拒绝。
  CHECK_EQ(NormalizeBrowsePath("C:foo", &out, true), BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath("a.txt:stream", &out, true), BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath("C:/x:y", &out, true), BrowsePathStatus::IllegalChar);
  CHECK_EQ(NormalizeBrowsePath("a/../b", &out, true), BrowsePathStatus::Ok);
  CHECK_EQ(out, std::string("b"));
  CHECK(IsBrowseRootPath("."));
  CHECK(IsBrowseRootPath("C:"));
  CHECK(!IsBrowseRootPath("C:/"));
  CHECK(!IsBrowseRootPath("C:/Users"));
  CHECK(!IsBrowseRootPath("a"));
}

#if defined(_WIN32)
TEST(file_browse_whole_machine_lists_drives_and_enters_drive_roots) {
  const BrowseListing drives = ListBrowseDirectory("", ".", "");
  CHECK_EQ(drives.failure, BrowseFailure::None);
  CHECK_EQ(drives.path, std::string("."));
  CHECK(drives.root.empty());
  CHECK(!drives.entries.empty());
  for (const auto& entry : drives.entries) {
    CHECK(entry.is_dir);
    CHECK_EQ(entry.name.size(), static_cast<std::size_t>(2));
    CHECK_EQ(entry.name[1], ':');
  }
  // 盘根本身可解析为目录（file_get 指向它得到 IsDirectory，而不是被拒）。
  const std::string drive = drives.entries.empty() ? std::string() : drives.entries[0].name;
  CHECK(!drive.empty());
  if (!drive.empty()) {
    const BrowseTarget drive_root = ResolveBrowseDirectory("", drive);
    CHECK_EQ(drive_root.failure, BrowseFailure::None);
    CHECK(!drive_root.absolute.empty());
  }

  Fixture fixture;
  CHECK(fixture.ok);
  const fs::path final_root = fs::weakly_canonical(fixture.root);
  const std::string absolute = final_root.u8string();
  CHECK(absolute.size() > 2 && absolute[1] == ':');
  std::string relative = absolute.substr(0, 2);
  for (std::size_t i = 2; i < absolute.size(); ++i) {
    relative.push_back(absolute[i] == '\\' ? '/' : absolute[i]);
  }
  const BrowseListing listed = ListBrowseDirectory("", relative, "");
  CHECK_EQ(listed.failure, BrowseFailure::None);
  CHECK_EQ(listed.path, relative);
  CHECK_EQ(listed.entries.size(), static_cast<std::size_t>(5));
  // 显式根模式下 root 是允许根；整机根模式下没有单一根，root 为空。
  CHECK(listed.root.empty());
  const BrowseTarget file = ResolveBrowseFile("", relative + "/a.txt");
  CHECK_EQ(file.failure, BrowseFailure::None);
  CHECK_EQ(file.absolute, fs::weakly_canonical(fixture.root / "a.txt").u8string());

  // 虚拟根（此电脑）本身不是目录：不能当上传/复制落点，也不能取文件。
  CHECK_EQ(ResolveBrowseDirectory("", ".").failure, BrowseFailure::AccessDenied);
  CHECK_EQ(ResolveBrowseFile("", ".").failure, BrowseFailure::AccessDenied);
  // 非盘符首段拒绝；不存在的盘符 NotFound。
  CHECK_EQ(ResolveBrowseDirectory("", "Users").failure, BrowseFailure::AccessDenied);
  std::string missing_drive;
  for (char letter = 'A'; letter <= 'Z'; ++letter) {
    const std::string candidate = std::string(1, letter) + ":";
    bool present = false;
    for (const auto& entry : drives.entries) {
      if (entry.name == candidate) {
        present = true;
      }
    }
    if (!present) {
      missing_drive = candidate;
      break;
    }
  }
  if (!missing_drive.empty()) {
    CHECK_EQ(ResolveBrowseDirectory("", missing_drive + "/x").failure, BrowseFailure::NotFound);
  }

  // 剪贴板路径映射：整机根下把盘内绝对路径变成盘符相对路径。
  std::string relative_of_absolute;
  CHECK(BrowseRelativeOf("", fs::weakly_canonical(fixture.root / "a.txt").u8string(),
                         &relative_of_absolute));
  CHECK_EQ(relative_of_absolute, relative + "/a.txt");

  // 允许范围：整机根包含任意盘内路径；显式根只包含根内。
  nycdesk::session::BrowseRootScope whole_scope;
  CHECK_EQ(nycdesk::session::ResolveBrowseRootScope("", &whole_scope, nullptr),
           BrowseFailure::None);
  CHECK(whole_scope.whole_machine);
  CHECK(nycdesk::session::BrowseScopeContains(
      whole_scope, fs::weakly_canonical(fixture.root / "a.txt").u8string()));
  nycdesk::session::BrowseRootScope explicit_scope;
  CHECK_EQ(nycdesk::session::ResolveBrowseRootScope(fixture.utf8(), &explicit_scope, nullptr),
           BrowseFailure::None);
  CHECK(!explicit_scope.whole_machine);
  CHECK(nycdesk::session::BrowseScopeContains(
      explicit_scope, fs::weakly_canonical(fixture.root / "a.txt").u8string()));
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  CHECK(!nycdesk::session::BrowseScopeContains(
      explicit_scope, fs::weakly_canonical(outside).u8string()));
}
#endif

TEST(file_browse_normalize_rejects_overlong_total_path) {
  const std::string segment(255, 'a');
  std::string ok_path;
  for (int i = 0; i < 16; ++i) {
    if (i > 0) {
      ok_path.push_back('/');
    }
    ok_path += segment;
  }
  CHECK_EQ(ok_path.size(), static_cast<std::size_t>(4095));
  std::string out;
  CHECK_EQ(NormalizeBrowsePath(ok_path, &out), BrowsePathStatus::Ok);
  CHECK_EQ(out.size(), ok_path.size());

  std::string too_long = ok_path + "/" + segment;
  CHECK_EQ(NormalizeBrowsePath(too_long, &out), BrowsePathStatus::IllegalChar);
}

TEST(file_browse_list_reports_entries_and_sizes) {
  Fixture fixture;
  CHECK(fixture.ok);
  const BrowseListing listing = ListBrowseDirectory(fixture.utf8(), ".", "");
  CHECK_EQ(listing.failure, BrowseFailure::None);
  CHECK_EQ(listing.path, std::string("."));
  // 4 项：zdir + sub 两个目录在前，三个文件按名字（ASCII 折叠）在后。
  CHECK_EQ(listing.entries.size(), static_cast<std::size_t>(5));
  if (listing.entries.size() == 5) {
    CHECK_EQ(listing.entries[0].name, std::string("sub"));
    CHECK(listing.entries[0].is_dir);
    CHECK_EQ(listing.entries[0].size, static_cast<std::uint64_t>(0));
    CHECK_EQ(listing.entries[1].name, std::string("zdir"));
    CHECK(listing.entries[1].is_dir);
    CHECK_EQ(listing.entries[2].name, std::string("a.txt"));
    CHECK_EQ(listing.entries[2].size, static_cast<std::uint64_t>(5));
    CHECK(!listing.entries[2].is_dir);
    CHECK_EQ(listing.entries[3].name, std::string("B.txt"));
    CHECK_EQ(listing.entries[4].name, std::string("c.txt"));
  }
  CHECK(listing.next_page_token.empty());
  CHECK_EQ(listing.root, fs::weakly_canonical(fixture.root).u8string());

  const BrowseListing sub = ListBrowseDirectory(fixture.utf8(), "sub", "");
  CHECK_EQ(sub.failure, BrowseFailure::None);
  CHECK_EQ(sub.path, std::string("sub"));
  CHECK_EQ(sub.entries.size(), static_cast<std::size_t>(1));
  // 应答里的 root 是"允许的根"（不随子目录漂移），客户端据此显示当前在哪。
  CHECK_EQ(sub.root, fs::weakly_canonical(fixture.root).u8string());
}

TEST(file_browse_list_paginates_by_token) {
  Fixture fixture;
  CHECK(fixture.ok);
  std::size_t total = 0;
  std::string token;
  std::vector<std::string> names;
  for (int page = 0; page < 10; ++page) {
    const BrowseListing listing = ListBrowseDirectory(fixture.utf8(), ".", token, 2);
    CHECK_EQ(listing.failure, BrowseFailure::None);
    CHECK(listing.entries.size() <= 2);
    total += listing.entries.size();
    for (const auto& entry : listing.entries) {
      names.push_back(entry.name);
    }
    token = listing.next_page_token;
    if (token.empty()) {
      break;
    }
  }
  // 每一页都真的给出了项、且总量等于一次列完的结果（既不重复也不漏）。
  CHECK_EQ(total, static_cast<std::size_t>(5));
  CHECK_EQ(names.size(), static_cast<std::size_t>(5));
  // 越过末尾的 token 不是错误，只是"没有更多了"：客户端在最后一页之后还会再问一次。
  const BrowseListing beyond = ListBrowseDirectory(fixture.utf8(), ".", "99", 2);
  CHECK_EQ(beyond.failure, BrowseFailure::None);
  CHECK(beyond.entries.empty());
  CHECK(beyond.next_page_token.empty());
}

TEST(file_browse_list_failures_are_distinct) {
  Fixture fixture;
  CHECK(fixture.ok);
  const BrowseListing missing = ListBrowseDirectory(fixture.utf8(), "nope", "");
  CHECK_EQ(missing.failure, BrowseFailure::NotFound);
  // 目标存在但是文件：与"不存在"必须分开 —— 前者是客户端导航错了，后者是文件真没了。
  const BrowseListing file = ListBrowseDirectory(fixture.utf8(), "a.txt", "");
  CHECK_EQ(file.failure, BrowseFailure::NotDirectory);
  // 空根 = 整机根（默认）：不再是"拿不到主目录就拒绝"；Windows 列出盘符，POSIX 列出 "/"。
  const BrowseListing whole = ListBrowseDirectory("", ".", "");
  CHECK_EQ(whole.failure, BrowseFailure::None);
  CHECK_EQ(whole.path, std::string("."));
}

TEST(file_browse_resolve_file_and_directory) {
  Fixture fixture;
  CHECK(fixture.ok);
  const BrowseTarget file = ResolveBrowseFile(fixture.utf8(), "a.txt");
  CHECK_EQ(file.failure, BrowseFailure::None);
  CHECK_EQ(file.relative, std::string("a.txt"));
  CHECK_EQ(file.absolute, fs::weakly_canonical(fixture.root / "a.txt").u8string());
  CHECK_EQ(ResolveBrowseFile(fixture.utf8(), "sub").failure, BrowseFailure::IsDirectory);
  CHECK_EQ(ResolveBrowseFile(fixture.utf8(), "nope.txt").failure, BrowseFailure::NotFound);
  CHECK_EQ(ResolveBrowseDirectory(fixture.utf8(), "sub").failure, BrowseFailure::None);
  CHECK_EQ(ResolveBrowseDirectory(fixture.utf8(), "a.txt").failure, BrowseFailure::NotDirectory);
  // 词法逃逸：在接到根上之前就被判掉（这条不依赖任何符号链接）。
  CHECK_EQ(ResolveBrowseFile(fixture.utf8(), "../outside.txt").failure,
           BrowseFailure::AccessDenied);
}

TEST(file_browse_rejects_symlink_escape) {
  Fixture fixture;
  CHECK(fixture.ok);
  // 根外的一棵树：链接指向它，列表与下载都必须被拒。夹具用 sibling 目录而不是系统目录，
  // 这样"拒绝"只可能来自我们的边界检查，不会混进 OS 权限。
  const fs::path outside = fs::u8path(fixture.utf8() + "-outside");
  RemoveScratchDirectory(outside);
  std::error_code error;
  fs::create_directories(outside / "inner", error);
  CHECK(!error);
  CHECK(WriteRawFile(outside / "secret.txt", "should not be readable"));
  const fs::path link = fixture.root / "link";
  // 造不出坏输入就不能算验证过：这里必须硬失败。
  const bool linked = CreateDirectoryLink(link, outside);
  CHECK(linked);
  if (linked) {
    CHECK(fs::is_directory(link));
    CHECK_EQ(ResolveBrowseFile(fixture.utf8(), "link/secret.txt").failure,
             BrowseFailure::AccessDenied);
    // 直接列这个链接目录也必须被拒：否则界面就能"点进去"看根外的东西。
    CHECK_EQ(ListBrowseDirectory(fixture.utf8(), "link", "").failure,
             BrowseFailure::AccessDenied);
    CHECK_EQ(ResolveBrowseDirectory(fixture.utf8(), "link/inner").failure,
             BrowseFailure::AccessDenied);
    // 反方向：根内的普通子目录仍然可用（证明拒绝是边界检查，不是"什么都拒"）。
    CHECK_EQ(ResolveBrowseDirectory(fixture.utf8(), "sub").failure, BrowseFailure::None);
  }
  std::error_code ignored;
  fs::remove(link, ignored);
  RemoveScratchDirectory(fixture.root);
  RemoveScratchDirectory(outside);
}

TEST(file_browse_browser_translates_failures_to_error_codes) {
  Fixture fixture;
  CHECK(fixture.ok);
  // 未开启通道：两条请求都必须回 FILE_DENIED，并且一条文件字节都不发（OnGet 不返回路径）。
  const FileBrowser disabled(fixture.utf8(), false);
  nycdesk::protocol::FileList list_request{};
  list_request.path = ".";
  nycdesk::protocol::FileList list_response{};
  disabled.OnList(list_request, &list_response);
  CHECK_EQ(list_response.error_code,
           std::string(nycdesk::protocol::ErrorCodeName(nycdesk::protocol::ErrorCode::FileDenied)));
  std::string absolute;
  nycdesk::protocol::FileGet get_request{};
  get_request.path = "a.txt";
  nycdesk::protocol::FileGet get_response{};
  CHECK(!disabled.OnGet(get_request, &get_response, &absolute));
  CHECK_EQ(get_response.error_code,
           std::string(nycdesk::protocol::ErrorCodeName(nycdesk::protocol::ErrorCode::FileDenied)));

  const FileBrowser browser(fixture.utf8(), true);
  nycdesk::protocol::FileList response{};
  browser.OnList(list_request, &response);
  CHECK(response.error_code.empty());
  CHECK_EQ(response.entries.size(), static_cast<std::size_t>(5));
  CHECK(!response.root.empty());
  CHECK(browser.OnGet(get_request, &get_response, &absolute));
  CHECK(get_response.error_code.empty());
  CHECK_EQ(absolute, fs::weakly_canonical(fixture.root / "a.txt").u8string());
  // 目录当文件要：FILE_IS_DIRECTORY 对应的处置是"点进去"，与"文件不存在"完全不同。
  nycdesk::protocol::FileGet dir_request{};
  dir_request.path = "sub";
  nycdesk::protocol::FileGet dir_response{};
  CHECK(!browser.OnGet(dir_request, &dir_response, &absolute));
  CHECK_EQ(dir_response.error_code, std::string(nycdesk::protocol::ErrorCodeName(
                                       nycdesk::protocol::ErrorCode::FileIsDirectory)));
  nycdesk::protocol::FileGet escape_request{};
  escape_request.path = "../x";
  nycdesk::protocol::FileGet escape_response{};
  CHECK(!browser.OnGet(escape_request, &escape_response, &absolute));
  CHECK_EQ(escape_response.error_code, std::string(nycdesk::protocol::ErrorCodeName(
                                          nycdesk::protocol::ErrorCode::FileAccessDenied)));
}

TEST(file_browse_upload_target_uses_same_boundary) {
  Fixture fixture;
  CHECK(fixture.ok);
  const FileBrowser browser(fixture.utf8(), true);
  std::string absolute;
  nycdesk::protocol::FileRejectReason reason = nycdesk::protocol::FileRejectReason::NoSpace;
  std::string detail;
  // 空 target_dir = 老行为（落到接收端自己的目录），不算失败，也不该填路径。
  CHECK(browser.ResolveUploadTarget("", &absolute, &reason, &detail));
  CHECK(absolute.empty());
  CHECK(browser.ResolveUploadTarget("sub", &absolute, &reason, &detail));
  CHECK_EQ(absolute, fs::weakly_canonical(fixture.root / "sub").u8string());
  CHECK(browser.ResolveUploadTarget(".", &absolute, &reason, &detail));
  CHECK_EQ(absolute, fs::weakly_canonical(fixture.root).u8string());
  CHECK(!browser.ResolveUploadTarget("../elsewhere", &absolute, &reason, &detail));
  CHECK_EQ(reason, nycdesk::protocol::FileRejectReason::Denied);
  CHECK(!browser.ResolveUploadTarget("nope", &absolute, &reason, &detail));
  CHECK_EQ(reason, nycdesk::protocol::FileRejectReason::Denied);
  // 未开启通道时，带 target_dir 的上传必须被拒（不能"传进来但落到默认目录"）。
  const FileBrowser disabled(fixture.utf8(), false);
  CHECK(!disabled.ResolveUploadTarget("sub", &absolute, &reason, &detail));
}
