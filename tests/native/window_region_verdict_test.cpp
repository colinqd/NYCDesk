// NYCD-243 判据单测：同一块矩形的「窗口捕获 vs 显示器捕获」怎么归因。
//
// 关键回归点：
//   * 纯白界面（本项目的浅色主题）必须判 Content，不能因为「亮」就判空白——
//     判空白的条件是「没有纹理」且「均匀亮/暗」，两者缺一不可；
//   * 非法/未取到帧（measured=false）必须判 NoData，不能当成「内容是黑的」；
//   * 两路都取到且都是均匀面 → no-content（窗口没画）；
//   * 窗口捕获有纹理、显示器捕获是均匀面 → window-only-content（内容在窗口表面、
//     没进合成，典型是独立翻转/覆盖平面），这条正是 NYCD-243 要区分的那一格；
//   * 只剩一路时不许硬判「窗口没画」：亮度均匀就 no-content，有纹理只能 partial。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/common/window_region_verdict.hpp"

namespace {

nycdesk::RegionSample Sample(bool measured, double mean, double stddev, double non_black) {
  nycdesk::RegionSample sample;
  sample.measured = measured;
  sample.mean = mean;
  sample.stddev = stddev;
  sample.non_black = non_black;
  return sample;
}

nycdesk::RegionSample UniformWhite() { return Sample(true, 255.0, 0.2, 0.0); }
nycdesk::RegionSample UniformBlack() { return Sample(true, 0.4, 0.1, 0.0); }
nycdesk::RegionSample UiContent() { return Sample(true, 242.2, 30.1, 0.724); }
nycdesk::RegionSample Unmeasured() { return Sample(false, 0.0, 0.0, 0.0); }

}  // namespace

TEST(window_region_verdict_unmeasured_is_no_data) {
  CHECK_EQ(nycdesk::ClassifyRegionSample(Unmeasured()), nycdesk::RegionContent::NoData);
}

TEST(window_region_verdict_uniform_white_is_blank) {
  CHECK_EQ(nycdesk::ClassifyRegionSample(UniformWhite()), nycdesk::RegionContent::Blank);
}

TEST(window_region_verdict_uniform_black_is_blank) {
  CHECK_EQ(nycdesk::ClassifyRegionSample(UniformBlack()), nycdesk::RegionContent::Blank);
}

TEST(window_region_verdict_bright_with_texture_is_content) {
  // 平均 250 但 stddev 12：大面积留白 + 文字/边框，是真实界面，不是空白。
  CHECK_EQ(nycdesk::ClassifyRegionSample(Sample(true, 250.0, 12.0, 0.5)),
           nycdesk::RegionContent::Content);
}

TEST(window_region_verdict_light_ui_with_panels_is_content) {
  // 现场实测（Chrome/记事本窗口）的统计量，必须判有内容。
  CHECK_EQ(nycdesk::ClassifyRegionSample(Sample(true, 246.5, 9.5, 1.0)),
           nycdesk::RegionContent::Content);
  CHECK_EQ(nycdesk::ClassifyRegionSample(UiContent()), nycdesk::RegionContent::Content);
}

TEST(window_region_verdict_dark_with_texture_is_content) {
  CHECK_EQ(nycdesk::ClassifyRegionSample(Sample(true, 30.0, 25.0, 0.9)),
           nycdesk::RegionContent::Content);
}

TEST(window_region_verdict_both_blank_is_no_content) {
  CHECK_EQ(nycdesk::CompareRegionSamples(UniformWhite(), UniformWhite()),
           nycdesk::RegionComparison::NoContent);
  CHECK_EQ(nycdesk::CompareRegionSamples(UniformBlack(), UniformBlack()),
           nycdesk::RegionComparison::NoContent);
  CHECK_EQ(nycdesk::CompareRegionSamples(UniformWhite(), UniformBlack()),
           nycdesk::RegionComparison::NoContent);
}

TEST(window_region_verdict_window_content_display_blank_is_window_only) {
  CHECK_EQ(nycdesk::CompareRegionSamples(UiContent(), UniformWhite()),
           nycdesk::RegionComparison::WindowOnlyContent);
}

TEST(window_region_verdict_window_blank_display_content_is_display_only) {
  CHECK_EQ(nycdesk::CompareRegionSamples(UniformWhite(), UiContent()),
           nycdesk::RegionComparison::DisplayOnlyContent);
}

TEST(window_region_verdict_both_content_is_all_content) {
  CHECK_EQ(nycdesk::CompareRegionSamples(UiContent(), UiContent()),
           nycdesk::RegionComparison::AllContent);
}

TEST(window_region_verdict_nothing_measured_is_capture_failed) {
  CHECK_EQ(nycdesk::CompareRegionSamples(Unmeasured(), Unmeasured()),
           nycdesk::RegionComparison::CaptureFailed);
}

TEST(window_region_verdict_display_blank_window_unmeasured_is_no_content) {
  CHECK_EQ(nycdesk::CompareRegionSamples(Unmeasured(), UniformWhite()),
           nycdesk::RegionComparison::NoContent);
}

TEST(window_region_verdict_display_content_window_unmeasured_is_partial) {
  // 只有显示器一路时，窗口里到底有没有内容无法判断——不许写成「有内容」或「没内容」。
  CHECK_EQ(nycdesk::CompareRegionSamples(Unmeasured(), UiContent()),
           nycdesk::RegionComparison::Partial);
}

TEST(window_region_verdict_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::RegionComparisonName(nycdesk::RegionComparison::NoContent)),
           std::string("no-content"));
  CHECK_EQ(std::string(nycdesk::RegionComparisonName(nycdesk::RegionComparison::WindowOnlyContent)),
           std::string("window-only-content"));
  CHECK_EQ(std::string(nycdesk::RegionContentName(nycdesk::RegionContent::Blank)),
           std::string("Blank"));
}
