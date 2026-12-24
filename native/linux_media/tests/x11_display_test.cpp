// x11_display 套件：RandR 屏表的字段、id 分配与「主屏原点」语义。
//
// 断言口径与 Windows 侧一致（id 从 1 起、主屏在前、其余按 (x, y) 升序），
// 不用 mock 顶替 RandR —— SetMonitor 是 X server 核心能力，Xvfb 上也成立，
// 所以这里断的是真实枚举结果，不是夹具自说自话。

#include "mini_test.hpp"
#include "x11_test_env.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "display_enum.hpp"
#include "nycdesk/platform/display.hpp"
#include "x11_display_opener.hpp"

namespace {

using nycdesk::DisplayInfo;
using nycdesk::linux_media::EnumerateMonitors;
using nycdesk::linux_media::FindMonitor;
using nycdesk::linux_media::MonitorGeometry;
// x11_test 的夹具（ScreenSize/RequireDisplay/PatternWindow/…）整组引入：
// 四个套件都要其中三四项，逐个 using 会让每个文件都抄一份同样的清单。
using namespace nycdesk::linux_media::x11_test;
using nycdesk::platform::EnumerateDisplays;

void PrintDisplays(const std::vector<DisplayInfo>& displays) {
  for (const DisplayInfo& display : displays) {
    std::fprintf(stdout, "  display[id=%u %ux%u at (%d,%d) primary=%d scale=%.2f name=%s]\n", display.id,
                 display.width, display.height, display.x, display.y, display.primary ? 1 : 0,
                 static_cast<double>(display.scale), display.name.c_str());
  }
}

// 表要满足 DisplayMap::SetDisplays 的三条前置：主屏至多一块、id 唯一、矩形互不重叠。
// 不在平台目录里 include display_map.hpp（边界规则 ②），所以这里只核对形状；
// 归一化/落点数学的验证在 native/common 的 display_map 套件里。
void CheckLayoutInvariants(const std::vector<DisplayInfo>& displays) {
  unsigned primary_count = 0;
  for (std::size_t index = 0; index < displays.size(); ++index) {
    if (displays[index].primary) {
      ++primary_count;
    }
    CHECK(displays[index].width > 0);
    CHECK(displays[index].height > 0);
    CHECK(displays[index].id != 0);
    for (std::size_t other = index + 1; other < displays.size(); ++other) {
      CHECK(displays[index].id != displays[other].id);
      const std::int64_t left_a = displays[index].x;
      const std::int64_t left_b = displays[other].x;
      const std::int64_t right_a = left_a + displays[index].width;
      const std::int64_t right_b = left_b + displays[other].width;
      const std::int64_t top_a = displays[index].y;
      const std::int64_t top_b = displays[other].y;
      const std::int64_t bottom_a = top_a + displays[index].height;
      const std::int64_t bottom_b = top_b + displays[other].height;
      const bool overlap_x = std::min(right_a, right_b) - std::max(left_a, left_b) > 0;
      const bool overlap_y = std::min(bottom_a, bottom_b) - std::max(top_a, top_b) > 0;
      CHECK(!(overlap_x && overlap_y));
    }
  }
  CHECK(primary_count <= 1);
}

}  // namespace

TEST(x11_display_single_screen_matches_root_geometry) {
  if (!RequireDisplay("x11_display_single_screen_matches_root_geometry")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  CHECK(screen.width > 0);

  const std::vector<DisplayInfo> displays = EnumerateDisplays();
  PrintDisplays(displays);
  CHECK_EQ(displays.size(), 1u);
  if (displays.size() != 1) {
    return;
  }
  CHECK_EQ(displays[0].id, 1u);
  CHECK_EQ(displays[0].x, 0);
  CHECK_EQ(displays[0].y, 0);
  CHECK_EQ(displays[0].width, screen.width);
  CHECK_EQ(displays[0].height, screen.height);
  // Xvfb 没设 primary output，RandR 会把唯一的 monitor 报成 primary=0 —— 这是服务器的真实状态，
  // 平台层不替它编一个主屏。此时表首仍在 (0,0)（X 根坐标恒从 0,0 起），
  // DisplayMap::SetDisplays 的「无主屏则取表首」回退就落在同一块屏上。
  // 有 primary output 的真实桌面会在这里拿到 primary=1，两种都不违反 SetDisplays 的前置。
  std::fprintf(stdout, "  xvfb 单屏 primary=%d（无 primary output 时为 0）\n", displays[0].primary ? 1 : 0);
  CheckLayoutInvariants(displays);
  // X11 没有按显示器生效的缩放：如实报 1.0 / 96dpi（见 display_enum.hpp 的语义差异说明）。
  CHECK_EQ(displays[0].scale, 1.0f);
  CHECK_EQ(displays[0].dpi_x, 96u);
  CHECK_EQ(displays[0].dpi_y, 96u);
}

TEST(x11_display_two_monitors_have_expected_geometry) {
  if (!RequireDisplay("x11_display_two_monitors_have_expected_geometry")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  {
    TwoMonitorFixture fixture(screen.width, screen.height, false);
    CHECK(fixture.ok());
    if (!fixture.ok()) {
      return;
    }

    const std::vector<DisplayInfo> displays = EnumerateDisplays();
    PrintDisplays(displays);
    CHECK_EQ(displays.size(), 2u);
    if (displays.size() != 2) {
      return;
    }
    CHECK_EQ(displays[0].id, 1u);
    CHECK(displays[0].primary);
    CHECK_EQ(displays[0].x, 0);
    CHECK_EQ(displays[0].y, 0);
    CHECK_EQ(displays[0].width, fixture.half());
    CHECK_EQ(displays[0].height, screen.height);
    CHECK_EQ(displays[1].id, 2u);
    CHECK(!displays[1].primary);
    CHECK_EQ(displays[1].x, static_cast<std::int32_t>(fixture.half()));
    CHECK_EQ(displays[1].y, 0);
    CHECK_EQ(displays[1].width, fixture.half());
    CHECK_EQ(displays[1].height, screen.height);
    CheckLayoutInvariants(displays);
  }

  // 夹具析构必须把 SetMonitor 造出来的两块屏删掉：留在共享 X server 上，后续用例
  // 会看到两套屏（单屏用例就会「莫名其妙」地枚举到 3 块）。这条断言把清理变成事实。
  const std::vector<DisplayInfo> restored = EnumerateDisplays();
  CHECK_EQ(restored.size(), 1u);
}

TEST(x11_display_primary_not_at_origin_is_translated) {
  if (!RequireDisplay("x11_display_primary_not_at_origin_is_translated")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  // 主屏在**右边**：X11 根坐标里它是 (640,0)，而 wire 上没有 primary 位，
  // 三端靠「主屏 = (0,0)」判定主屏（docs/contracts.md §4）。平移必须让它回到 (0,0)。
  TwoMonitorFixture fixture(screen.width, screen.height, true);
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }

  const std::vector<DisplayInfo> displays = EnumerateDisplays();
  PrintDisplays(displays);
  CHECK_EQ(displays.size(), 2u);
  if (displays.size() != 2) {
    return;
  }
  CHECK(displays[0].primary);
  CHECK_EQ(displays[0].id, 1u);
  CHECK_EQ(displays[0].x, 0);
  CHECK_EQ(displays[0].y, 0);
  CHECK_EQ(displays[0].width, fixture.half());
  CHECK(!displays[1].primary);
  CHECK_EQ(displays[1].x, -static_cast<std::int32_t>(fixture.half()));
  CHECK_EQ(displays[1].y, 0);
  CheckLayoutInvariants(displays);
}

TEST(x11_display_find_monitor_semantics) {
  // 纯逻辑，不需要 X server：0 是主屏别名、未知 id 返回空、空表不崩。
  std::vector<MonitorGeometry> monitors(2);
  monitors[0].id = 1;
  monitors[0].width = 640;
  monitors[0].height = 800;
  monitors[0].primary = true;
  monitors[1].id = 2;
  monitors[1].x = 640;
  monitors[1].width = 640;
  monitors[1].height = 800;

  CHECK(FindMonitor(monitors, 0) == &monitors[0]);
  CHECK(FindMonitor(monitors, 1) == &monitors[0]);
  CHECK(FindMonitor(monitors, 2) == &monitors[1]);
  CHECK(FindMonitor(monitors, 9) == nullptr);

  std::vector<MonitorGeometry> empty;
  CHECK(FindMonitor(empty, 0) == nullptr);

  // 没有一块自称主屏（虚拟显示器驱动常见）→ 0 退回表首，别让「0 = 主屏」变成空指针。
  std::vector<MonitorGeometry> anonymous = monitors;
  anonymous[0].primary = false;
  CHECK(FindMonitor(anonymous, 0) == &anonymous[0]);
}

TEST(x11_display_without_display_is_empty_table) {
  // 平台门面的契约是「枚举失败返回空表、不抛异常」：DISPLAY 不可用时正是这条路径。
  const ScopedEnv no_display("DISPLAY");

  CHECK(EnumerateMonitors().empty());
  CHECK(EnumerateDisplays().empty());
}

// 枚举路径自己开连接：X server 在枚举窗口消失时不能让进程 exit(1)（NYCD-352 F-08）。
TEST(x11_display_enumerate_survives_x_io_error) {
  if (!RequireDisplay("x11_display_enumerate_survives_x_io_error")) {
    return;
  }
  nycdesk::linux_media::ScopedDisplayOpener opener(&OpenDisplayWithDeadFd);
  CHECK(EnumerateMonitors().empty());
}
