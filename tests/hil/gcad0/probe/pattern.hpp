#pragma once

// 探针共用的「按帧号生成运动图案」实现（header-only，纯 C++，无 Windows 依赖）。
//
// 为什么抽出来：编码探针与解码探针必须用**逐像素同源**的参考帧，否则 PSNR/SSIM 的
// 误差里混进了「两边图案不一样」的噪声。任何一处改图案都要同时影响编码与解码，
// 所以只允许改这个文件，不允许在探针里各写一份。
//
// 图案构成（与 P1-5 首版探针逐字节一致）：
//   1. 背景：B 随 x、G 随 y 的线性渐变，R 固定 64；
//   2. 三个固定色块（红/绿/蓝）覆盖大块平坦区；
//   3. 5×7 点阵文字 "NYC" 制造高频；
//   4. 按 frame_index 水平移动的色块 + 上下白边，制造局部运动。
//
// 尺寸要求：width/height > 0 且为偶数（NV12 与解码输出对齐都要求偶数）。
// 非法参数返回 false，且不修改 out。

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {
namespace hil_probe {

namespace detail {

inline void FillRect(std::vector<std::uint8_t>* bgra, int image_width, int image_height, int x, int y,
                     int width, int height, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  const int x0 = std::max(0, x);
  const int y0 = std::max(0, y);
  const int x1 = std::min(image_width, x + width);
  const int y1 = std::min(image_height, y + height);
  for (int row = y0; row < y1; ++row) {
    std::uint8_t* line = bgra->data() + static_cast<std::size_t>(row) * image_width * 4u;
    for (int col = x0; col < x1; ++col) {
      std::uint8_t* pixel = line + col * 4;
      pixel[3] = 0xFF;
      pixel[2] = r;
      pixel[1] = g;
      pixel[0] = b;
    }
  }
}

// 5×7 点阵（每行低 5 位，bit4 在左），只放 N / Y / C 三个字母。
inline const std::uint8_t (&NycFont())[3][7] {
  static const std::uint8_t font[3][7] = {
      {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11},  // N
      {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04},  // Y
      {0x0F, 0x10, 0x10, 0x10, 0x10, 0x10, 0x0F},  // C
  };
  return font;
}

inline void DrawTextNyc(std::vector<std::uint8_t>* bgra, int width, int height, int origin_x,
                        int origin_y, int scale) {
  if (scale < 1) {
    scale = 1;
  }
  const auto& font = NycFont();
  for (int letter = 0; letter < 3; ++letter) {
    for (int row = 0; row < 7; ++row) {
      for (int col = 0; col < 5; ++col) {
        if ((font[letter][row] & (1u << (4 - col))) == 0) {
          continue;
        }
        FillRect(bgra, width, height, origin_x + (letter * 6 + col) * scale, origin_y + row * scale,
                 scale, scale, 0xFF, 0xFF, 0xFF);
      }
    }
  }
}

// 背景（固定图案，不含运动色块）；同时供 --make-bmp 使用。
inline void DrawBackground(std::vector<std::uint8_t>* bgra, int width, int height) {
  const int denom_x = std::max(1, width - 1);
  const int denom_y = std::max(1, height - 1);
  for (int row = 0; row < height; ++row) {
    std::uint8_t* line = bgra->data() + static_cast<std::size_t>(row) * width * 4u;
    for (int col = 0; col < width; ++col) {
      line[col * 4 + 0] = static_cast<std::uint8_t>(32 + col * 180 / denom_x);  // B
      line[col * 4 + 1] = static_cast<std::uint8_t>(32 + row * 180 / denom_y);  // G
      line[col * 4 + 2] = 64;                                                  // R
      line[col * 4 + 3] = 0xFF;
    }
  }
  const int block = std::max(24, std::min(width, height) / 6);
  FillRect(bgra, width, height, width / 12, height / 12, block * 2, block, 0x30, 0x30, 0xE0);
  FillRect(bgra, width, height, width - width / 12 - block * 2, height / 10, block * 2, block, 0x30,
           0xD0, 0x30);
  FillRect(bgra, width, height, width / 8, height - height / 4, block * 3, block, 0xE0, 0x60, 0x20);
  const int scale = std::max(2, std::min(width / 60, height / 40));
  DrawTextNyc(bgra, width, height, width / 3, height / 3, scale);
}

}  // namespace detail

// 生成固定背景（不含运动块）。宽度/高度必须为正偶数。
inline bool MakePatternBackground(int width, int height, std::vector<std::uint8_t>* bgra) {
  if (bgra == nullptr || width <= 0 || height <= 0 || (width & 1) != 0 || (height & 1) != 0) {
    return false;
  }
  bgra->assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0xFF);
  detail::DrawBackground(bgra, width, height);
  return true;
}

// 生成第 frame_index 帧：背景 + 水平移动色块。
// frame_index < 0 按 0 处理；越界由内部取模，调用方不需要预判。
inline bool MakePatternFrame(int width, int height, int frame_index, std::vector<std::uint8_t>* bgra) {
  if (!MakePatternBackground(width, height, bgra)) {
    return false;
  }
  if (frame_index < 0) {
    frame_index = 0;
  }
  const int block_w = std::max(16, std::min(width / 4, 320));
  const int block_h = std::max(16, std::min(height / 4, 200));
  const int span = std::max(1, width - block_w);
  const int x = (frame_index * 16) % span;
  const int y = std::max(0, (height - block_h) / 2);
  const std::uint8_t blue = static_cast<std::uint8_t>((frame_index * 7) % 200 + 40);
  detail::FillRect(bgra, width, height, x, y, block_w, block_h, blue,
                   static_cast<std::uint8_t>(255 - blue), 0xF0);
  // 白色边框让运动边缘更锐利（编码器对高频敏感，能确认每帧真的变了）。
  detail::FillRect(bgra, width, height, x, y, block_w, 2, 0xFF, 0xFF, 0xFF);
  detail::FillRect(bgra, width, height, x, y + block_h - 2, block_w, 2, 0xFF, 0xFF, 0xFF);
  return true;
}

}  // namespace hil_probe
}  // namespace nycdesk
