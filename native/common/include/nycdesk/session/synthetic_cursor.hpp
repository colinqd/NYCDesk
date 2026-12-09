// 合成光标源：只服务**自动化验收**（宿主 `--cursor-synthetic`）。
//
// 为什么必须有它：光标通道要证明的核心事实是「指针独立于视频跟手」。而唯一能让真实指针
// 动起来的手段是向桌面注入输入 —— CREW.md 明令禁止（2026-11-30 的「幽灵 a」事故）。
// 于是验收路线只能反过来：主控端拖动 → 输入到达被控端 → 合成源把这条输入的位置当成
// 「指针现在在这里」→ 光标通道照常发消息 → 主控端本地合成。整条链路上除了"指针怎么动"
// 这一环是假的，其余（归一化、形状哈希、单槽节流、客户端对齐与几何换算）全是生产代码。
//
// 边界（三条，任何一条破了它就从"测试替身"变成"产品里的一条假路径"）：
//   1. 只有宿主壳在 `--cursor-synthetic` 时构造它，产品默认路径没有这个对象；
//   2. 它**不读也不写**系统光标，更不注入任何输入 —— 只有 CursorSource 的读接口；
//   3. 日志里必须留 `cursor_source=synthetic` 一行，报告与后续审查按这一行判断
//      「这组数字是不是真指针」。

#ifndef NYCDESK_SESSION_SYNTHETIC_CURSOR_HPP_
#define NYCDESK_SESSION_SYNTHETIC_CURSOR_HPP_

#include <cstdint>

#include "nycdesk/media/cursor_source.hpp"

namespace nycdesk {
namespace session {

class SyntheticCursorSource final : public media::CursorSource {
 public:
  SyntheticCursorSource();

  // 目标屏在虚拟桌面里的矩形。宿主每拍同步一次（换屏/热插拔后归一坐标才有意义）。
  void SetDisplay(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height) noexcept;

  // 把一条入站输入的位置当成本机指针位置（归一 0..10000，与 session.input 同口径）。
  void SetPositionNorm(std::uint32_t x_norm, std::uint32_t y_norm) noexcept;
  void SetVisible(bool visible) noexcept { visible_ = visible; }

  bool ReadCursor(media::CursorSample* out) override;

 private:
  std::int32_t x_{0};
  std::int32_t y_{0};
  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::uint32_t x_norm_{5000};
  std::uint32_t y_norm_{5000};
  bool visible_{true};
  media::CursorShape shape_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SYNTHETIC_CURSOR_HPP_
