// 锁屏期间的输入路由：解锁前走本机后端，锁定后走锁屏通道，锁定且没有通道时**拒绝**。
//
// 为什么需要独立一层：输入注入是「落到当前输入桌面」的动作。锁屏后普通会话进程的
// SendInput 要么失败，要么落在一个用户看不见的桌面上；而把事件继续交给本机后端，
// 最坏的结果是口令字符被打进解锁后恢复的前台窗口。路由层把「这段时间输入该去哪」
// 变成一个显式状态，而不是散在每个输入分支里的 if。

#ifndef NYCDESK_INPUT_LOCKED_INPUT_ROUTER_HPP_
#define NYCDESK_INPUT_LOCKED_INPUT_ROUTER_HPP_

#include <cstdint>
#include <string_view>

#include "nycdesk/common/types.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace input {

class LockedInputRouter final : public media::InputBackend {
 public:
  explicit LockedInputRouter(media::InputBackend& local) : local_(local) {}

  LockedInputRouter(const LockedInputRouter&) = delete;
  LockedInputRouter& operator=(const LockedInputRouter&) = delete;

  // locked=true 且 secure 非空：之后的输入全部交给 secure。
  // locked=true 且 secure 为空：全部拒绝（绝不回落到 local，理由见文件头）。
  // locked=false：secure 指针被忽略，输入回到 local。
  void SetLocked(bool locked, media::InputBackend* secure);

  bool locked() const noexcept { return locked_; }
  media::InputBackend* active() noexcept;

  Status MouseAbsolute(NormPoint point, std::uint32_t display_id = 0) override;
  Status MouseRelative(RelDelta delta) override;
  Status MouseButton(protocol::MouseButton button, bool down) override;
  Status MouseWheel(std::int16_t delta) override;
  Status MouseWheelX(std::int16_t delta) override;
  Status Key(ScanCode code, bool down, Modifiers modifiers) override;
  bool KeyProducesCharacter(ScanCode code, Modifiers modifiers) override;
  Status ReleaseAll() override;
  Status Text(std::string_view utf8) override;

 private:
  media::InputBackend* Target() const noexcept;

  media::InputBackend& local_;
  media::InputBackend* secure_{nullptr};
  bool locked_{false};
};

}  // namespace input
}  // namespace nycdesk

#endif  // NYCDESK_INPUT_LOCKED_INPUT_ROUTER_HPP_
