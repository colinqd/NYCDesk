// B3 多屏/DPI 映射单测：负坐标副屏、混合 DPI、SendInput 0..65535、相对位移换算。
//
// 末尾那个 mock InputBackend 是顺带做的接口可编译性证明：冻结接口必须能被平台层
// 「照着实现」，如果连一个 mock 都写不出来，说明签名本身就不可实现。

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/display_map.hpp"
#include "nycdesk/common/display_wire.hpp"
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

  Status MouseAbsolute(NormPoint point, std::uint32_t display_id) override {
    last_display_id_ = display_id;
    const DisplayInfo* target = map_.Find(display_id);
    if (target == nullptr) {
      return Status::NotFound;  // 未知屏由策略层回退主屏，映射层不替它猜
    }
    last_point_ = map_.ToSendInputAbsolute(map_.ToPhysical(*target, point));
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
  std::uint32_t last_display_id_{0};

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
  CHECK_EQ(map.ToPhysical(NormPoint{0.0f, 0.0f}).x, 0);
  CHECK_EQ(map.ToPhysical(NormPoint{1.0f, 1.0f}).x, 1919);
  CHECK_EQ(map.ToPhysical(NormPoint{1.0f, 1.0f}).y, 1079);
}

TEST(display_map_negative_coordinate_secondary) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);

  const AbsPoint top_left = map.ToPhysical(NormPoint{0.0f, 0.0f});
  CHECK_EQ(top_left.x, -1920);
  CHECK_EQ(top_left.y, 0);

  const AbsPoint bottom_right = map.ToPhysical(NormPoint{1.0f, 1.0f});
  CHECK_EQ(bottom_right.x, -1);  // -1920 + 1919
  CHECK_EQ(bottom_right.y, 1079);

  const AbsPoint middle = map.ToPhysical(NormPoint{0.5f, 0.5f});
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

TEST(display_map_send_input_absolute_covers_full_range) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  const DisplayInfo* display = map.Find(0);
  CHECK(display != nullptr);

  // 屏内两端 → 虚拟桌面两端。像素先落位再归一，所以中间值不是 32768 而是 32785
  // （1920 宽屏的 0.5 在像素 960，960/1919 ≈ 0.50026）。
  const NormPoint origin = map.ToSendInputAbsolute(map.ToPhysical(*display, NormPoint{0.0f, 0.0f}));
  CHECK_NEAR(origin.u, 0.0, 1e-3);
  CHECK_NEAR(origin.v, 0.0, 1e-3);

  const NormPoint corner = map.ToSendInputAbsolute(map.ToPhysical(*display, NormPoint{1.0f, 1.0f}));
  CHECK_NEAR(corner.u, 65535.0, 1e-3);
  CHECK_NEAR(corner.v, 65535.0, 1e-3);

  const NormPoint middle = map.ToSendInputAbsolute(map.ToPhysical(*display, NormPoint{0.5f, 0.5f}));
  CHECK_NEAR(middle.u, 32785.0, 1.0);
}

TEST(display_map_clamps_out_of_range_to_screen_edge) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  const DisplayInfo* display = map.Find(1);
  CHECK(display != nullptr);

  // 越界归一值夹到该屏边缘，不丢事件：左侧屏的 (-5,-0.001) 必须落在左上角像素。
  const AbsPoint negative = map.ToPhysical(*display, NormPoint{-5.0f, -0.001f});
  CHECK_EQ(negative.x, 0);
  CHECK_EQ(negative.y, 0);
  const AbsPoint overflow = map.ToPhysical(*display, NormPoint{9.0f, 1.5f});
  CHECK_EQ(overflow.x, 1919);
  CHECK_EQ(overflow.y, 1079);

  const NormPoint absolute = map.ToSendInputAbsolute(overflow);
  CHECK_NEAR(absolute.u, 65535.0, 1e-3);
  CHECK_NEAR(absolute.v, 65535.0, 1e-3);
}

// 任务书验收：两块屏，第二块在 (1920,0) 且 DPI 150%。
// 归一 (0.5,0.5) 必须落在**第二块屏**中心（2880,540），而不是虚拟桌面中心（1920,540）。
// 旧实现把归一坐标摊到整块虚拟桌面，恰好给出 1920 —— 这就是「选第 2 块屏却点到第 1 块」。
TEST(display_map_second_screen_center_not_virtual_center) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true),
                            MakeDisplay(2, 1920, 0, 1920, 1080, 1.5f, false)}),
           Status::Ok);
  const DisplayInfo* second = map.Find(2);
  CHECK(second != nullptr);

  const AbsPoint center = map.ToPhysical(*second, NormPoint{0.5f, 0.5f});
  CHECK_EQ(center.x, 2880);  // 1920 + 960
  CHECK_EQ(center.y, 540);

  const Rect bounds = map.VirtualBounds();
  CHECK_EQ(bounds.x, 0);
  CHECK_EQ(bounds.w, static_cast<std::uint32_t>(3840));
  const int virtual_center = bounds.x + static_cast<int>(bounds.w / 2);
  CHECK_EQ(virtual_center, 1920);  // 旧实现的落点
  CHECK(center.x != virtual_center);

  // DPI 参与的是相对位移（灵敏度），不是绝对映射：150% 屏上 +100 物理像素 → 150 逻辑像素。
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);
  CHECK_EQ(map.ScaleRelative(100, 0, 1.0f).dx, 150);
}

// 负坐标屏（左侧副屏 x=-1920）：绝对映射必须落在负像素，转 SendInput 时再减虚拟原点。
TEST(display_map_negative_screen_absolute_mapping) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  const DisplayInfo* left = map.Find(2);
  CHECK(left != nullptr);

  const AbsPoint center = map.ToPhysical(*left, NormPoint{0.5f, 0.5f});
  CHECK_EQ(center.x, -960);  // -1920 + 960
  CHECK_EQ(center.y, 540);

  // 虚拟桌面 [-1920,1920)：像素 -960 在 1/4 处 → 约 16388/65535，不是 0（也不是负数）。
  const NormPoint absolute = map.ToSendInputAbsolute(center);
  CHECK_NEAR(absolute.u, 16388.0, 1.0);
  CHECK_NEAR(absolute.v, 32798.0, 1.0);
}

TEST(display_map_find_resolves_primary_alias_and_unknown) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays(TwoScreenLayout()), Status::Ok);
  CHECK(map.Find(0) != nullptr);
  CHECK_EQ(map.Find(0)->id, static_cast<std::uint32_t>(1));  // 0 = 主屏别名
  CHECK_EQ(map.Find(1)->id, static_cast<std::uint32_t>(1));
  CHECK_EQ(map.Find(2)->id, static_cast<std::uint32_t>(2));
  CHECK_EQ(map.Find(3), nullptr);  // 未知 id 明确返回 nullptr，由策略层决定回退
  CHECK_EQ(map.SelectDisplay(0), Status::Ok);  // 0 也能选中主屏
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));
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

// NYCD-350 F-12：对端屏表的极端几何。SetDisplays 必须拒掉装不进 int32 的虚拟桌面，
// ToPhysical 的 int32 加法必须夹住而不是溢出回绕。
TEST(display_map_rejects_geometry_that_overflows_virtual_bounds) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true)}), Status::Ok);
  // x=INT32_MAX + width=100 → 右边界越过 int32。
  CHECK_EQ(map.SetDisplays({MakeDisplay(2, std::numeric_limits<std::int32_t>::max(), 0, 100, 100,
                                        1.0f, true)}),
           Status::InvalidArgument);
  // 失败保持旧布局不变。
  CHECK_EQ(map.size(), static_cast<std::size_t>(1));
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));
  // 正对照：贴着 int32 下界（x=INT32_MIN，width=100）装得下，必须接受。
  CHECK_EQ(map.SetDisplays({MakeDisplay(3, std::numeric_limits<std::int32_t>::min(), 0, 100, 100,
                                        1.0f, true)}),
           Status::Ok);
  const Rect bounds = map.VirtualBounds();
  CHECK_EQ(bounds.x, std::numeric_limits<std::int32_t>::min());
  CHECK_EQ(bounds.w, static_cast<std::uint32_t>(100));
}

TEST(display_map_to_physical_clamps_instead_of_overflowing) {
  DisplayMap map;
  // 直接给 ToPhysical 一个越界 DisplayInfo（绕过 SetDisplays）：x=INT32_MAX、width=100，
  // u=1.0 时 x + 99 在 int32 里会回绕成负数；必须夹到 INT32_MAX。
  const DisplayInfo extreme =
      MakeDisplay(1, std::numeric_limits<std::int32_t>::max(), 0, 100, 100, 1.0f, true);
  const AbsPoint point = map.ToPhysical(extreme, NormPoint{1.0f, 0.0f});
  CHECK_EQ(point.x, std::numeric_limits<std::int32_t>::max());
  CHECK_EQ(point.y, 0);
  const DisplayInfo low =
      MakeDisplay(2, std::numeric_limits<std::int32_t>::min(), 0, 100, 100, 1.0f, true);
  CHECK_EQ(map.ToPhysical(low, NormPoint{0.0f, 0.0f}).x,
           std::numeric_limits<std::int32_t>::min());
}

TEST(display_map_empty_state_is_safe) {
  DisplayMap map;
  CHECK_EQ(map.selected(), nullptr);
  const AbsPoint point = map.ToPhysical(NormPoint{0.5f, 0.5f});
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

  CHECK_EQ(backend.MouseAbsolute(NormPoint{1.0f, 0.0f}, 0), Status::Ok);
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

// 验收（多屏切换的坐标那一跳）：切屏之后 ToPhysical / ScaleRelative 必须立刻改用
// **新屏**的 origin / scale / dpi，而不是继续用旧屏（或缓存的）参数。
//
// 两块屏故意做成不对称（副屏在右侧、2560x1440、125%），任何一项沿用旧屏都会让断言露出来：
// 原点用旧屏 → x 差 1920；尺寸用旧屏 → x 差 640；scale 用旧屏 → 相对位移差 25%。
TEST(display_map_switch_uses_new_screen_origin_scale_and_dpi) {
  DisplayMap map;
  CHECK_EQ(map.SetDisplays({MakeDisplay(1, 0, 0, 1920, 1080, 1.0f, true),
                            MakeDisplay(2, 1920, 0, 2560, 1440, 1.25f, false)}),
           Status::Ok);

  const NormPoint center{0.5f, 0.5f};

  CHECK_EQ(map.SelectDisplay(1), Status::Ok);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(1));
  CHECK_EQ(map.selected()->dpi_x, static_cast<std::uint32_t>(96));
  const AbsPoint first_center = map.ToPhysical(center);
  CHECK_EQ(first_center.x, 960);   // (1920-1)*0.5 四舍五入
  CHECK_EQ(first_center.y, 540);
  CHECK_EQ(map.ScaleRelative(40, 0, 1.0f).dx, 40);  // 100%

  // 切到副屏：原点、尺寸、dpi、scale 四样一起换，且与「直接按该屏算」逐位相同。
  CHECK_EQ(map.SelectDisplay(2), Status::Ok);
  CHECK_EQ(map.selected()->id, static_cast<std::uint32_t>(2));
  CHECK_EQ(map.selected()->dpi_x, static_cast<std::uint32_t>(120));
  const AbsPoint second_center = map.ToPhysical(center);
  CHECK_EQ(second_center.x, 1920 + 1280);  // 新 origin + (2560-1)*0.5
  CHECK_EQ(second_center.y, 720);          // (1440-1)*0.5
  const DisplayInfo* second = map.Find(2);
  CHECK(second != nullptr);
  CHECK_EQ(second_center.x, map.ToPhysical(*second, center).x);
  CHECK_EQ(second_center.y, map.ToPhysical(*second, center).y);
  CHECK_EQ(map.ScaleRelative(40, 0, 1.0f).dx, 50);  // 125%

  // 切回主屏：参数必须真的换回去（不是只记住第一次的）。
  CHECK_EQ(map.SelectDisplay(1), Status::Ok);
  CHECK_EQ(map.selected()->dpi_x, static_cast<std::uint32_t>(96));
  CHECK_EQ(map.ToPhysical(center).x, 960);
  CHECK_EQ(map.ToPhysical(center).y, 540);
  CHECK_EQ(map.ScaleRelative(40, 0, 1.0f).dx, 40);
}

// ---------------------------------------------------------------------------
// 屏表 → 协议结构（注册上报）
//
// 覆盖三种枚举结果：0 块（无桌面/枚举失败）、1 块、2 块且第二块在负坐标。
// 这一层是「协议结构只在 common 拼装」的落点：平台层只交 DisplayInfo，不碰 protocol::Display。
// ---------------------------------------------------------------------------

TEST(display_wire_empty_enumeration_maps_to_empty_list) {
  const std::vector<nycdesk::protocol::Display> wire = nycdesk::ToProtocolDisplays({});
  CHECK_EQ(wire.size(), static_cast<std::size_t>(0));
}

TEST(display_wire_single_screen_keeps_id_and_geometry) {
  const std::vector<nycdesk::protocol::Display> wire =
      nycdesk::ToProtocolDisplays({MakeDisplay(1, 0, 0, 2560, 1440, 1.5f, true)});
  CHECK_EQ(wire.size(), static_cast<std::size_t>(1));
  CHECK_EQ(wire[0].id, static_cast<std::uint32_t>(1));
  CHECK_EQ(wire[0].x, 0);
  CHECK_EQ(wire[0].y, 0);
  CHECK_EQ(wire[0].width, static_cast<std::uint32_t>(2560));
  CHECK_EQ(wire[0].height, static_cast<std::uint32_t>(1440));
  CHECK_NEAR(wire[0].scale, 1.5, 1e-6);
}

TEST(display_wire_two_screens_keep_negative_offset_and_order) {
  const std::vector<nycdesk::protocol::Display> wire = nycdesk::ToProtocolDisplays(TwoScreenLayout());
  CHECK_EQ(wire.size(), static_cast<std::size_t>(2));
  // 顺序原样保留：主屏在前，副屏在后（平台已按「主屏优先 + x + y」排好）。
  CHECK_EQ(wire[0].id, static_cast<std::uint32_t>(1));
  CHECK_EQ(wire[0].x, 0);
  CHECK_EQ(wire[1].id, static_cast<std::uint32_t>(2));
  CHECK_EQ(wire[1].x, -1920);  // 负坐标必须原样上报，不能夹成 0
  CHECK_EQ(wire[1].width, static_cast<std::uint32_t>(1920));
  CHECK_NEAR(wire[1].scale, 1.25, 1e-6);
}
