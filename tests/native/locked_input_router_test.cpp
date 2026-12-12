// 锁屏输入路由：锁定后只走锁屏通道；锁定且没有通道时**拒绝**，绝不回落到本机后端。
//
// 最后一条是本文件存在的理由：回落会让口令字符打进用户解锁后恢复的前台窗口。用假后端
// 把「有没有调用」直接变成断言，不需要真实桌面。

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/input/locked_input_router.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace {

using nycdesk::Modifiers;
using nycdesk::NormPoint;
using nycdesk::RelDelta;
using nycdesk::ScanCode;
using nycdesk::Status;
using nycdesk::input::LockedInputRouter;
using nycdesk::media::InputBackend;
using ProtocolMouseButton = nycdesk::protocol::MouseButton;

class RecordingBackend final : public InputBackend {
 public:
  explicit RecordingBackend(const char* name) : name_(name) {}

  Status MouseAbsolute(NormPoint point, std::uint32_t display_id) override {
    ++calls;
    last_kind = "absolute";
    last_u = point.u;
    last_v = point.v;
    last_display = display_id;
    return Status::Ok;
  }
  Status MouseRelative(RelDelta delta) override {
    ++calls;
    last_kind = "relative";
    last_x = delta.dx;
    last_y = delta.dy;
    return Status::Ok;
  }
  Status MouseButton(ProtocolMouseButton button, bool down) override {
    ++calls;
    last_kind = "button";
    last_button = button;
    last_down = down;
    return Status::Ok;
  }
  Status MouseWheel(std::int16_t delta) override {
    ++calls;
    last_kind = "wheel";
    last_wheel = delta;
    return Status::Ok;
  }
  Status MouseWheelX(std::int16_t delta) override {
    ++calls;
    last_kind = "hwheel";
    last_wheel = delta;
    return Status::Ok;
  }
  Status Key(ScanCode code, bool down, Modifiers modifiers) override {
    ++calls;
    last_kind = "key";
    last_scan = code;
    last_down = down;
    last_mods = modifiers;
    return Status::Ok;
  }
  bool KeyProducesCharacter(ScanCode code, Modifiers modifiers) override {
    last_kind = "keychar";
    last_scan = code;
    last_mods = modifiers;
    return produces_character;
  }
  Status ReleaseAll() override {
    ++calls;
    last_kind = "release";
    return Status::Ok;
  }
  Status Text(std::string_view utf8) override {
    ++calls;
    last_kind = "text";
    last_text.assign(utf8.data(), utf8.size());
    return Status::Ok;
  }

  const char* name() const { return name_; }

  int calls{0};
  bool produces_character{false};
  std::string last_kind;
  float last_u{0.0f};
  float last_v{0.0f};
  std::uint32_t last_display{0};
  std::int32_t last_x{0};
  std::int32_t last_y{0};
  ProtocolMouseButton last_button{ProtocolMouseButton::None};
  bool last_down{false};
  std::int16_t last_wheel{0};
  ScanCode last_scan{0};
  Modifiers last_mods{};
  std::string last_text;

 private:
  const char* name_;
};

}  // namespace

TEST(locked_input_router_unlocked_uses_local) {
  RecordingBackend local("local");
  RecordingBackend secure("secure");
  LockedInputRouter router(local);

  CHECK(router.MouseAbsolute(NormPoint{0.25f, 0.75f}, 3) == Status::Ok);
  CHECK_EQ(local.calls, 1);
  CHECK_EQ(secure.calls, 0);
  CHECK_EQ(local.last_display, static_cast<std::uint32_t>(3));
  CHECK(router.locked() == false);
}

TEST(locked_input_router_locked_uses_secure_and_forwards_fields) {
  RecordingBackend local("local");
  RecordingBackend secure("secure");
  LockedInputRouter router(local);
  router.SetLocked(true, &secure);

  CHECK(router.MouseAbsolute(NormPoint{0.125f, 0.5f}, 2) == Status::Ok);
  CHECK(router.MouseRelative(RelDelta{7, -9}) == Status::Ok);
  CHECK(router.MouseButton(ProtocolMouseButton::Left, true) == Status::Ok);
  CHECK(router.MouseWheel(120) == Status::Ok);
  CHECK(router.MouseWheelX(-120) == Status::Ok);
  CHECK(router.Key(0x001E, true, Modifiers{false, true, false, false}) == Status::Ok);
  secure.produces_character = true;
  CHECK(router.KeyProducesCharacter(0x001E, Modifiers{}) == true);
  CHECK(router.ReleaseAll() == Status::Ok);
  CHECK(router.Text("hello") == Status::Ok);

  CHECK_EQ(local.calls, 0);
  CHECK_EQ(secure.calls, 8);
  CHECK(secure.last_kind == "text");
  CHECK(secure.last_text == "hello");
}

TEST(locked_input_router_locked_without_secure_refuses_and_never_falls_back) {
  RecordingBackend local("local");
  LockedInputRouter router(local);
  router.SetLocked(true, nullptr);

  CHECK(router.MouseAbsolute(NormPoint{0.5f, 0.5f}, 0) == Status::NotSupported);
  CHECK(router.MouseRelative(RelDelta{1, 1}) == Status::NotSupported);
  CHECK(router.MouseButton(ProtocolMouseButton::Left, true) == Status::NotSupported);
  CHECK(router.MouseWheel(120) == Status::NotSupported);
  CHECK(router.MouseWheelX(120) == Status::NotSupported);
  CHECK(router.Key(0x001E, true, Modifiers{}) == Status::NotSupported);
  CHECK(router.KeyProducesCharacter(0x001E, Modifiers{}) == false);
  CHECK(router.Text("x") == Status::NotSupported);
  // ReleaseAll 是收尾动作：没有目标时按幂等成功处理（不制造第二个错误），同样不许回落。
  CHECK(router.ReleaseAll() == Status::Ok);

  CHECK_EQ(local.calls, 0);
}

TEST(locked_input_router_unlock_restores_local_and_drops_secure) {
  RecordingBackend local("local");
  RecordingBackend secure("secure");
  LockedInputRouter router(local);
  router.SetLocked(true, &secure);
  CHECK(router.Key(0x001E, true, Modifiers{}) == Status::Ok);
  CHECK_EQ(secure.calls, 1);

  router.SetLocked(false, nullptr);
  CHECK(router.Key(0x001E, false, Modifiers{}) == Status::Ok);
  CHECK_EQ(local.calls, 1);
  CHECK_EQ(secure.calls, 1);
  CHECK(router.active() == &local);
}
