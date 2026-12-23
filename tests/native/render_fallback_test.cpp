// NYCD-262 首帧自证与渲染后端降级的判据。
//
// 关键回归点（每一条都对应一种「写反了也编译得过、但现场就是黑屏/白窗」的错法）：
//   * 首帧判空 → 必须降级；首帧有内容 → 必须**不**降级（否则一台正常的机器也会被拖慢、
//     甚至被 GDI 兜底盖住真界面）；
//   * 抓屏失败（NoData，例如首帧超时）→ 也要降级，但日志要能和 Blank 分开；
//   * 软件渲染之后还是空 → 只能走 GDI：那是唯一不依赖引擎呈现路径的一级；
//   * GDI 之后不许再「降级」（否则日志会一直涨、界面一直重画）；
//   * 判据必须和 window_region_verdict 同一套（均匀白 = Blank），并且 luma 权重必须与
//     native/common/src/media/luma.hpp 一致 —— 两份权重各改一处，某些灰色会被一边判黑一边判亮。
//
// 怎么让它变红（本轮实测的两个方向，见 reports/NYCD-262.md）：
//   1. 把 NextRendererStage 的 Content 分支去掉（无条件降级）→ 3 条红；
//   2. 把均匀白的阈值从 ClassifyRegionSample 搬到本文件另写一套 → 采样用例红。

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/render_fallback.hpp"
#include "nycdesk/common/window_region_verdict.hpp"
// 只为了钉住「两份 luma 权重必须一致」；这是唯一被允许 include src/ 私有头的用例。
#include "../../native/common/src/media/luma.hpp"

namespace {

// 造一张 BGRA 图：fill(b, g, r) 决定每个像素的颜色。
std::vector<std::uint8_t> MakeBgra(int width, int height, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i + 0] = b;
    pixels[i + 1] = g;
    pixels[i + 2] = r;
    pixels[i + 3] = 0xff;
  }
  return pixels;
}

nycdesk::RegionSample UniformWhiteSample() {
  nycdesk::RegionSample sample;
  sample.measured = true;
  sample.mean = 255.0;
  sample.stddev = 0.0;
  sample.non_black = 1.0;
  return sample;
}

nycdesk::RegionSample TexturedSample() {
  nycdesk::RegionSample sample;
  sample.measured = true;
  sample.mean = 238.0;
  sample.stddev = 44.0;
  sample.non_black = 1.0;
  return sample;
}

}  // namespace

// ---- 判据本身：采样 + 分类 ----

TEST(render_fallback_luma_matches_media_helper) {
  // 同一个像素在两处必须得到同一个 luma。灰阶、纯色、带饱和都覆盖一遍。
  const std::uint8_t cases[][4] = {
      {0, 0, 0, 0xff},   {255, 255, 255, 0xff}, {0, 0, 255, 0xff},
      {255, 0, 0, 0xff}, {0, 255, 0, 0xff},     {128, 64, 200, 0xff},
  };
  for (const auto& pixel : cases) {
    const std::uint32_t ours = nycdesk::LumaFromBgra(pixel);
    const std::uint32_t theirs = nycdesk::media::detail::LumaOf(pixel);
    CHECK_EQ(ours, theirs);
  }
}

TEST(render_fallback_uniform_white_frame_is_blank) {
  // 这就是现场的像素：整块 255。判据必须说「空白」，即使用户的浅色主题也是大面积白。
  const int width = 64;
  const int height = 48;
  const std::vector<std::uint8_t> pixels = MakeBgra(width, height, 255, 255, 255);
  const nycdesk::RegionSample sample =
      nycdesk::SampleRegionFromBgra(pixels.data(), width, height, width * 4, 0);
  CHECK(sample.measured);
  CHECK_NEAR(sample.mean, 255.0, 0.01);
  CHECK_NEAR(sample.stddev, 0.0, 0.001);
  CHECK_NEAR(sample.non_black, 1.0, 0.0001);
  CHECK(nycdesk::ClassifyRegionSample(sample) == nycdesk::RegionContent::Blank);
}

TEST(render_fallback_uniform_black_frame_is_blank) {
  const int width = 32;
  const int height = 32;
  const std::vector<std::uint8_t> pixels = MakeBgra(width, height, 0, 0, 0);
  const nycdesk::RegionSample sample =
      nycdesk::SampleRegionFromBgra(pixels.data(), width, height, width * 4, 1);
  CHECK(sample.measured);
  CHECK_NEAR(sample.non_black, 0.0, 0.0001);
  CHECK(nycdesk::ClassifyRegionSample(sample) == nycdesk::RegionContent::Blank);
}

TEST(render_fallback_textured_frame_is_content) {
  // 半屏白 + 半屏黑：真正的界面上总有文字/边框，stddev 会被顶起来。
  const int width = 64;
  const int height = 64;
  std::vector<std::uint8_t> pixels = MakeBgra(width, height, 255, 255, 255);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width / 2; ++x) {
      const std::size_t i = (static_cast<std::size_t>(y) * width + x) * 4;
      pixels[i + 0] = 0;
      pixels[i + 1] = 0;
      pixels[i + 2] = 0;
    }
  }
  const nycdesk::RegionSample sample =
      nycdesk::SampleRegionFromBgra(pixels.data(), width, height, width * 4, 1);
  CHECK(sample.measured);
  CHECK_NEAR(sample.non_black, 0.5, 0.01);
  CHECK(nycdesk::ClassifyRegionSample(sample) == nycdesk::RegionContent::Content);
}

TEST(render_fallback_sample_without_pixels_is_not_measured) {
  // 抓不到帧时不许说「内容是黑的」：measured=0 才是「没测出来」。
  const nycdesk::RegionSample sample = nycdesk::SampleRegionFromBgra(nullptr, 10, 10, 40, 1);
  CHECK(!sample.measured);
  CHECK(nycdesk::ClassifyRegionSample(sample) == nycdesk::RegionContent::NoData);
}

TEST(render_fallback_window_frame_uniform_offwhite_is_blank) {
  // 实测现场：Material 3 的 Scaffold 背景是 #FEF7FF，luma≈250.0 —— 用视频帧那道 250 的门槛
  // 会把它判成「有内容」，于是整条降级阶梯一次都不触发（本机白窗实验台踩到过）。
  nycdesk::RegionSample sample;
  sample.measured = true;
  sample.mean = 249.96;
  sample.stddev = 0.19;
  sample.non_black = 1.0;
  CHECK(nycdesk::JudgeWindowFrame(sample) == nycdesk::RegionContent::Blank);
}

TEST(render_fallback_window_frame_uniform_any_brightness_is_blank) {
  // 任何纯色（中灰、纯白、纯黑）都是「没有内容」：窗口级证据里没有 YUV 噪声。
  for (const double mean : {0.0, 12.0, 128.0, 240.0, 255.0}) {
    nycdesk::RegionSample sample;
    sample.measured = true;
    sample.mean = mean;
    sample.stddev = 0.0;
    sample.non_black = mean > 16.0 ? 1.0 : 0.0;
    CHECK(nycdesk::JudgeWindowFrame(sample) == nycdesk::RegionContent::Blank);
  }
}

TEST(render_fallback_window_frame_texture_is_content) {
  nycdesk::RegionSample sample;
  sample.measured = true;
  sample.mean = 245.0;
  sample.stddev = 16.3;  // 模板 App 首帧实测
  sample.non_black = 1.0;
  CHECK(nycdesk::JudgeWindowFrame(sample) == nycdesk::RegionContent::Content);
}

TEST(render_fallback_window_frame_unmeasured_is_nodata) {
  CHECK(nycdesk::JudgeWindowFrame(nycdesk::RegionSample()) == nycdesk::RegionContent::NoData);
}

TEST(render_fallback_exposed_round_is_never_skipped) {
  for (int skips = 0; skips < 5; ++skips) {
    CHECK(!nycdesk::ShouldSkipHealthRound(true, skips));
  }
}

TEST(render_fallback_occluded_round_is_skipped_up_to_the_cap) {
  // 被遮挡时抓到的是别人的像素：前 3 次跳过重试，第 4 次才认账（不许永久卡住自证）。
  CHECK(nycdesk::ShouldSkipHealthRound(false, 0));
  CHECK(nycdesk::ShouldSkipHealthRound(false, nycdesk::kMaxOcclusionSkips - 1));
  CHECK(!nycdesk::ShouldSkipHealthRound(false, nycdesk::kMaxOcclusionSkips));
}

// ---- 阶梯 ----

TEST(render_fallback_content_first_frame_does_not_fall_back) {
  // 最容易被写反的一条：正常机器必须原地不动。
  for (const nycdesk::RendererStage stage :
       {nycdesk::RendererStage::kDefault, nycdesk::RendererStage::kReinitSurface,
        nycdesk::RendererStage::kSoftwareRenderer, nycdesk::RendererStage::kGdiFallback}) {
    CHECK(nycdesk::NextRendererStage(stage, nycdesk::RegionContent::Content) == stage);
  }
}

TEST(render_fallback_blank_first_frame_walks_the_ladder) {
  CHECK(nycdesk::NextRendererStage(nycdesk::RendererStage::kDefault, nycdesk::RegionContent::Blank) ==
        nycdesk::RendererStage::kReinitSurface);
  CHECK(nycdesk::NextRendererStage(nycdesk::RendererStage::kReinitSurface, nycdesk::RegionContent::Blank) ==
        nycdesk::RendererStage::kSoftwareRenderer);
  CHECK(nycdesk::NextRendererStage(nycdesk::RendererStage::kSoftwareRenderer, nycdesk::RegionContent::Blank) ==
        nycdesk::RendererStage::kGdiFallback);
  // GDI 是终点：用户已经看得到字了，再降没有意义。
  CHECK(nycdesk::NextRendererStage(nycdesk::RendererStage::kGdiFallback, nycdesk::RegionContent::Blank) ==
        nycdesk::RendererStage::kGdiFallback);
}

TEST(render_fallback_first_frame_timeout_also_falls_back) {
  // 首帧超时（抓不到像素）与空白在用户眼里是同一件事，都必须降级；
  // 区别只在日志的 verdict 上（NoData vs Blank），排障时要能分开。
  CHECK(nycdesk::NextRendererStage(nycdesk::RendererStage::kDefault, nycdesk::RegionContent::NoData) ==
        nycdesk::RendererStage::kReinitSurface);
}

TEST(render_fallback_software_failure_reaches_gdi) {
  nycdesk::RendererStage stage = nycdesk::RendererStage::kDefault;
  int steps = 0;
  while (!nycdesk::RendererStagePresentsUi(stage) && steps < 10) {
    stage = nycdesk::NextRendererStage(stage, nycdesk::RegionContent::Blank);
    ++steps;
  }
  CHECK(nycdesk::RendererStagePresentsUi(stage));
  CHECK_EQ(steps, 3);  // default → reinit → software → gdi，三步，不能多也不能少
}

TEST(render_fallback_recovery_mid_ladder_stays) {
  // 重建表面之后出画了：停在 reinit_surface，不许继续往软件/GDI 走。
  const nycdesk::RendererStage stage = nycdesk::RendererStage::kReinitSurface;
  CHECK(nycdesk::NextRendererStage(stage, nycdesk::RegionContent::Content) == stage);
  CHECK(!nycdesk::RendererStagePresentsUi(stage));
}

TEST(render_fallback_stage_names_and_override_values) {
  CHECK(std::string(nycdesk::RendererStageName(nycdesk::RendererStage::kDefault)) == "default");
  CHECK(std::string(nycdesk::RendererStageName(nycdesk::RendererStage::kReinitSurface)) == "reinit_surface");
  CHECK(std::string(nycdesk::RendererStageName(nycdesk::RendererStage::kSoftwareRenderer)) == "software");
  CHECK(std::string(nycdesk::RendererStageName(nycdesk::RendererStage::kGdiFallback)) == "gdi");

  CHECK(nycdesk::RendererStageFromValue("software") == nycdesk::RendererStage::kSoftwareRenderer);
  CHECK(nycdesk::RendererStageFromValue("gdi") == nycdesk::RendererStage::kGdiFallback);
  CHECK(nycdesk::RendererStageFromValue("reinit_surface") == nycdesk::RendererStage::kReinitSurface);
  // 拼错不许把程序弄成「起不来」：退回默认路径。
  CHECK(nycdesk::RendererStageFromValue("swift-shader") == nycdesk::RendererStage::kDefault);
  CHECK(nycdesk::RendererStageFromValue("") == nycdesk::RendererStage::kDefault);
}

TEST(render_fallback_log_lines_are_stable) {
  // 日志是现场唯一带得出来的东西，格式要逐字节稳定（判据、灰度、状态都要在）。
  const std::string health = nycdesk::FormatRenderHealthLog(
      nycdesk::RendererStage::kDefault, nycdesk::RegionContent::Blank, UniformWhiteSample());
  CHECK(health ==
        "render_health stage=default verdict=Blank measured=1 mean=255.0 stddev=0.00 non_black=1.0000");

  const std::string fallback = nycdesk::FormatRendererFallbackLog(
      nycdesk::RendererStage::kDefault, nycdesk::RendererStage::kReinitSurface,
      nycdesk::RegionContent::Blank, UniformWhiteSample());
  CHECK(fallback ==
        "renderer_fallback reason=first_frame_not_presented from=default to=reinit_surface "
        "verdict=Blank measured=1 mean=255.0 stddev=0.00 non_black=1.0000");

  const std::string timeout = nycdesk::FormatRenderHealthLog(
      nycdesk::RendererStage::kDefault, nycdesk::RegionContent::NoData, nycdesk::RegionSample());
  CHECK(timeout == "render_health stage=default verdict=NoData measured=0");
}

TEST(render_fallback_leg_log_names_the_leg) {
  // 两条腿的日志必须能分开读：只写「verdict=Blank」不说明是哪条腿给的。
  const std::string leg = nycdesk::FormatRenderHealthLegLog(
      "printwindow", nycdesk::RendererStage::kDefault, nycdesk::RegionContent::Content, TexturedSample());
  CHECK(leg.find("leg=printwindow") != std::string::npos);
  CHECK(leg.find("verdict=Content") != std::string::npos);
}

TEST(render_fallback_textured_health_line_stays_content) {
  const std::string health = nycdesk::FormatRenderHealthLog(
      nycdesk::RendererStage::kDefault, nycdesk::ClassifyRegionSample(TexturedSample()), TexturedSample());
  CHECK(health.find("verdict=Content") != std::string::npos);
}

TEST(render_fallback_software_stage_requires_process_relaunch) {
  // 软件渲染开关在引擎创建那一刻就被读走，所以这一级必须换引擎；而换引擎只能换进程 ——
  // 同进程换引擎会让旧引擎的 Dart 在插件通道已经消失之后继续跑（托盘就是这么坏的），
  // 新引擎的 main() 还会再跑一遍（第二个宿主、第二份 DLL）。
  CHECK(nycdesk::RequiresProcessRelaunch(nycdesk::RendererStage::kSoftwareRenderer));
  // 其余三级都不许重启进程：重建表面是原地 resize，GDI 兜底是自绘面板，default 什么都不做。
  CHECK(!nycdesk::RequiresProcessRelaunch(nycdesk::RendererStage::kDefault));
  CHECK(!nycdesk::RequiresProcessRelaunch(nycdesk::RendererStage::kReinitSurface));
  CHECK(!nycdesk::RequiresProcessRelaunch(nycdesk::RendererStage::kGdiFallback));
  // 与「谁接管界面」是两件事：软件渲染仍然由引擎呈现，只是换了进程。
  CHECK(!nycdesk::RendererStagePresentsUi(nycdesk::RendererStage::kSoftwareRenderer));
}
