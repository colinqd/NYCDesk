// BMP 读取的失败原因：**打不开**与**不存在**是两件事。
//
// 为什么单独有这个套件（NYCD-86）：ReadWholeFile 曾把所有打开失败都报成
// `Status::NotFound`，于是「这张图没有读权限」「这张图正被别的进程占用」在日志里
// 长得和「路径写错了」一模一样，排障方向完全相反。用例钉住的是**原因**，
// 不是「失败与否」——所以成功路径（roundtrip）也在这里留一条，避免
// 「一条输出都没有」被当成「不再报 NotFound」。

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/media/bmp.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::Status;
using nycdesk::media::ReadBmpBgra32;
using nycdesk::media::WriteBmpBgra32;

std::string BmpPath(const fs::path& directory) { return (directory / "frame.bmp").u8string(); }

}  // namespace

TEST(media_bmp_missing_file_is_not_found) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-missing");
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBmpBgra32((directory / "absent.bmp").u8string(), &pixels, &width, &height),
           Status::NotFound);
  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(media_bmp_roundtrip_still_works) {
  // 「不再报 NotFound」这条断言必须配一条「读得通」的证据：只有一个永远失败的版本
  // 也能让上一条用例变绿（CREW 2026-11-27「没有坏东西」的断言要配「好东西存在」）。
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-roundtrip");
  // 逐像素的 BGR 随机（alpha 固定 0xFF）：读回时 alpha 一律被补成 0xFF，
  // 夹具里放别的值会让「读得通」这条断言依赖一个产品并不保证的透明度约定。
  std::vector<std::uint8_t> source(4u * 3u * 4u);
  for (std::size_t pixel = 0; pixel < 12u; ++pixel) {
    for (std::size_t channel = 0; channel < 3u; ++channel) {
      source[pixel * 4u + channel] = static_cast<std::uint8_t>((pixel * 37u + channel * 11u) & 0xFFu);
    }
    source[pixel * 4u + 3u] = 0xFFu;
  }
  const std::string path = BmpPath(directory);
  CHECK_EQ(WriteBmpBgra32(path, source, 4, 3), Status::Ok);

  std::vector<std::uint8_t> loaded;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBmpBgra32(path, &loaded, &width, &height), Status::Ok);
  CHECK_EQ(width, 4);
  CHECK_EQ(height, 3);
  CHECK_EQ(loaded.size(), source.size());
  CHECK(loaded == source);
  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(media_bmp_non_bmp_content_is_invalid_argument) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-garbage");
  const fs::path path = directory / "garbage.bmp";
  CHECK(nycdesk::test::WriteRawFile(path, "not a bitmap at all"));

  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBmpBgra32(path.u8string(), &pixels, &width, &height), Status::InvalidArgument);
  nycdesk::test::RemoveScratchDirectory(directory);
}

// 打不开的文件**必须报打开失败的原因**，绝不能报「不存在」。
// 两个平台能构造的「打不开」不是同一种（Windows 可以用独占句柄，POSIX 只能靠权限位），
// 所以期望值按平台分开写，但断言是同一条：**不是 NotFound**。
// 旧实现两个平台都是 NotFound（这条用例在改之前两侧都红）。
TEST(media_bmp_unreadable_file_is_not_not_found) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-unreadable");
  const std::string path = BmpPath(directory);
  CHECK_EQ(WriteBmpBgra32(path, std::vector<std::uint8_t>(4u * 4u * 4u, 0x33), 4, 4),
           Status::Ok);

  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  Status status = Status::Ok;
#if defined(_WIN32)
  {
    const nycdesk::test::ExclusiveFileLock lock(fs::u8path(path));
    CHECK(lock.ok());
    status = ReadBmpBgra32(path, &pixels, &width, &height);
  }
  // 独占句柄 = 内核拒绝一切别的打开 → 「被占用」。不是「不存在」。
  CHECK_EQ(status, Status::Busy);
#else
  {
    // POSIX 没有强制锁，只能靠权限位：000 让 open(2) 拿到 EACCES。
    const nycdesk::test::ScopedPermissions locked(fs::u8path(path), fs::perms::none);
    CHECK(locked.ok());
    status = ReadBmpBgra32(path, &pixels, &width, &height);
  }
  CHECK_EQ(status, Status::AccessDenied);
#endif
  nycdesk::test::RemoveScratchDirectory(directory);
}
