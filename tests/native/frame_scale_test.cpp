// 降规格的尺寸决策（suite: frame_scale）。
//
// 为什么这些断言值得单独一组：缩放的目标尺寸错一位，编码器要么直接拒绝（奇数宽高），
// 要么悄悄把画面拉歪。这类错误在真机上的表现是「画面变形」或「编不动」，而日志里
// 只有一行「编码失败」，没人会想到是宽高算错了。
//
// 覆盖矩阵：
//   * 按 max_width 缩（1080p → 640，等比、偶数）；
//   * 按倍率缩（0.5 / 0.25），倍率超界时的夹取（0.1 → 0.25，1.5 → 1.0 等于不缩）；
//   * 目标不小于源 → 不缩（放大没有场景，且码率更高）；
//   * 奇数宽高 → 偶数对齐（H.264 的 4:2:0 色度按 2x2 采样）；
//   * 下限（kMinScaleDimension）与极端长条：宁可不动，也不产出没法用的画面；
//   * 非法输入（0 宽高 / 空指针）→ 不缩，且不写输出参数。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/frame_scale.hpp"

namespace {

nycdesk::media::ScaleRequest MaxWidth(std::uint32_t pixels) {
  nycdesk::media::ScaleRequest request;
  request.max_width = pixels;
  return request;
}

nycdesk::media::ScaleRequest Factor(double factor) {
  nycdesk::media::ScaleRequest request;
  request.factor = factor;
  return request;
}

}  // namespace

TEST(frame_scale_max_width_keeps_aspect_and_even) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(nycdesk::media::ComputeScaledSize(1920, 1080, MaxWidth(640), &width, &height));
  CHECK_EQ(width, 640u);
  CHECK_EQ(height, 360u);
}

TEST(frame_scale_max_width_larger_than_source_does_not_scale) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(!nycdesk::media::ComputeScaledSize(1280, 720, MaxWidth(1920), &width, &height));
}

TEST(frame_scale_factor_halves_both_axes) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(nycdesk::media::ComputeScaledSize(1600, 900, Factor(0.5), &width, &height));
  CHECK_EQ(width, 800u);
  CHECK_EQ(height, 450u);
}

TEST(frame_scale_factor_is_clamped_to_documented_range) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // 0.1 被夹到 0.25：1920 × 0.25 = 480。真按 0.1 缩会得到 192 —— 这条断言专门钉夹取。
  CHECK(nycdesk::media::ComputeScaledSize(1920, 1080, Factor(0.1), &width, &height));
  CHECK_EQ(width, 480u);
  CHECK_EQ(height, 270u);
  // 1.5 被夹到 1.0 = 不缩。
  CHECK(!nycdesk::media::ComputeScaledSize(1920, 1080, Factor(1.5), &width, &height));
}

TEST(frame_scale_odd_dimensions_round_to_even) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // 1366×768 的一半是 683×384：683 必须落到 682，高度按最终宽度重算 → 382。
  CHECK(nycdesk::media::ComputeScaledSize(1366, 768, Factor(0.5), &width, &height));
  CHECK_EQ(width, 682u);
  CHECK_EQ(height, 382u);
  CHECK_EQ(width % 2u, 0u);
  CHECK_EQ(height % 2u, 0u);
}

TEST(frame_scale_tiny_request_clamps_up_to_the_minimum) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // 请求缩到 8px：夹到下限 16，而不是产出一张 8px 的"没画面"。
  CHECK(nycdesk::media::ComputeScaledSize(40, 40, MaxWidth(8), &width, &height));
  CHECK_EQ(width, 16u);
  CHECK_EQ(height, 16u);
  CHECK(width >= nycdesk::media::kMinScaleDimension);
}

TEST(frame_scale_extreme_aspect_is_refused) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // 4000×20 的长条缩到 1000 宽之后高度只剩 5px —— 缩了也没有可用画面，宁可不动。
  CHECK(!nycdesk::media::ComputeScaledSize(4000, 20, MaxWidth(1000), &width, &height));
}

TEST(frame_scale_invalid_input_writes_nothing) {
  std::uint32_t width = 777;
  std::uint32_t height = 888;
  CHECK(!nycdesk::media::ComputeScaledSize(0, 0, MaxWidth(640), &width, &height));
  CHECK_EQ(width, 777u);
  CHECK_EQ(height, 888u);
  CHECK(!nycdesk::media::ComputeScaledSize(1920, 1080, nycdesk::media::ScaleRequest{}, &width,
                                          &height));
  CHECK_EQ(width, 777u);
  CHECK(!nycdesk::media::ComputeScaledSize(1920, 1080, MaxWidth(640), nullptr, &height));
}
