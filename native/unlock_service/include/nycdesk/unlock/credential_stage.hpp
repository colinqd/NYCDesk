// 凭据面停在哪个状态：口令框（password）还是「密码不正确」错误态（error）。
//
// 为什么需要：2026-12-22 的 `unlock_pre` 截图是铁证 —— 我们开始打字时屏幕停在
// **上一次失败留下的错误态**（头像 + 「密码不正确。请再试一次。」+「确定」按钮），
// 画面上根本没有口令框。`SendInput` 的 12 个事件被系统全部收下（`ret=12 err=0`），
// 却落在一个只有按钮的界面上，于是 `landed=0 changed_px=0`；Submit 提交空口令，
// 又生成一次错误态 —— 下一次还是打空，死循环。
//
// 判据只认**几何**，不认文字（没有 OCR，也不该有）：
// 错误态的「确定」按钮是一条 120×37 的亮边圆角矩形，居中、竖直位置在 0.63×高；
// 口令框是同一带里更宽的一条（≥ 200px）。两者宽度差一倍以上，不会混。
//
// 纯逻辑（只吃像素缓冲），所以 MinGW 单测能直接钉住，不需要真机锁屏。

#ifndef NYCDESK_UNLOCK_CREDENTIAL_STAGE_HPP_
#define NYCDESK_UNLOCK_CREDENTIAL_STAGE_HPP_

#include <cstdint>

namespace nycdesk {
namespace unlock {

enum class CredentialStage {
  Unknown,
  Password,
  Error,
};

// 判定结果 + 命中的几何（错误态时是「确定」按钮的框，供点击用）。
struct StageVerdict {
  CredentialStage stage{CredentialStage::Unknown};
  long button_left{0};
  long button_top{0};
  long button_width{0};
  long button_height{0};
};

// `pixels` 是 top-down 的 BGRA 帧，每行 `width * 4` 字节（与 `CaptureSecureDesktopFrame`
// 采出的帧行序一致）。
StageVerdict ClassifyCredentialStage(const std::uint8_t* pixels, long width, long height);

const char* CredentialStageName(CredentialStage stage);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_CREDENTIAL_STAGE_HPP_
