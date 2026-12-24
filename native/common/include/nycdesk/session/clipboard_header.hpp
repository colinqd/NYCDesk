// 剪贴板图片头的纯解析：PNG IHDR 与 CF_DIB 的 BITMAPINFOHEADER。
//
// 为什么单独放 common：win_media 的 Describe 只读头、不整块复制（NYCD-351 N-05），
// 而「头里的字节怎么解释」是纯规则，必须能离线单测；平台层只负责 GlobalLock 把字节递进来。

#ifndef NYCDESK_SESSION_CLIPBOARD_HEADER_HPP_
#define NYCDESK_SESSION_CLIPBOARD_HEADER_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "nycdesk/common/endian.hpp"

namespace nycdesk {
namespace session {

// PNG：8 字节签名 + 4 字节长度 + 4 字节类型 + 4 字节宽 + 4 字节高。
// 只认第一个块就是 IHDR（长度 13）的合法头；签名或类型不对一律当「不是 PNG」。
inline bool PngDimensions(const std::uint8_t* data, std::size_t size, std::uint32_t* width,
                          std::uint32_t* height) {
  if (data == nullptr || width == nullptr || height == nullptr || size < 24) {
    return false;
  }
  static constexpr std::uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (std::memcmp(data, kSignature, sizeof(kSignature)) != 0) {
    return false;
  }
  if (std::memcmp(data + 12, "IHDR", 4) != 0) {
    return false;
  }
  if (ReadBe32(data + 8) != 13) {
    return false;
  }
  *width = ReadBe32(data + 16);
  *height = ReadBe32(data + 20);
  return true;
}

// CF_DIB：BITMAPINFOHEADER 的 biWidth/biHeight（负高度 = top-down）。
inline bool DibDimensions(const std::uint8_t* data, std::size_t size, std::uint32_t* width,
                          std::uint32_t* height) {
  if (data == nullptr || width == nullptr || height == nullptr || size < 40) {
    return false;
  }
  std::int32_t raw_width = 0;
  std::int32_t raw_height = 0;
  std::memcpy(&raw_width, data + 4, sizeof(raw_width));
  std::memcpy(&raw_height, data + 8, sizeof(raw_height));
  if (raw_width <= 0 || raw_height == 0) {
    return false;
  }
  *width = static_cast<std::uint32_t>(raw_width);
  *height = static_cast<std::uint32_t>(raw_height < 0 ? -raw_height : raw_height);
  return true;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIPBOARD_HEADER_HPP_
