// BGRA8 → NV12 颜色转换（纯逻辑，无 OS 依赖，可在任意平台单测）。
//
// 为什么放在 common：像素排布是跨平台知识，Windows 的 MF 与 Linux 的 VAAPI 都需要 NV12；
// 放在平台层会导致两份公式各自漂移（QA 抓过这类问题）。转换必须在**调用方提供的输出缓冲**
// 上原地写入，函数内部**零分配**（热路径每帧都跑，禁止 new/vector）。
//
// 尺寸规则：
//   * NV12 要求宽高为偶数。传入奇数宽/高时**先向下取偶**（丢弃最右一列 / 最下一行），
//     并把取偶后的尺寸写进 Nv12Layout；调用方可先调 ComputeNv12Layout 预分配。
//   * Y 平面 stride = 取偶后的宽度（NV12 的 UV 平面 stride 与 Y 相同）。
//   * 输入 width/height <= 0、取偶后为 0、stride 小于 width*4、输入或输出缓冲不足时返回
//     Status::InvalidArgument，绝不越界读写。
//
// 色彩空间：采用 **BT.601 limited（16..235 / 16..240）** 整数近似。P1 的用途是屏幕内容编码，
// 编解码两侧都不做色彩管理；若后续接入 HDR/广色域，需要换成 BT.709 并在 SPS VUI 里声明 ——
// 这是已知缺口，不要在这里偷偷改常量。

#ifndef NYCDESK_MEDIA_COLOR_CONVERT_HPP_
#define NYCDESK_MEDIA_COLOR_CONVERT_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

struct Nv12Layout {
  std::uint32_t width{0};     // 取偶后的宽度
  std::uint32_t height{0};    // 取偶后的高度
  std::uint32_t y_stride{0};  // = width（Y 与 UV 共用）
  std::size_t y_offset{0};    // 恒为 0，留字段是为了让读取端别写死偏移
  std::size_t uv_offset{0};   // UV 平面起始 = width*height
  std::size_t size{0};        // NV12 总字节数 = width*height*3/2
};

// 计算取偶后的布局。width/height 非法（取偶后为 0）或 out 为 nullptr 时返回 false。
bool ComputeNv12Layout(std::uint32_t width, std::uint32_t height, Nv12Layout* out) noexcept;

// 色彩转换的输出通道饱和。三个转换方向（BGRA→NV12、NV12→RGBA、落盘用的 NV12→BGRA）
// 必须用同一个饱和规则：各写一份的后果不是编译错误，而是某一端颜色偏一点点，
// 只有在纯色块对比时才看得出来 —— 所以只留这一份。
inline std::uint8_t ClampChannel(int value) noexcept {
  if (value < 0) {
    return 0;
  }
  if (value > 255) {
    return 255;
  }
  return static_cast<std::uint8_t>(value);
}

// 把 BGRA8 转成 NV12 写入 out（容量 out_capacity 字节）。
// bgra_stride 是输入行字节数，必须 >= width*4（允许大于，padding 被跳过）。
// 成功返回 Ok；参数/容量非法返回 InvalidArgument。不分配、不加锁、不抛异常。
Status BgraToNv12(ByteSpan bgra, std::uint32_t bgra_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* out, std::size_t out_capacity) noexcept;

// NV12 → RGBA8（小端字节序 R,G,B,A）。Linux 的软件解码器输出 NV12，而 Flutter 的
// `decodeImageFromPixels` 只吃 RGBA8888，所以这一步必须在**共用层**做一份 —— 平台层
// 各写一份公式，迟早会出现两端颜色不一致。
//
// 与 BgraToNv12 同一套色彩口径（BT.601 limited），取偶规则也一致：奇数宽/高先向下取偶。
// rgba_stride 是输出行字节数，必须 >= width*4。零分配、不抛异常。
Status Nv12ToRgba(ByteSpan nv12, std::uint32_t nv12_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* rgba, std::size_t rgba_capacity, std::uint32_t rgba_stride) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_COLOR_CONVERT_HPP_
