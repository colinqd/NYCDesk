// 多显示器 / DPI 坐标映射（G0「输入零错位」的地基）。
//
// 三件事必须分开算，混在一起就是错位的根源：
//   1. 归一化坐标 → 物理像素：要支持**负坐标**副屏（副屏放在主屏左侧/上方时 x/y 为负），
//      并且用 (width-1) 而不是 width，否则 u=1.0 会点到屏外；
//   2. 归一化坐标 → SendInput 绝对坐标：MS 的绝对坐标是 0..65535，与像素无关；
//   3. 相对位移 → 96dpi 逻辑增量：125%/150% 缩放下必须按 scale 换算，否则鼠标跑得比期望快/慢。
//
// SetDisplays 一次性校验（重叠、主屏、ID 唯一、尺寸非零）后才提交，失败不留半成品。

#ifndef NYCDESK_COMMON_DISPLAY_MAP_HPP_
#define NYCDESK_COMMON_DISPLAY_MAP_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"

namespace nycdesk {

struct DisplayInfo {
  std::uint32_t id{0};
  std::string name{};
  std::int32_t x{0};  // 虚拟桌面坐标，可为负
  std::int32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t dpi_x{96};
  std::uint32_t dpi_y{96};
  float scale{1.0f};  // 1.0 = 96dpi，1.25 = 125%，1.5 = 150%
  bool primary{false};
};

struct Rect {
  std::int32_t x{0};
  std::int32_t y{0};
  std::uint32_t w{0};
  std::uint32_t h{0};
};

class DisplayMap {
 public:
  // 全量替换显示器布局；校验不通过返回 InvalidArgument 且**保持旧布局不变**。
  Status SetDisplays(std::vector<DisplayInfo> displays);

  // 只切换当前显示器，不重建布局（热切换路径）。
  Status SelectDisplay(std::uint32_t id);

  // 归一化坐标（画面内位置）→ 当前显示器的物理像素坐标。
  AbsPoint ToPhysical(float u, float v) const;

  // 归一化坐标 → SendInput 绝对坐标（0..65535）。
  NormPoint ToSendInputNorm(float u, float v) const;

  // 相对位移按当前显示器 scale 归一到 96dpi（speed 是灵敏度系数，1.0 = 不变）。
  //
  // ⚠ 误差扩散（QA F7）：150% 下 +1px 的物理位移是 1.5px，四舍五入成 2 就把 0.5px
  //   永久丢了；紧接着的 -1px 变成 -1，于是「+1-1」这一对净位移是 +1 而不是 0——
  //   实测表现为鼠标每来回一次就整体漂移一格。现在把小数余量留在对象内部，
  //   下一次一起结算，因此 100 次 +1 的累计位移恒等于 round(100*scale)，+1/-1 净为 0。
  RelDelta ScaleRelative(std::int32_t dx, std::int32_t dy, float speed) const;

  // 整个虚拟桌面的外接矩形（含负坐标）。
  Rect VirtualBounds() const;

  const DisplayInfo* selected() const;
  const std::vector<DisplayInfo>& displays() const noexcept { return displays_; }
  std::size_t size() const noexcept { return displays_.size(); }

 private:
  std::vector<DisplayInfo> displays_;
  std::size_t selected_index_{0};
  bool has_selection_{false};
  // 相对位移的小数余量（误差扩散）。mutable 是为了让 ScaleRelative 保持 const：
  // 它逻辑上只读布局，写的是「上一帧舍掉的部分」这个换算状态。
  // 换显示器 / 重建布局时必须清零，否则 125% 屏的 0.25px 余量会带到 100% 屏上。
  mutable double remainder_x_{0.0};
  mutable double remainder_y_{0.0};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_DISPLAY_MAP_HPP_
