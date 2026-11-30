// 编码前的区域处理：文字块锐化 / 平涂区平滑。
//
// 为什么需要这一层：低码率下编码器的量化误差均匀地落在整帧上，而屏幕上「值比特」的地方
// 分布极不均匀 —— 一行小字糊掉整屏就没用了，一块纯色桌面糊掉没人看得出来。Media Foundation
// 的 H.264 MFT **没有**逐区域 QP 接口（2026-11-30 实测：ICodecAPI 只有
// AVEncVideoROIEnabled 这个总开关，逐矩形 QP 表只在 D3D12 视频编码里存在），
// 所以「把质量集中到该保护的地方」只能通过**改编码器的输入像素**来实现：
// 文字块提高高频（锐化，让量化误差后的边缘仍然立得住），平涂区压低高频（平滑，省下比特）。
//
// 代价要写清楚：这是**有意的像素改动**，不是无损的。锐化在文字块上会轻微加深笔画边缘、
// 平滑会让渐变区少一点抖动。两者都可以关（strength=0 时本模块是一个纯拷贝的空操作）。

#ifndef NYCDESK_MEDIA_REGION_FILTER_HPP_
#define NYCDESK_MEDIA_REGION_FILTER_HPP_

#include <cstdint>

#include "nycdesk/media/text_mask.hpp"

namespace nycdesk {
namespace media {

struct RegionFilterConfig {
  // 文字块锐化强度：0 = 关，1 = 半强度非锐化掩模，2 = 全强度。
  std::uint8_t text_sharpen{0};
  // 非文字块平滑强度：0 = 关，1 = 3x3 盒式平均，2 = 与中心混合二次。
  // 默认关：它会改变**静态内容**的外观（渐变背景的抖动被抹平是好事，壁纸细节被抹平是坏事），
  // 是否开启属于带宽档位的决定，不该由本模块替用户默认。
  std::uint8_t background_smooth{0};

  bool active() const noexcept { return text_sharpen > 0 || background_smooth > 0; }
};

// 就地把区域处理应用到一帧 BGRA8（原地修改，stride >= width*4）。
//
// 返回被改动的像素数（统计用；config.active() 为假时直接返回 0 且一个字节都不碰）。
// 掩码尺寸与帧尺寸不匹配（cell_px 与宽高推不出一致的网格）时同样返回 0 且不修改：
// 拿错位掩码去锐化会把画面切成一格一格，比不处理糟得多。
std::uint64_t ApplyRegionFilter(const TextMask& mask, const RegionFilterConfig& config,
                                std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                                std::uint32_t stride) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_REGION_FILTER_HPP_
