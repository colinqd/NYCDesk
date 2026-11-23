// BMP 读写（纯标准库，无平台头）：28/32bpp BI_RGB 的存取，供联调落盘与参考图比较。
//
// 为什么放在 common：主控端落盘、宿主端读激励图、探针读参考图都走同一份实现。
// 平台层（win_media）只用它的产品代码，测试代码不必再抄一份 BMP 解析器。
//
// 统一像素格式：BGRA8（字节序 B,G,R,A），top-down（第一行就是图像顶部）。
// 读入时接受 24bpp 与 32bpp、bottom-up 与 top-down；写出时固定 32bpp top-down。

#ifndef NYCDESK_MEDIA_BMP_HPP_
#define NYCDESK_MEDIA_BMP_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

// 读取 BMP。成功时 bgra 为 width*height*4 字节的 top-down BGRA8。
// 文件不存在返回 NotFound；格式不支持/头部非法/尺寸非法返回 InvalidArgument。
Status ReadBmpBgra32(const std::string& /*path*/, std::vector<std::uint8_t>* /*bgra*/,
                     int* /*width*/, int* /*height*/);

// 写出 32bpp top-down BI_RGB BMP。bgra 至少 width*height*4 字节。
Status WriteBmpBgra32(const std::string& /*path*/, const std::vector<std::uint8_t>& /*bgra*/,
                      int /*width*/, int /*height*/);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_BMP_HPP_
