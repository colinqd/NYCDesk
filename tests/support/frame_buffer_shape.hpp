// 「一块内部 buffer + 一帧的几何」这一层，假捕获后端共用一份（NYCD-135）。
//
// 为什么抽：tests/support 里的假捕获后端各自把「`*out = FrameBuffer{}` 之后六行字段赋值」
// 与「Release / EnumerateDisplays / Shutdown 三个 override」各抄了一遍 —— dup 门禁的头号
// 重复块（154 token，抽掉赋值之后剩下的那段仍有 93 token）。这些行不含任何后端自己的判断：
// 形状只由「宽、高、stride」决定，三个 override 与后端无关。
//
// 各后端**自己的**语义一件都不在这里：黑帧数、stall、fail_status、acquires 计数都属于
// 各自的 Acquire，本文件不认识它们。
//
// 为什么 override 走基类而赋值走自由函数：三个 override 的**签名**本身就在两份假后端里
// 逐字重复，抽成自由函数之后调用点仍然逐字重复 —— 那正是 dup 门禁数的东西。而赋值只在
// Acquire 里出现一次，一个 inline 函数就够，不必把它也塞进基类。
//
// 为什么 buffer 收非常量引用：FrameBuffer::data 是 `std::uint8_t*`，而 Release 之后
// 后端仍要往同一块内存里画下一帧 —— 这条路径本来就是可写的。

#ifndef NYCDESK_TESTS_FRAME_BUFFER_SHAPE_HPP_
#define NYCDESK_TESTS_FRAME_BUFFER_SHAPE_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace test {

// 把 buffer 整块挂成 BGRA8 帧。字段顺序与取值逐字等于原来两份 Acquire 里的那段赋值。
inline void AttachBuffer(media::FrameBuffer* out, std::vector<std::uint8_t>& buffer,
                         std::uint16_t width, std::uint16_t height, std::uint32_t stride) {
  *out = media::FrameBuffer{};
  out->data = buffer.data();
  out->capacity = buffer.size();
  out->size = buffer.size();
  out->width = width;
  out->height = height;
  out->stride = stride;
  out->format = PixelFmt::BGRA8;
}

// 把 buffer 挂成一帧 BGRA8 并返回：测试里「FrameBuffer frame{} + AttachBuffer + return」
// 这段尾巴在 viewer_contract_test 与 camera_occlusion_test 各写一遍就是 dup 门禁数的
// 重复块（NYCD-446）。
inline media::FrameBuffer MakeBgraFrame(std::vector<std::uint8_t>& buffer, std::uint16_t width,
                                        std::uint16_t height) {
  media::FrameBuffer frame{};
  AttachBuffer(&frame, buffer, width, height, static_cast<std::uint32_t>(width) * 4u);
  return frame;
}

// 8px 棋盘（一半像素 luma 0、一半 255）填进一块 BGRA8 buffer：两份假捕获后端都要一帧
// "合法、有内容、不会被判黑"的画面，各写一份就是 dup 门禁数的重复块（NYCD-151：
// dup 红只能抽公共段，不许抬 cap）。
inline void PaintCheckerboard(std::vector<std::uint8_t>& buffer, std::uint32_t stride,
                              std::uint16_t width, std::uint16_t height) {
  for (std::uint16_t y = 0; y < height; ++y) {
    std::uint8_t* row = buffer.data() + static_cast<std::size_t>(y) * stride;
    for (std::uint16_t x = 0; x < width; ++x) {
      const bool lit = ((x / 8u) + (y / 8u)) % 2u == 0u;
      const std::uint8_t value = lit ? 0xFFu : 0x00u;
      std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
      pixel[0] = value;  // B
      pixel[1] = value;  // G
      pixel[2] = value;  // R
      pixel[3] = 0xFFu;
    }
  }
}

// 假捕获后端的公共形状：一块内部 buffer，加上三个与"哪个后端"无关的接口义务。
// 它们的实现与两份假后端里原来逐字相同的那三份一一对应（不新增判断）。
class BufferBackedCaptureBackend : public media::CaptureBackend {
 public:
  void Release(media::FrameBuffer* frame) override {
    if (frame != nullptr) {
      *frame = media::FrameBuffer{};
    }
  }

  std::vector<DisplayInfo> EnumerateDisplays() const override { return {}; }

  void Shutdown() override { buffer_.clear(); }

 protected:
  // Acquire 的前置判据：Init 之前取帧是调用方错，不是"暂时没有新帧"。
  // 三个假后端各写一份这段（连注释一起）就是 dup 门禁数出来的重复块；判据本身与
  // 「哪个后端」无关，所以收在基类。
  Status RequireFrame(media::FrameBuffer* out) const {
    return (out == nullptr || buffer_.empty()) ? Status::InvalidArgument : Status::Ok;
  }

  std::vector<std::uint8_t> buffer_;
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FRAME_BUFFER_SHAPE_HPP_
