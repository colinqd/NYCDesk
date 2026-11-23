// B3 多屏/DPI 映射单测：负坐标副屏、混合 DPI、SendInput 0..65535、相对位移换算。
//
// 末尾那个 mock InputBackend 是顺带做的接口可编译性证明：冻结接口必须能被平台层
// 「照着实现」，如果连一个 mock 都写不出来，说明签名本身就不可实现。

#include <cstdint>
#include <cstdio>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/display_map.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace {

using nycdesk::AbsPoint;
using nycdesk::DisplayInfo;
using nycdesk::DisplayMap;
using nycdesk::NormPoint;
using nycdesk::Rect;
using nycdesk::RelDelta;
using nycdesk::Status;

DisplayInfo MakeDisplay(std::uint32_t id, std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height,
                        float scale, bool primary) {
  DisplayInfo display;
  display.id = id;
  display.name = "display-" + std::to_string(id);
  display.x = x;
  display.y = y;
  display.width = width;
  display.height = height;
  display.dpi_x = static_cast<std::uint32_t>(96.0f * scale);
  display.dpi_y = display.dpi_x;
  display.scale = scale;
  display.primary = primary;
  return display;
}

// 主屏 1920x1080 @100%，副屏 1920x1080 @125% 放在主屏左侧（x 为负）。
std::vector<DisplayInfo> TwoScreenLayout() {
  return {MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true), MakeDisplay(2, -1920, 0, 1920, 1080, 1.25f, false)};
}

// 最小 InputBackend 实现：把绝对坐标交给 DisplayMap 换算，证明冻结接口可实现。
class MockInputBackend final : public nycdesk::media::InputBackend {
 public:
  explicit MockInputBackend(const DisplayMap& map) : map_(map) {}

  Status MouseAbsolute(NormPoint point) override {
    last_point_ = map_.ToSendInputNorm(point.u, point.v);
    ++absolute_calls_;
    return Status::Ok;
  }
  Status MouseRelative(RelDelta delta) override {
    last_delta_ = map_.ScaleRelative(delta.dx, delta.dy, 1.0f);
    return Status::Ok;
  }
  Status MouseButton(nycdesk::protocol::MouseButton button, bool down) override {
    last_button_ = button;
    last_down_ = down;
    return Status::Ok;
  }
  Status MouseWheel(std::int16_t delta) override {
    last_wheel_ = delta;
    return Status::Ok;
  }
  Status Key(nycdesk::ScanCode code, bool down, nycdesk::Modifiers modifiers) override {
    last_key_ = code;
    last_key_down_ = down;
    last_modifiers_ = modifiers;
    return Status::Ok;
  }
  Status ReleaseAll() override {
    released_ = true;
    return Status::Ok;
  }

  NormPoint last_point_{};
  RelDelta last_delta_{};
  nycdesk::protocol::MouseButton last_button_{nycdesk::protocol::MouseButton::Left};
  bool last_down_{false};
  std::int16_t last_wheel_{0};
  nycdesk::ScanCode last_key_{0};
  bool last_key_down_{false};
  nycdesk::Modifiers last_modifiers_{};
  bool released_{false};
  int absolute_calls_{0};

 private:
  const DisplayMap& map_;
};

}  // namespace

TEST(display_map_single_primary_is_selected) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(7, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  CHECK_EQ(map.size(), static_cast<std::size_t>(1));
  CHECK(map.selected() != nullptr);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(7));
  CHECK_EQ(map.ToPhysical(0.0f, 0.0f).x, 0);
  CHECK_EQ(map.ToPhysical(1.0f, 1.0f).x, 1919);
  CHECK_EQ(map.ToPhysical(1.0f, 1.0f).y, 1079);
}

TEST(display_map_negative_coordinate_secondary) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);

  const AbsPoint top_left = map.ToPhysical(0.0f, 0.0f);
  CHECK_EQ(top_left.x, -1920);
  CHECK_EQ(top_left.y, 0);

  const AbsPoint bottom_right = map.ToPhysical(1.0f, 1.0f);
  CHECK_EQ(bottom_right.x, -1);  // -1920 + 1919
  CHECK_EQ(bottom_right.y, 1079);

  const AbsPoint middle = map.ToPhysical(0.5f, 0.5f);
  CHECK_EQ(middle.x, -960 + 0);
  CHECK(middle.x < 0);
}

TEST(display_map_switch_display_does_not_rebuild_layout) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK_EQ(map.size(), static_cast<std::size_t>(2));
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);
  CHECK_EQ(map.size(), static_cast<std::size_t>(2));  // 只是换选择，不是重建
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(2));
  CHECK_EQ(map.SelectDisplay(1), Status::Ok);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));
}

TEST(display_map_mixed_dpi_relative_scaling) {
  DisplayMap map;
  std::vector<DisplayInfo> layout = TwoScreenLayout();
  layout.push_back(MakeDisplay(3, 1920, 0, 2560, 1440, 1.5f, false));
  CHECK_EQ(map.SetDisplays(layout), Status::Ok);

  CHECK_EQ(map.SelectDisplay(1), Status::Ok);  // 100%
  RelDelta delta = map.ScaleRelative(100, 100, 1.0f);
  CHECK_EQ(delta.dx, 100);
  CHECK_EQ(delta.dy, 100);

  CHECK_EQ(map.SelectDisplay(2), Status::Ok);  // 125%
  delta = map.ScaleRelative(100, 100, 1.0f);
  CHECK_EQ(delta.dx, 125);
  CHECK_EQ(delta.dy, 125);

  CHECK_EQ(map.SelectDisplay(3), Status::Ok);  // 150%
  delta = map.ScaleRelative(100, 100, 1.0f);
  CHECK_EQ(delta.dx, 150);
  CHECK_EQ(delta.dy, 150);

  // 灵敏度系数参与换算，且非法的 speed 被重置为 1.0（不产生 0 位移的「死鼠标」）。
  delta = map.ScaleRelative(100, 100, 2.0f);
  CHECK_EQ(delta.dx, 300);  // 150% × 2.0
  delta = map.ScaleRelative(100, 100, -1.0f);
  CHECK_EQ(delta.dx, 150);  // 非法 speed 回落 1.0，但 scale 仍然是 150%
}

TEST(display_map_send_input_norm_covers_full_range) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);

  const NormPoint origin = map.ToSendInputNorm(0.0f, 0.0f);
  CHECK_NEAR(origin.u, 0.0, 1e-3);
  CHECK_NEAR(origin.v, 0.0, 1e-3);

  const NormPoint corner = map.ToSendInputNorm(1.0f, 1.0f);
  CHECK_NEAR(corner.u, 65535.0, 1e-3);
  CHECK_NEAR(corner.v, 65535.0, 1e-3);

  const NormPoint middle = map.ToSendInputNorm(0.5f, 0.5f);
  CHECK_NEAR(middle.u, 32768.0, 1.0);
}

TEST(display_map_send_input_norm_clamps_out_of_range) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  const NormPoint negative = map.ToSendInputNorm(-5.0f, -0.001f);
  CHECK_NEAR(negative.u, 0.0, 1e-3);
  CHECK_NEAR(negative.v, 0.0, 1e-3);
  const NormPoint overflow = map.ToSendInputNorm(9.0f, 1.5f);
  CHECK_NEAR(overflow.u, 65535.0, 1e-3);
  CHECK_NEAR(overflow.v, 65535.0, 1e-3);
}

TEST(display_map_select_unknown_display_is_not_found) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK_EQ(map.SelectDisplay(999), Status::NotFound);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));  // 失败不改当前选择
}

TEST(display_map_rejects_overlap_and_keeps_previous_layout) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  // 副屏压在主屏上 → 非法
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true), MakeDisplay(2, 100, 100, 800, 600, 1.0f, false)}),
           Status::InvalidArgument);
  CHECK_EQ(map.size(), static_cast<std::size_t>(1));  // 旧布局没被破坏
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));
}

TEST(display_map_rejects_duplicate_id_and_double_primary) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true), MakeDisplay(1, 1920, 0, 800, 600, 1.0f, false)}),
           Status::InvalidArgument);
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true), MakeDisplay(2, 1920, 0, 800, 600, 1.0f, true)}),
           Status::InvalidArgument);
  CHECK_EQ(map.SetDisplays({}), Status::InvalidArgument);
}

TEST(display_map_rejects_zero_size_and_bad_scale) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 0, 1080, 1.0f, true)}), Status::InvalidArgument);
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 0, 1.0f, true)}), Status::InvalidArgument);
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 0.0f, true)}), Status::InvalidArgument);
}

TEST(display_map_defaults_primary_to_first) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(5, 0, 0, 1280, 720, 1.0f, false), MakeDisplay(6, 1280, 0, 1280, 720, 1.0f, false)}),
           Status::Ok);
  CHECK(map.selected() != nullptr);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(5));
  CHECK(map.selected()->primary);
}

TEST(display_map_virtual_bounds_covers_negative_and_positive) {
  DisplayMap map;
  std::vector<DisplayInfo> layout = TwoScreenLayout();
  layout.push_back(MakeDisplay(3, 1920, -400, 1280, 720, 1.0f, false));
  CHECK_EQ(map.SetDisplays(layout), Status::Ok);

  const Rect bounds = map.VirtualBounds();
  CHECK_EQ(bounds.x, -1920);
  CHECK_EQ(bounds.y, -400);
  CHECK_EQ(bounds.w, static_cast<std::uint32_t>(1920 + 1920 + 1280));
  CHECK_EQ(bounds.h, static_cast<std::uint32_t>(400 + 1080));
}

TEST(display_map_empty_state_is_safe) {
  DisplayMap map;
  CHECK_EQ(map.selected(), nullptr);
  const AbsPoint point = map.ToPhysical(0.5f, 0.5f);
  CHECK_EQ(point.x, 0);
  const Rect bounds = map.VirtualBounds();
  CHECK_EQ(bounds.w, static_cast<std::uint32_t>(0));
  const RelDelta delta = map.ScaleRelative(10, 10, 1.0f);
  CHECK_EQ(delta.dx, 0);
}

TEST(display_map_mock_input_backend_uses_frozen_interface) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  MockInputBackend backend(map);

  CHECK_EQ(backend.MouseAbsolute(NormPoint{1.0f, 0.0f}), Status::Ok);
  CHECK_EQ(backend.absolute_calls_, 1);
  CHECK_NEAR(backend.last_point_.u, 65535.0, 1e-3);
  CHECK_NEAR(backend.last_point_.v, 0.0, 1e-3);

  CHECK_EQ(backend.MouseRelative(RelDelta{10, -10}), Status::Ok);
  CHECK_EQ(backend.last_delta_.dx, 10);

  CHECK_EQ(backend.MouseButton(nycdesk::protocol::MouseButton::Right, true), Status::Ok);
  CHECK(backend.last_down_);
  CHECK_EQ(backend.MouseWheel(-120), Status::Ok);
  CHECK_EQ(backend.last_wheel_, -120);

  nycdesk::Modifiers modifiers;
  modifiers.ctrl = true;
  CHECK_EQ(backend.Key(0x1E, true, modifiers), Status::Ok);
  CHECK_EQ(backend.last_key_, static_cast<nycdesk::ScanCode>(0x1E));
  CHECK(backend.last_modifiers_.ctrl);

  CHECK_EQ(backend.ReleaseAll(), Status::Ok);
  CHECK(backend.released_);
}

// ---------------------------------------------------------------------------
// 相对位移的误差扩散（QA F7）
//
// 125%/150%/200% 下，+1px 的物理位移不是整数。第一版每次独立四舍五入：
//   150%: +1 → 2，-1 → -1，净 +1（每来回一次漂一格，实测「鼠标越用越偏」）。
// 修复后余量留在 DisplayMap 内部，累计位移恒等于 round(N*scale)，+1/-1 净为 0。
// ---------------------------------------------------------------------------

TEST(display_map_relative_error_diffusion_nets_zero) {
  const float scales[3] = {1.25f, 1.5f, 2.0f};
  const int expected_total[3] = {125, 150, 200};  // round(100 * scale)
  for (int index = 0; index < 3; ++index) {
    DisplayMap map;
    CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, scales[index], true)}), Status::Ok);

    // 1) 连续 100 次 +1：累计位移必须是 round(100*scale)，误差不累积。
    int total = 0;
    for (int step = 0; step < 100; ++step) {
      total += map.ScaleRelative(1, 0, 1.0f).dx;
      CHECK_EQ(map.ScaleRelative(0, 1, 1.0f).dy >= 0, true);  // dy 侧同样不产生负向漂移
    }
    if (total != expected_total[index]) {
      std::fprintf(stdout, "  (scale=%.2f total=%d expected=%d)\n", static_cast<double>(scales[index]), total,
                   expected_total[index]);
    }
    CHECK_EQ(total, expected_total[index]);

    // 2) +1 / -1 成对：净位移必须为 0（这正是 QA 复现的 150% 漂移）。
    for (int step = 0; step < 50; ++step) {
      const RelDelta forward = map.ScaleRelative(1, 1, 1.0f);
      const RelDelta backward = map.ScaleRelative(-1, -1, 1.0f);
      CHECK_EQ(forward.dx + backward.dx, 0);
      CHECK_EQ(forward.dy + backward.dy, 0);
    }
  }
}

TEST(display_map_relative_remainder_resets_on_display_switch) {
  // 125% 屏上跑出一个 0.25 的余量，切到 100% 屏后不能被带过去（否则 100% 屏会偶尔多走一格）。
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);  // 125%
  const RelDelta quarter = map.ScaleRelative(1, 1, 1.0f);
  CHECK_EQ(quarter.dx, 1);  // 1.25 → 1，余 0.25

  CHECK_EQ(map.SelectDisplay(1), Status::Ok);  // 100%
  const RelDelta next = map.ScaleRelative(1, 1, 1.0f);
  CHECK_EQ(next.dx, 1);  // 若余量没清，会变成 1 + 0.25 = 1（四舍五入仍是 1）……
  CHECK_EQ(next.dy, 1);
  // ……所以再走 3 次：余量清零时累计 4，未清时会出现 1,1,1,2 这类多走的模式。
  int total = next.dx;
  for (int step = 0; step < 3; ++step) {
    total += map.ScaleRelative(1, 1, 1.0f).dx;
  }
  CHECK_EQ(total, 4);
}
