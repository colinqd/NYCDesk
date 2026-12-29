// 隐私屏自定义画面的纯逻辑：内容来源选择、图片加载失败回退、居中按比例缩放矩形。
//
// 为什么这些判定在 common 而不是平台层：
//   * 平台层（native/win_media）只允许 OS API 调用，坐标数学与「有图/有文本/默认」的
//     选择属于业务判据；
//   * 图片加载失败必须回退默认文案（不能静默留黑屏或留半张图），这条回退口径要能被
//     单测钉住 —— 真机 WIC 失败路径不好造，纯函数可以。
//
// 内容来源（被控端本地配置，可信）：host-settings.json 的 privacy_text / privacy_image，
// 或 CLI --privacy-text / --privacy-image 覆盖。只读本地文件，不做网络拉取。

#ifndef NYCDESK_SESSION_PRIVACY_SCREEN_CONTENT_HPP_
#define NYCDESK_SESSION_PRIVACY_SCREEN_CONTENT_HPP_

#include <cstdint>
#include <string>

namespace nycdesk {
namespace session {

// 被控端本地配置的隐私画面内容（UTF-8）。两者都空 = 默认文案。
struct PrivacyScreenContent {
  std::string text;
  std::string image_path;
};

enum class PrivacyScreenContentMode : std::uint8_t {
  Default = 0,  // 现有默认文案「远程会话进行中 / Remote session in progress」
  Text = 1,     // 自定义文本（支持多行）
  Image = 2,    // 本地图片（PNG/JPG，WIC 解码居中按比例缩放）
};

// 有图片路径 → Image；否则有非空文本 → Text；否则 Default。
// 图片优先于文本：用户同时配了两项时，图片是更明确的意图。
inline PrivacyScreenContentMode SelectPrivacyScreenContentMode(
    const PrivacyScreenContent& content) noexcept {
  if (!content.image_path.empty()) {
    return PrivacyScreenContentMode::Image;
  }
  if (!content.text.empty()) {
    return PrivacyScreenContentMode::Text;
  }
  return PrivacyScreenContentMode::Default;
}

// 图片加载失败后的回退：默认文案（不是自定义文本）—— 任务口径「加载失败回退默认文案」。
// 单独一个函数是为了让平台层与单测引用同一条口径，不各自写死 Default。
inline PrivacyScreenContentMode FallbackPrivacyScreenContentMode() noexcept {
  return PrivacyScreenContentMode::Default;
}

struct PrivacyImageRect {
  std::int32_t x{0};
  std::int32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
};

// 居中按比例缩放（fit）：取 min(client_w/img_w, client_h/img_h)，保持宽高比并居中。
// 整数运算 + 四舍五入，避免浮点在边界上差一格；任一维为 0 返回全 0（调用方据此跳过绘制）。
inline PrivacyImageRect FitPrivacyImageRect(std::uint32_t image_width, std::uint32_t image_height,
                                            std::uint32_t client_width,
                                            std::uint32_t client_height) noexcept {
  PrivacyImageRect rect{};
  if (image_width == 0 || image_height == 0 || client_width == 0 || client_height == 0) {
    return rect;
  }
  const std::uint64_t width_limited =
      static_cast<std::uint64_t>(client_width) * image_height;
  const std::uint64_t height_limited =
      static_cast<std::uint64_t>(client_height) * image_width;
  if (width_limited <= height_limited) {
    rect.width = client_width;
    rect.height = static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(image_height) * client_width + image_width / 2) /
        image_width);
  } else {
    rect.height = client_height;
    rect.width = static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(image_width) * client_height + image_height / 2) /
        image_height);
  }
  if (rect.width == 0) {
    rect.width = 1;
  }
  if (rect.height == 0) {
    rect.height = 1;
  }
  if (rect.width > client_width) {
    rect.width = client_width;
  }
  if (rect.height > client_height) {
    rect.height = client_height;
  }
  rect.x = static_cast<std::int32_t>((client_width - rect.width) / 2);
  rect.y = static_cast<std::int32_t>((client_height - rect.height) / 2);
  return rect;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_PRIVACY_SCREEN_CONTENT_HPP_
