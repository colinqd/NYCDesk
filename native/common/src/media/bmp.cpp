// BMP 读写实现。刻意与 tests/hil/gcad0/probe/bmp_io.hpp 使用不同结构：
// 探针那份是 Windows 专用（CreateFileW），这里只依赖 platform/file_ops 的头文件，
// 平台层与 MinGW 单测都要能编同一份源码。

#include "nycdesk/media/bmp.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

#include "nycdesk/platform/file_ops.hpp"

namespace nycdesk {
namespace media {
namespace {

constexpr std::size_t kFileHeaderBytes = 14;
constexpr std::size_t kInfoHeaderBytes = 40;
constexpr std::size_t kBmpHeaderBytes = kFileHeaderBytes + kInfoHeaderBytes;
// 尺寸上限（NYCD-350 F-05）：头里的宽高是 32 位有符号数，直接参与 `width * bpp + 31`
// 会在 uint32 里回绕（row_bytes 变成 0/很小 → required 校验被绕过 → 越界读/巨额分配）。
// 8K 屏也只有 7680×4320，32768 与 2^28 像素给足余量，同时让后续所有乘法留在 64 位安全区。
constexpr std::uint64_t kMaxBmpDimension = 32768;
constexpr std::uint64_t kMaxBmpPixels = 1u << 28;

std::uint16_t GetU16(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[0]) |
                                    static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8u));
}

std::uint32_t GetU32(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8u) |
         (static_cast<std::uint32_t>(bytes[2]) << 16u) |
         (static_cast<std::uint32_t>(bytes[3]) << 24u);
}

std::int32_t GetI32(const std::uint8_t* bytes) noexcept {
  return static_cast<std::int32_t>(GetU32(bytes));
}

void PutU16(std::uint8_t* bytes, std::uint16_t value) noexcept {
  bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void PutU32(std::uint8_t* bytes, std::uint32_t value) noexcept {
  bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
  bytes[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
  bytes[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

// 读整个文件。失败原因**原样上抛**（NotFound / AccessDenied / Busy / IoError）：
// 旧实现把任何打开失败都写成 NotFound，于是「没有读权限」与「路径写错」在日志里
// 长得一模一样，排障方向完全相反（NYCD-86）。
Status ReadWholeFile(const std::string& path, std::vector<std::uint8_t>* out) {
  std::FILE* file = nullptr;
  std::uint64_t length = 0;
  const Status opened = platform::OpenFile(path, platform::FileOpenMode::Read, &file, &length);
  if (!IsOk(opened)) {
    return opened;
  }
  if (length == 0 || length > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    std::fclose(file);
    return length == 0 ? Status::IoError : Status::InvalidArgument;
  }
  out->resize(static_cast<std::size_t>(length));
  const std::size_t got = std::fread(out->data(), 1, out->size(), file);
  std::fclose(file);
  if (got != out->size()) {
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace

Status ReadBmpBgra32(const std::string& path, std::vector<std::uint8_t>* bgra, int* width,
                     int* height) {
  if (bgra == nullptr || width == nullptr || height == nullptr) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> file;
  const Status read = ReadWholeFile(path, &file);
  if (!IsOk(read)) {
    return read;
  }
  if (file.size() < kBmpHeaderBytes || file[0] != 'B' || file[1] != 'M') {
    return Status::InvalidArgument;
  }

  const std::uint32_t pixel_offset = GetU32(file.data() + 10);
  const std::uint32_t info_bytes = GetU32(file.data() + 14);
  const std::int32_t bmp_width = GetI32(file.data() + 18);
  const std::int32_t bmp_height = GetI32(file.data() + 22);
  const std::uint16_t planes = GetU16(file.data() + 26);
  const std::uint16_t bits_per_pixel = GetU16(file.data() + 28);
  const std::uint32_t compression = GetU32(file.data() + 30);
  if (info_bytes < kInfoHeaderBytes || planes != 1 || compression != 0 ||
      (bits_per_pixel != 24 && bits_per_pixel != 32) || bmp_width <= 0 || bmp_height == 0 ||
      bmp_height == std::numeric_limits<std::int32_t>::min()) {
    return Status::InvalidArgument;
  }

  // 全部用 64 位算：bmp_height == INT32_MIN 的取负、width * bpp 的回绕都在这里消失。
  const bool top_down = bmp_height < 0;
  const std::uint64_t rows =
      top_down ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(bmp_height))
               : static_cast<std::uint64_t>(bmp_height);
  const std::uint64_t pixel_width = static_cast<std::uint64_t>(bmp_width);
  if (pixel_width > kMaxBmpDimension || rows > kMaxBmpDimension ||
      pixel_width * rows > kMaxBmpPixels) {
    return Status::InvalidArgument;
  }
  const std::uint64_t row_bytes = ((pixel_width * bits_per_pixel + 31u) / 32u) * 4u;
  const std::uint64_t required =
      static_cast<std::uint64_t>(pixel_offset) + row_bytes * rows;
  if (required > static_cast<std::uint64_t>(file.size())) {
    return Status::InvalidArgument;
  }

  bgra->assign(static_cast<std::size_t>(pixel_width * rows * 4u), 0xFF);
  const std::uint32_t bytes_per_pixel = bits_per_pixel / 8u;
  for (std::uint64_t row = 0; row < rows; ++row) {
    const std::uint64_t source_row = top_down ? row : (rows - 1u - row);
    const std::uint8_t* source =
        file.data() + pixel_offset + static_cast<std::size_t>(source_row * row_bytes);
    std::uint8_t* target =
        bgra->data() + static_cast<std::size_t>(row * pixel_width * 4u);
    for (std::int32_t col = 0; col < bmp_width; ++col) {
      const std::uint8_t* pixel = source + static_cast<std::size_t>(col) * bytes_per_pixel;
      target[col * 4 + 0] = pixel[0];
      target[col * 4 + 1] = pixel[1];
      target[col * 4 + 2] = pixel[2];
      target[col * 4 + 3] = 0xFF;
    }
  }
  *width = static_cast<int>(bmp_width);
  *height = static_cast<int>(rows);
  return Status::Ok;
}

Status WriteBmpBgra32(const std::string& path, const std::vector<std::uint8_t>& bgra, int width,
                      int height) {
  if (width <= 0 || height <= 0) {
    return Status::InvalidArgument;
  }
  const std::uint64_t image_bytes = static_cast<std::uint64_t>(width) * 4u *
                                    static_cast<std::uint64_t>(height);
  if (image_bytes > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max() - 54u) ||
      bgra.size() < image_bytes) {
    return Status::InvalidArgument;
  }

  std::uint8_t header[kBmpHeaderBytes];
  std::memset(header, 0, sizeof(header));
  header[0] = 'B';
  header[1] = 'M';
  PutU32(header + 2, static_cast<std::uint32_t>(kBmpHeaderBytes + image_bytes));
  PutU32(header + 10, static_cast<std::uint32_t>(kBmpHeaderBytes));
  PutU32(header + 14, static_cast<std::uint32_t>(kInfoHeaderBytes));
  PutU32(header + 18, static_cast<std::uint32_t>(width));
  PutU32(header + 22, static_cast<std::uint32_t>(-height));  // 负高度 = top-down
  PutU16(header + 26, 1);
  PutU16(header + 28, 32);
  PutU32(header + 30, 0);  // BI_RGB
  PutU32(header + 34, static_cast<std::uint32_t>(image_bytes));

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    return Status::IoError;
  }
  file.write(reinterpret_cast<const char*>(header), static_cast<std::streamsize>(sizeof(header)));
  file.write(reinterpret_cast<const char*>(bgra.data()),
             static_cast<std::streamsize>(image_bytes));
  if (!file) {
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
