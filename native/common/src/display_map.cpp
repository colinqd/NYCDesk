// 多屏/DPI 映射实现。
//
// 溢出注意：坐标相加减一律走 int64 —— 副屏放在 -100000 位置、宽 200000 这种
// 人工构造的坏数据不允许把 int32 溢出成「看起来合法」的矩形。

#include "nycdesk/common/display_map.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace nycdesk {
namespace {

using Wide = std::int64_t;

Wide Right(const DisplayInfo& display) { return static_cast<Wide>(display.x) + static_cast<Wide>(display.width); }
Wide Bottom(const DisplayInfo& display) { return static_cast<Wide>(display.y) + static_cast<Wide>(display.height); }

bool Overlaps(const DisplayInfo& left, const DisplayInfo& right) {
  const Wide overlap_x =
      std::min(Right(left), Right(right)) - std::max(static_cast<Wide>(left.x), static_cast<Wide>(right.x));
  if (overlap_x <= 0) {
    return false;
  }
  const Wide overlap_y =
      std::min(Bottom(left), Bottom(right)) - std::max(static_cast<Wide>(left.y), static_cast<Wide>(right.y));
  return overlap_y > 0;
}

std::int32_t RoundToPixel(double value) {
  if (!(value > -1e18) || !(value < 1e18)) {
    return 0;  // NaN / 溢出防御
  }
  const double rounded = std::floor(value + 0.5);
  if (rounded > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
    return std::numeric_limits<std::int32_t>::max();
  }
  if (rounded < static_cast<double>(std::numeric_limits<std::int32_t>::min())) {
    return std::numeric_limits<std::int32_t>::min();
  }
  return static_cast<std::int32_t>(rounded);
}

float NormaliseSpeed(float speed) {
  if (!(speed > 0.0f) || !(speed < 100.0f)) {
    return 1.0f;  // NaN / 0 / 离谱值一律按 1.0 处理，避免鼠标瞬移
  }
  return speed;
}

// ClampRemainder 夹住误差扩散的余量。
//
// 正常取值必然在 [-0.5, 0.5]（RoundToPixel 是四舍五入）。只有两种越界：
//   * RoundToPixel 因为 NaN / 溢出走了饱和分支，差值可能是天文数字；
//   * 输入本身是 NaN。
// 这两种情况一律丢弃余量（返回 0）—— 宁可这一次不精确，也不能把错误永久扩散下去。
double ClampRemainder(double value) {
  if (!(value >= -0.5 && value <= 0.5)) {
    return 0.0;
  }
  return value;
}

}  // namespace

Status DisplayMap::SetDisplays(std::vector<DisplayInfo> displays) {
  if (displays.empty()) {
    return Status::InvalidArgument;
  }

  std::size_t primary_count = 0;
  for (std::size_t index = 0; index < displays.size(); ++index) {
    const DisplayInfo& display = displays[index];
    if (display.width == 0 || display.height == 0) {
      return Status::InvalidArgument;
    }
    if (display.dpi_x == 0 || display.dpi_y == 0) {
      return Status::InvalidArgument;
    }
    if (!(display.scale > 0.0f) || !(display.scale < 16.0f)) {
      return Status::InvalidArgument;
    }
    if (display.primary) {
      ++primary_count;
    }
    for (std::size_t other = index + 1; other < displays.size(); ++other) {
      if (display.id == displays[other].id) {
        return Status::InvalidArgument;  // ID 重复
      }
      if (Overlaps(display, displays[other])) {
        return Status::InvalidArgument;  // 显示器矩形不允许重叠
      }
    }
  }
  if (primary_count > 1) {
    return Status::InvalidArgument;  // 主屏必须唯一
  }

  // 没有显式主屏时把第一个当主屏（避免"找不到当前显示器"的一整类故障）。
  if (primary_count == 0) {
    displays[0].primary = true;
  }

  // 校验全过才提交（失败保持旧布局，不产生半成品状态）。
  displays_ = std::move(displays);
  for (std::size_t index = 0; index < displays_.size(); ++index) {
    if (displays_[index].primary) {
      selected_index_ = index;
      break;
    }
  }
  has_selection_ = true;
  // 布局换了，误差扩散的余量必须清掉：125% 屏舍下的 0.25px 不该带到另一块屏上。
  remainder_x_ = 0.0;
  remainder_y_ = 0.0;
  return Status::Ok;
}

Status DisplayMap::SelectDisplay(std::uint32_t id) {
  for (std::size_t index = 0; index < displays_.size(); ++index) {
    if (displays_[index].id == id) {
      selected_index_ = index;
      has_selection_ = true;
      // 换屏同样清余量（否则跨 DPI 切换会把上块屏的分数像素带过去）。
      remainder_x_ = 0.0;
      remainder_y_ = 0.0;
      return Status::Ok;
    }
  }
  return Status::NotFound;
}

const DisplayInfo* DisplayMap::selected() const {
  if (!has_selection_ || selected_index_ >= displays_.size()) {
    return nullptr;
  }
  return &displays_[selected_index_];
}

AbsPoint DisplayMap::ToPhysical(float u, float v) const {
  const DisplayInfo* display = selected();
  if (display == nullptr) {
    return AbsPoint{};
  }
  const float clamped_u = Clamp01(u);
  const float clamped_v = Clamp01(v);
  // 用 (width-1)：u=1.0 必须落在最后一个像素上，而不是屏幕外一格。
  const double pixel_x = static_cast<double>(display->width - 1u) * static_cast<double>(clamped_u);
  const double pixel_y = static_cast<double>(display->height - 1u) * static_cast<double>(clamped_v);
  return AbsPoint{display->x + RoundToPixel(pixel_x), display->y + RoundToPixel(pixel_y)};
}

NormPoint DisplayMap::ToSendInputNorm(float u, float v) const {
  const float clamped_u = Clamp01(u);
  const float clamped_v = Clamp01(v);
  const double max_norm = static_cast<double>(kSendInputMax);
  return NormPoint{static_cast<float>(RoundToPixel(static_cast<double>(clamped_u) * max_norm)),
                   static_cast<float>(RoundToPixel(static_cast<double>(clamped_v) * max_norm))};
}

RelDelta DisplayMap::ScaleRelative(std::int32_t dx, std::int32_t dy, float speed) const {
  const DisplayInfo* display = selected();
  if (display == nullptr) {
    return RelDelta{};
  }
  const double factor = static_cast<double>(display->scale) * static_cast<double>(NormaliseSpeed(speed));
  // 误差扩散：本次位移 = 整数部分 + 上一次舍掉的余量。余量留在对象里，下一次结算。
  const double target_x = static_cast<double>(dx) * factor + remainder_x_;
  const double target_y = static_cast<double>(dy) * factor + remainder_y_;
  const std::int32_t out_x = RoundToPixel(target_x);
  const std::int32_t out_y = RoundToPixel(target_y);
  remainder_x_ = ClampRemainder(target_x - static_cast<double>(out_x));
  remainder_y_ = ClampRemainder(target_y - static_cast<double>(out_y));
  return RelDelta{out_x, out_y};
}

Rect DisplayMap::VirtualBounds() const {
  if (displays_.empty()) {
    return Rect{};
  }
  Wide min_x = static_cast<Wide>(displays_[0].x);
  Wide min_y = static_cast<Wide>(displays_[0].y);
  Wide max_x = Right(displays_[0]);
  Wide max_y = Bottom(displays_[0]);
  for (const DisplayInfo& display : displays_) {
    min_x = std::min(min_x, static_cast<Wide>(display.x));
    min_y = std::min(min_y, static_cast<Wide>(display.y));
    max_x = std::max(max_x, Right(display));
    max_y = std::max(max_y, Bottom(display));
  }
  Rect bounds;
  bounds.x = static_cast<std::int32_t>(min_x);
  bounds.y = static_cast<std::int32_t>(min_y);
  bounds.w = static_cast<std::uint32_t>(max_x - min_x);
  bounds.h = static_cast<std::uint32_t>(max_y - min_y);
  return bounds;
}

}  // namespace nycdesk
