// BMP 读取的失败原因：**打不开**与**不存在**是两件事。
//
// 为什么单独有这个套件（NYCD-86）：ReadWholeFile 曾把所有打开失败都报成
// `Status::NotFound`，于是「这张图没有读权限」「这张图正被别的进程占用」在日志里
// 长得和「路径写错了」一模一样，排障方向完全相反。用例钉住的是**原因**，
// 不是「失败与否」——所以成功路径（roundtrip）也在这里留一条，避免
// 「一条输出都没有」被当成「不再报 NotFound」。

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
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

void PutU16(std::vector<std::uint8_t>* bytes, std::size_t offset, std::uint16_t value) {
  (*bytes)[offset] = static_cast<std::uint8_t>(value & 0xFFu);
  (*bytes)[offset + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void PutU32(std::vector<std::uint8_t>* bytes, std::size_t offset, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    (*bytes)[offset + static_cast<std::size_t>(shift / 8)] =
        static_cast<std::uint8_t>((value >> shift) & 0xFFu);
  }
}

// 手拼一份 BMP：畸形头用例要能逐字段改坏，而 WriteBmpBgra32 只会写合法头。
std::vector<std::uint8_t> MakeBmp(std::int32_t width, std::int32_t height, std::uint16_t bpp,
                                  std::uint32_t info_bytes, std::uint16_t planes,
                                  std::uint32_t compression, std::uint32_t pixel_offset,
                                  std::size_t payload_bytes) {
  std::vector<std::uint8_t> bytes(54, 0);
  bytes[0] = 'B';
  bytes[1] = 'M';
  PutU32(&bytes, 2, static_cast<std::uint32_t>(54 + payload_bytes));
  PutU32(&bytes, 10, pixel_offset);
  PutU32(&bytes, 14, info_bytes);
  PutU32(&bytes, 18, static_cast<std::uint32_t>(width));
  PutU32(&bytes, 22, static_cast<std::uint32_t>(height));
  PutU16(&bytes, 26, planes);
  PutU16(&bytes, 28, bpp);
  PutU32(&bytes, 30, compression);
  PutU32(&bytes, 34, static_cast<std::uint32_t>(payload_bytes));
  bytes.resize(54 + payload_bytes, 0x7F);
  return bytes;
}

Status ReadBytesAsBmp(const fs::path& directory, const std::vector<std::uint8_t>& bytes,
                      std::vector<std::uint8_t>* pixels, int* width, int* height) {
  const fs::path path = directory / "crafted.bmp";
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  output.close();
  return ReadBmpBgra32(path.u8string(), pixels, width, height);
}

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
  const nycdesk::test::ScratchFile scratch("bmp-garbage", "garbage.bmp", "not a bitmap at all");
  CHECK(scratch.ok());

  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBmpBgra32(scratch.path().u8string(), &pixels, &width, &height),
           Status::InvalidArgument);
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

// 畸形头边界（NYCD-350 F-16③）：旧用例只覆盖「缺文件 / 非 BMP / 不可读」，任何一条
// 头字段校验被删掉都不会变红。这里逐字段改坏一份本来合法的 2x2 32bpp BMP，并保留
// 一条合法正对照 —— 否则「全部返回 InvalidArgument」也能让反例全绿。
TEST(media_bmp_malformed_headers_are_invalid_argument) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-malformed");
  CHECK(!directory.empty());
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;

  // 正对照：同一份手拼头（2x2 32bpp top-down，payload 16 字节）必须读得通。
  const std::vector<std::uint8_t> valid = MakeBmp(2, -2, 32, 40, 1, 0, 54, 16);
  CHECK_EQ(ReadBytesAsBmp(directory, valid, &pixels, &width, &height), Status::Ok);
  CHECK_EQ(width, 2);
  CHECK_EQ(height, 2);
  CHECK_EQ(pixels.size(), static_cast<std::size_t>(16));

  struct Case {
    const char* name;
    std::vector<std::uint8_t> bytes;
  };
  std::vector<Case> cases;
  cases.push_back({"truncated-header", std::vector<std::uint8_t>{'B', 'M', 0, 0, 0, 0, 0, 0, 0, 0}});
  cases.push_back({"info-header-too-small", MakeBmp(2, -2, 32, 12, 1, 0, 54, 16)});
  cases.push_back({"planes-not-one", MakeBmp(2, -2, 32, 40, 2, 0, 54, 16)});
  cases.push_back({"compressed", MakeBmp(2, -2, 32, 40, 1, 1, 54, 16)});
  cases.push_back({"bpp-8", MakeBmp(2, -2, 8, 40, 1, 0, 54, 16)});
  cases.push_back({"bpp-16", MakeBmp(2, -2, 16, 40, 1, 0, 54, 16)});
  cases.push_back({"width-zero", MakeBmp(0, -2, 32, 40, 1, 0, 54, 16)});
  cases.push_back({"width-negative", MakeBmp(-2, -2, 32, 40, 1, 0, 54, 16)});
  cases.push_back({"height-zero", MakeBmp(2, 0, 32, 40, 1, 0, 54, 16)});
  cases.push_back({"pixel-data-truncated", MakeBmp(4, -4, 32, 40, 1, 0, 54, 10)});
  cases.push_back({"pixel-offset-past-eof", MakeBmp(2, -2, 32, 40, 1, 0, 4096, 16)});
  // NYCD-350 F-05：32 位算术溢出/UB。宽 0x08000001 时 `width * 32 + 31` 在 uint32 里
  // 回绕成 63 → row_bytes=4，required 校验被绕过；旧实现随后按 134M 列越界读并分配 512 MB。
  cases.push_back({"width-row-bytes-overflow", MakeBmp(0x08000001, -1, 32, 40, 1, 0, 54, 4)});
  // 高度 INT32_MIN：旧实现 `-bmp_height` 是有符号溢出 UB。
  cases.push_back({"height-int32-min",
                   MakeBmp(2, std::numeric_limits<std::int32_t>::min(), 32, 40, 1, 0, 54, 16)});
  // 尺寸/像素数上限：合法头但超出防御上限，必须在分配之前拒掉。
  cases.push_back({"width-over-limit", MakeBmp(32769, -1, 32, 40, 1, 0, 54, 4)});
  cases.push_back({"pixel-count-over-limit", MakeBmp(32768, -32768, 32, 40, 1, 0, 54, 4)});
  for (const Case& item : cases) {
    pixels.assign(1, 0xEE);
    width = -1;
    height = -1;
    const Status status = ReadBytesAsBmp(directory, item.bytes, &pixels, &width, &height);
    if (status != Status::InvalidArgument) {
      std::fprintf(stderr, "  case %s: status=%s\n", item.name, nycdesk::StatusName(status));
    }
    CHECK_EQ(status, Status::InvalidArgument);
  }
  nycdesk::test::RemoveScratchDirectory(directory);
}

// 24bpp 自底向上 + 行尾 4 字节对齐：现有 roundtrip 只走 32bpp top-down，这条把另一条
// 解码分支（3 字节像素、行填充、上下翻转）钉住 —— 翻转写反的表现是画面上下颠倒。
TEST(media_bmp_24bpp_bottom_up_rows_are_flipped_and_padded) {
  const fs::path directory = nycdesk::test::MakeScratchDirectory("bmp-24bpp");
  CHECK(!directory.empty());
  // 2x2、24bpp：每行 6 字节 + 2 字节填充 = 8 字节。文件里先存最下面一行。
  std::vector<std::uint8_t> bytes = MakeBmp(2, 2, 24, 40, 1, 0, 54, 16);
  // 文件第 0 行（画面底行）：左蓝 (B=255,G=0,R=0)、右白 (255,255,255)、填充 0xAA 0xBB。
  const std::uint8_t bottom_row[8] = {255, 0, 0, 255, 255, 255, 0xAA, 0xBB};
  // 文件第 1 行（画面顶行）：左红 (B=0,G=0,R=255)、右绿 (B=0,G=255,R=0)、填充 0xCC 0xDD。
  const std::uint8_t top_row[8] = {0, 0, 255, 0, 255, 0, 0xCC, 0xDD};
  for (std::size_t index = 0; index < 8; ++index) {
    bytes[54 + index] = bottom_row[index];
    bytes[54 + 8 + index] = top_row[index];
  }
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBytesAsBmp(directory, bytes, &pixels, &width, &height), Status::Ok);
  CHECK_EQ(width, 2);
  CHECK_EQ(height, 2);
  const std::vector<std::uint8_t> expected = {
      0, 0, 255, 255,    // 顶行左：红
      0, 255, 0, 255,    // 顶行右：绿
      255, 0, 0, 255,    // 底行左：蓝
      255, 255, 255, 255 // 底行右：白
  };
  CHECK(pixels == expected);
  nycdesk::test::RemoveScratchDirectory(directory);
}
