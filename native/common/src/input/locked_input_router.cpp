#include "nycdesk/input/locked_input_router.hpp"

namespace nycdesk {
namespace input {

void LockedInputRouter::SetLocked(bool locked, media::InputBackend* secure) {
  locked_ = locked;
  secure_ = locked ? secure : nullptr;
}

media::InputBackend* LockedInputRouter::active() noexcept { return Target(); }

media::InputBackend* LockedInputRouter::Target() const noexcept {
  if (!locked_) {
    return &local_;
  }
  return secure_;
}

Status LockedInputRouter::MouseAbsolute(NormPoint point, std::uint32_t display_id) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->MouseAbsolute(point, display_id) : Status::NotSupported;
}

Status LockedInputRouter::MouseRelative(RelDelta delta) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->MouseRelative(delta) : Status::NotSupported;
}

Status LockedInputRouter::MouseButton(protocol::MouseButton button, bool down) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->MouseButton(button, down) : Status::NotSupported;
}

Status LockedInputRouter::MouseWheel(std::int16_t delta) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->MouseWheel(delta) : Status::NotSupported;
}

Status LockedInputRouter::MouseWheelX(std::int16_t delta) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->MouseWheelX(delta) : Status::NotSupported;
}

Status LockedInputRouter::Key(ScanCode code, bool down, Modifiers modifiers) {
  media::InputBackend* target = Target();
  return target != nullptr ? target->Key(code, down, modifiers) : Status::NotSupported;
}

bool LockedInputRouter::KeyProducesCharacter(ScanCode code, Modifiers modifiers) {
  media::InputBackend* target = Target();
  return target != nullptr && target->KeyProducesCharacter(code, modifiers);
}

Status LockedInputRouter::ReleaseAll() {
  media::InputBackend* target = Target();
  return target != nullptr ? target->ReleaseAll() : Status::Ok;
}

Status LockedInputRouter::Text(std::string_view utf8) {
  media::InputBackend* target = Target();
  if (target == nullptr) {
    return Status::NotSupported;
  }
  return target->Text(utf8);
}

}  // namespace input
}  // namespace nycdesk
