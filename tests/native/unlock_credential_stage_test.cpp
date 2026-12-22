// 凭据面状态判定的纯逻辑单测。
//
// 判错的两种后果都很贵：把错误态当口令框 → 继续往一个没有输入框的界面上打字，
// 提交空口令，错误态再生一次（2026-12-22 的死循环）；把口令框当错误态 → 往
// 「登录选项」那一片乱点，可能把用户切到别的登录方式。所以两种形状都要钉住。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"

#include "nycdesk/unlock/credential_stage.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

constexpr long kWidth = 1920;
constexpr long kHeight = 1080;

// 锁屏背景色（实测 #1a1a1a 量级）。
constexpr std::uint8_t kBackground = 0x1a;
// 亮边（实测 #8a8a8a 量级）。
constexpr std::uint8_t kBorder = 0x8a;

struct Frame {
  std::vector<std::uint8_t> pixels;

  Frame() : pixels(static_cast<std::size_t>(kWidth * kHeight * 4), kBackground) {}

  void Fill(long left, long top, long width, long height, std::uint8_t value) {
    for (long y = top; y < top + height; ++y) {
      for (long x = left; x < left + width; ++x) {
        const std::size_t index = static_cast<std::size_t>((y * kWidth + x) * 4);
        pixels[index] = value;
        pixels[index + 1] = value;
        pixels[index + 2] = value;
        pixels[index + 3] = 0xFF;
      }
    }
  }

  // 圆角矩形的近似：只画上下两条边（判定只看横线，圆角在真实帧里把两端吃掉几像素）。
  void Outline(long left, long top, long width, long height) {
    Fill(left, top, width, 2, kBorder);
    Fill(left, top + height - 2, width, 2, kBorder);
  }

  StageVerdict Classify() const {
    return ClassifyCredentialStage(pixels.data(), kWidth, kHeight);
  }
};

}  // namespace

TEST(unlock_credential_stage_detects_error_button) {
  // 2026-12-22 现场实测几何：x 900..1020、y 665..702（上下边各 2px，间距 36）。
  Frame frame;
  frame.Outline(900, 665, 120, 37);
  const StageVerdict verdict = frame.Classify();
  CHECK(verdict.stage == CredentialStage::Error);
  CHECK_EQ(verdict.button_left, 900L);
  CHECK_EQ(verdict.button_top, 665L);
  CHECK_EQ(verdict.button_width, 120L);
  // 命中的是「上边第一行 → 下边第一行」的间距：665 → 700 = 35。
  CHECK_EQ(verdict.button_height, 35L);
}

TEST(unlock_credential_stage_detects_password_box) {
  // 口令框比「确定」按钮宽一倍以上，且只有一条边落在判定带里。
  Frame frame;
  frame.Outline(780, 640, 360, 44);
  const StageVerdict verdict = frame.Classify();
  CHECK(verdict.stage == CredentialStage::Password);
}

TEST(unlock_credential_stage_unknown_on_blank_screen) {
  Frame frame;
  CHECK(frame.Classify().stage == CredentialStage::Unknown);
}

TEST(unlock_credential_stage_ignores_off_center_button) {
  // 同样的 120×37 亮框，但偏到左边 —— 不是居中的「确定」按钮，不许判成错误态。
  Frame frame;
  frame.Outline(200, 665, 120, 37);
  CHECK(frame.Classify().stage != CredentialStage::Error);
}

TEST(unlock_credential_stage_ignores_avatar_band) {
  // 头像（亮圆）在 0.55 以上，判定带里不该被它影响。
  Frame frame;
  frame.Fill(860, 300, 200, 200, 0xFF);
  CHECK(frame.Classify().stage == CredentialStage::Unknown);
}

TEST(unlock_credential_stage_names_are_stable) {
  // 日志里这三个词是现场判读的锚点，改名等于让历史日志失去意义。
  CHECK_EQ(std::string(CredentialStageName(CredentialStage::Password)), std::string("password"));
  CHECK_EQ(std::string(CredentialStageName(CredentialStage::Error)), std::string("error"));
  CHECK_EQ(std::string(CredentialStageName(CredentialStage::Unknown)), std::string("unknown"));
}
