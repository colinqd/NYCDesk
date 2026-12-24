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

std::int32_t ClampToInt32(Wide value) {
  if (value > static_cast<Wide>(std::numeric_limits<std::int32_t>::max())) {
    return std::numeric_limits<std::int32_t>::max();
  }
  if (value < static_cast<Wide>(std::numeric_limits<std::int32_t>::min())) {
    return std::numeric_limits<std::int32_t>::min();
  }
  return static_cast<std::int32_t>(value);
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

  // 虚拟桌面外接矩形必须装得进 int32（Rect.x/y 是 int32、w/h 是 uint32，wire 同口径）。
  // 对端屏表里的 x/width 是任意 int32/u32：x=INT32_MAX 配 width=100 这种病态布局
  // 会让 VirtualBounds 截断、ToPhysical 溢出（NYCD-350 F-12），在提交前就拒掉。
  Wide min_x = static_cast<Wide>(displays[0].x);
  Wide min_y = static_cast<Wide>(displays[0].y);
  Wide max_x = Right(displays[0]);
  Wide max_y = Bottom(displays[0]);
  for (const DisplayInfo& display : displays) {
    min_x = std::min(min_x, static_cast<Wide>(display.x));
    min_y = std::min(min_y, static_cast<Wide>(display.y));
    max_x = std::max(max_x, Right(display));
    max_y = std::max(max_y, Bottom(display));
  }
  if (min_x < static_cast<Wide>(std::numeric_limits<std::int32_t>::min()) ||
      max_x > static_cast<Wide>(std::numeric_limits<std::int32_t>::max()) ||
      min_y < static_cast<Wide>(std::numeric_limits<std::int32_t>::min()) ||
      max_y > static_cast<Wide>(std::numeric_limits<std::int32_t>::max())) {
    return Status::InvalidArgument;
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
  const DisplayInfo* display = Find(id);
  if (display == nullptr) {
    return Status::NotFound;
  }
  selected_index_ = static_cast<std::size_t>(display - displays_.data());
  has_selection_ = true;
  // 换屏同样清余量（否则跨 DPI 切换会把上块屏的分数像素带过去）。
  remainder_x_ = 0.0;
  remainder_y_ = 0.0;
  return Status::Ok;
}

const DisplayInfo* DisplayMap::Find(std::uint32_t id) const noexcept {
  if (displays_.empty()) {
    return nullptr;
  }
  // 0 是「主屏」别名：SetDisplays 保证表里恰好有一块 primary，所以这里不会落空。
  if (id == 0) {
    for (const DisplayInfo& display : displays_) {
      if (display.primary) {
        return &display;
      }
    }
    return &displays_.front();
  }
  for (const DisplayInfo& display : displays_) {
    if (display.id == id) {
      return &display;
    }
  }
  return nullptr;
}

const DisplayInfo* DisplayMap::selected() const {
  if (!has_selection_ || selected_index_ >= displays_.size()) {
    return nullptr;
  }
  return &displays_[selected_index_];
}

AbsPoint DisplayMap::ToPhysical(const DisplayInfo& display, NormPoint point) const noexcept {
  // 越界（对端归一值 <0 或 >1）夹到该屏边缘，不丢事件：丢一条 move 会让对端
  // 以为光标还在原处，随后的点击就落到错的位置。
  const float clamped_u = Clamp01(point.u);
  const float clamped_v = Clamp01(point.v);
  // 用 (width-1)：u=1.0 必须落在最后一个像素上，而不是屏幕外一格。
  const double pixel_x = static_cast<double>(display.width - 1u) * static_cast<double>(clamped_u);
  const double pixel_y = static_cast<double>(display.height - 1u) * static_cast<double>(clamped_v);
  // int64 求和再夹回 int32：SetDisplays 已拒掉越界布局，但 ToPhysical 也接受调用方
  // 直接给的 DisplayInfo（例如单测或屏表还没过 SetDisplays 的路径）。
  const Wide x = static_cast<Wide>(display.x) + static_cast<Wide>(RoundToPixel(pixel_x));
  const Wide y = static_cast<Wide>(display.y) + static_cast<Wide>(RoundToPixel(pixel_y));
  return AbsPoint{ClampToInt32(x), ClampToInt32(y)};
}

AbsPoint DisplayMap::ToPhysical(NormPoint point) const noexcept {
  const DisplayInfo* display = selected();
  if (display == nullptr) {
    return AbsPoint{};
  }
  return ToPhysical(*display, point);
}

NormPoint DisplayMap::ToSendInputAbsolute(AbsPoint point) const noexcept {
  const Rect bounds = VirtualBounds();
  if (bounds.w <= 1 || bounds.h <= 1) {
    return NormPoint{};
  }
  const double max_norm = static_cast<double>(kSendInputMax);
  // 先减虚拟原点再归一：副屏在左侧时 point.x 可以是负数，直接乘会得到负的绝对坐标。
  const double offset_x = static_cast<double>(point.x) - static_cast<double>(bounds.x);
  const double offset_y = static_cast<double>(point.y) - static_cast<double>(bounds.y);
  return NormPoint{static_cast<float>(RoundToPixel(offset_x * max_norm / static_cast<double>(bounds.w - 1))),
                   static_cast<float>(RoundToPixel(offset_y * max_norm / static_cast<double>(bounds.h - 1)))};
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
  // SetDisplays 已保证 min/max 落在 int32 内，max - min 不超过 UINT32_MAX，这里的
  // 窄化不会截断（NYCD-350 F-12）。
  Rect bounds;
  bounds.x = static_cast<std::int32_t>(min_x);
  bounds.y = static_cast<std::int32_t>(min_y);
  bounds.w = static_cast<std::uint32_t>(max_x - min_x);
  bounds.h = static_cast<std::uint32_t>(max_y - min_y);
  return bounds;
}

}  // namespace nycdesk
