#include "nycdesk/unlock/credential_stage.hpp"

namespace nycdesk {
namespace unlock {
namespace {

// 亮边阈值：错误态按钮边框实测 luma ≈ 138（#8a8a8a），锁屏背景 ≈ 26（#1a1a1a）。
constexpr int kBrightLuma = 90;
// 「确定」按钮实测 120×37（1920×1080 帧，x 900..1020、y 665..702）。
constexpr long kButtonMinWidth = 80;
constexpr long kButtonMaxWidth = 180;
constexpr long kButtonMinHeight = 20;
constexpr long kButtonMaxHeight = 60;
// 口令框比按钮宽一倍以上。
constexpr long kPasswordMinWidth = 200;
// 只看屏幕竖直中段偏下这一带：头像与用户名在 0.55 以上，登录选项在 0.75 以下。
constexpr long kBandTopPercent = 55;
constexpr long kBandBottomPercent = 75;

int Luma(const std::uint8_t* pixel) {
  return (pixel[2] * 299 + pixel[1] * 587 + pixel[0] * 114) / 1000;
}

struct Run {
  long start{0};
  long length{0};
};

Run LongestBrightRun(const std::uint8_t* row, long width) {
  Run best;
  long start = -1;
  for (long x = 0; x < width; ++x) {
    if (Luma(row + x * 4) >= kBrightLuma) {
      if (start < 0) {
        start = x;
      }
      const long length = x - start + 1;
      if (length > best.length) {
        best.start = start;
        best.length = length;
      }
    } else {
      start = -1;
    }
  }
  return best;
}

}  // namespace

StageVerdict ClassifyCredentialStage(const std::uint8_t* pixels, long width, long height) {
  StageVerdict verdict;
  if (pixels == nullptr || width <= 0 || height <= 0) {
    return verdict;
  }
  const long stride = width * 4;
  const long top = height * kBandTopPercent / 100;
  const long bottom = height * kBandBottomPercent / 100;
  const long center = width / 2;
  const long center_slack = width / 8;

  // 先找「确定」按钮：同一带里两条宽度合规、竖直相距 20..60px 的亮边。
  // 圆角矩形的上下两条边各是一整条亮线，中间是暗的 —— 这个「两条线 + 中间空」的
  // 形状是按钮独有的，口令框的边框在带里只有一条（另一条在带外或宽度超限）。
  long first_top = -1;
  long first_left = 0;
  long first_right = 0;
  long widest = 0;
  for (long y = top; y < bottom; ++y) {
    const Run run = LongestBrightRun(pixels + y * stride, width);
    if (run.length > widest) {
      widest = run.length;
    }
    if (run.length < kButtonMinWidth || run.length > kButtonMaxWidth) {
      continue;
    }
    const long run_center = run.start + run.length / 2;
    if (run_center < center - center_slack || run_center > center + center_slack) {
      continue;
    }
    if (first_top < 0) {
      first_top = y;
      first_left = run.start;
      first_right = run.start + run.length;
      continue;
    }
    const long gap = y - first_top;
    if (gap < kButtonMinHeight || gap > kButtonMaxHeight) {
      continue;
    }
    verdict.stage = CredentialStage::Error;
    verdict.button_left = first_left;
    verdict.button_top = first_top;
    verdict.button_width = first_right - first_left;
    verdict.button_height = gap;
    return verdict;
  }
  if (widest >= kPasswordMinWidth) {
    verdict.stage = CredentialStage::Password;
  }
  return verdict;
}

const char* CredentialStageName(CredentialStage stage) {
  switch (stage) {
    case CredentialStage::Password:
      return "password";
    case CredentialStage::Error:
      return "error";
    default:
      return "unknown";
  }
}

}  // namespace unlock
}  // namespace nycdesk
