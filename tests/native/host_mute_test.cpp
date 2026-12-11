// 被控端外放静音（schema_rev 29，COL-255）：判别 + 协议翻译 + 合成/失败路径。
//
// 这一份守的是本功能最坏的一种错法：**界面说静音了，房间里还在响**。它有两种来法，
// 两条都必须钉住：
//   1. 回包回显请求（"你要静音，我就回 muted=true"）—— 平台其实没做成；
//   2. 把"本平台不支持"报成"操作失败"，于是用户对着一个永远失败的按钮一直点。
// 所以判据是：muted 恒等于**后端的回读值**（不是入参），且 unsupported / failed 落成
// 两个不同的错误码。
//
// 线上判别另有一条同样重要的约束：unlock_ack 也带 action，ControlAction 的取值与
// HostAudioAction 不相交 —— 这条靠 IsHostAudioJson 直接钉住，否则一条解锁回执会被
// 读成"请静音"。

#include <cstdint>
#include <memory>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_mute.hpp"

namespace {

using nycdesk::json::Parse;
using nycdesk::json::Value;
using nycdesk::protocol::HostAudio;
using nycdesk::protocol::HostAudioAction;
using nycdesk::protocol::HostAudioState;
using nycdesk::session::ApplyHostMute;
using nycdesk::session::HostMuteBackend;
using nycdesk::session::HostMuteOutcome;
using nycdesk::session::QueryHostMute;

// 可控的假后端：每个路径单独触发。`readback` 刻意允许与 `SetMuted` 的入参不同 ——
// 设备被并发切走时就是这样（SetMute 成功、真实状态却是旧设备上的值）。
class FakeMuteBackend final : public HostMuteBackend {
 public:
  HostMuteOutcome SetMuted(bool muted, bool* actual_muted, std::uint32_t* os_error) override {
    ++set_calls;
    last_requested = muted;
    *actual_muted = readback;
    *os_error = set_os_error;
    return set_outcome;
  }

  HostMuteOutcome GetMuted(bool* muted, std::uint32_t* os_error) override {
    ++get_calls;
    *muted = readback;
    *os_error = get_os_error;
    return get_outcome;
  }

  HostMuteOutcome set_outcome{HostMuteOutcome::Ok};
  HostMuteOutcome get_outcome{HostMuteOutcome::Ok};
  bool readback{false};
  std::uint32_t set_os_error{0};
  std::uint32_t get_os_error{0};
  int set_calls{0};
  int get_calls{0};
  bool last_requested{false};
};

HostAudio MakeRequest(HostAudioAction action, std::uint32_t seq) {
  HostAudio request{};
  request.action = action;
  request.seq = seq;
  return request;
}

bool Parses(const std::string& text, Value* root) {
  return nycdesk::IsOk(Parse(text, root));
}

}  // namespace

TEST(host_mute_dispatch_keys_do_not_collide_with_unlock_ack) {
  Value root;
  // 请求：action 是 HostAudioAction 的取值。
  CHECK(Parses(R"({"action":"Mute","seq":3})", &root));
  CHECK(nycdesk::protocol::IsHostAudioJson(root));
  CHECK(!nycdesk::protocol::IsHostAudioStateJson(root));

  CHECK(Parses(R"({"action":"Unmute","seq":4})", &root));
  CHECK(nycdesk::protocol::IsHostAudioJson(root));

  // 回包：判别键是 muted（全协议唯一），不是 ok。
  CHECK(Parses(R"({"seq":3,"ok":true,"muted":true})", &root));
  CHECK(nycdesk::protocol::IsHostAudioStateJson(root));
  CHECK(!nycdesk::protocol::IsHostAudioJson(root));

  // 失败回包同样带 muted —— 不许因为 ok=false 就丢掉"现在到底怎样"。
  CHECK(Parses(R"({"seq":3,"ok":false,"muted":false,"error_code":"HOST_AUDIO_FAILED"})", &root));
  CHECK(nycdesk::protocol::IsHostAudioStateJson(root));

  // 反证：unlock_ack 也带 action，但它取的是 ControlAction::Unlock。
  CHECK(Parses(R"({"action":"Unlock","seq":5,"ok":true})", &root));
  CHECK(!nycdesk::protocol::IsHostAudioJson(root));
  // lock_screen_ack 带 ok 但不带 muted：不许被读成静音回包。
  CHECK(Parses(R"({"action":"LockScreen","seq":6,"ok":true})", &root));
  CHECK(!nycdesk::protocol::IsHostAudioStateJson(root));

  // 整族会话控制判别必须覆盖这一族（回声通道靠它跳过控制消息）。
  CHECK(Parses(R"({"action":"Mute","seq":7})", &root));
  CHECK(nycdesk::protocol::IsSessionControlJson(root));
  CHECK(Parses(R"({"seq":7,"ok":true,"muted":true})", &root));
  CHECK(nycdesk::protocol::IsSessionControlJson(root));
}

TEST(host_mute_reports_readback_not_echo) {
  FakeMuteBackend backend;
  // 关键构造：请求静音，设备的回读却是"没静音"（例如默认设备被并发切走）。
  backend.readback = false;

  std::uint32_t os_error = 99;
  const HostAudioState state =
      ApplyHostMute(&backend, MakeRequest(HostAudioAction::Mute, 42), &os_error);

  CHECK_EQ(backend.set_calls, 1);
  CHECK(backend.last_requested);
  CHECK(state.ok);
  // ★ 不是入参 true：回显会让「界面已静音、房间里还在响」永远绿。
  CHECK(!state.muted);
  CHECK_EQ(state.seq, std::uint32_t{42});
  CHECK(state.error_code.empty());
  CHECK_EQ(os_error, std::uint32_t{0});
}

TEST(host_mute_unmute_asks_backend_to_unmute) {
  FakeMuteBackend backend;
  backend.readback = false;
  std::uint32_t os_error = 0;
  const HostAudioState state =
      ApplyHostMute(&backend, MakeRequest(HostAudioAction::Unmute, 7), &os_error);
  CHECK_EQ(backend.set_calls, 1);
  CHECK(!backend.last_requested);
  CHECK(state.ok);
  CHECK(!state.muted);
}

TEST(host_mute_without_backend_is_unsupported_not_failure) {
  std::uint32_t os_error = 12345;
  const HostAudioState state =
      ApplyHostMute(nullptr, MakeRequest(HostAudioAction::Mute, 11), &os_error);
  CHECK(!state.ok);
  CHECK(!state.muted);
  CHECK_EQ(state.seq, std::uint32_t{11});
  CHECK_EQ(state.error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
  CHECK(!state.message.empty());
  // 没有后端就没有平台错误码：不许把上一次的残留值当成本次结果。
  CHECK_EQ(os_error, std::uint32_t{0});
}

TEST(host_mute_backend_unsupported_maps_to_unsupported_code) {
  FakeMuteBackend backend;
  backend.set_outcome = HostMuteOutcome::Unsupported;
  std::uint32_t os_error = 0;
  const HostAudioState state =
      ApplyHostMute(&backend, MakeRequest(HostAudioAction::Mute, 12), &os_error);
  CHECK(!state.ok);
  CHECK_EQ(state.error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
}

TEST(host_mute_failed_carries_platform_code_and_is_retryable) {
  FakeMuteBackend backend;
  backend.set_outcome = HostMuteOutcome::Failed;
  backend.set_os_error = 0x80070490u;  // ELEMENT_NOT_FOUND：默认设备被卸载
  std::uint32_t os_error = 0;
  const HostAudioState state =
      ApplyHostMute(&backend, MakeRequest(HostAudioAction::Mute, 13), &os_error);
  CHECK(!state.ok);
  // 与 unsupported 是两条路：混用会把"不支持"的设备拖进重试循环。
  CHECK_EQ(state.error_code, std::string("HOST_AUDIO_FAILED"));
  CHECK_EQ(os_error, std::uint32_t{0x80070490u});
  // 失败原因里必须带平台码，否则日志只剩一句"失败了"。
  CHECK(state.message.find("80070490") != std::string::npos);
  // 回读没成功时不许说"已静音"。
  CHECK(!state.muted);
}

TEST(host_mute_query_reports_initial_truth) {
  FakeMuteBackend backend;
  backend.readback = true;  // 用户早就在系统托盘里静音了
  std::uint32_t os_error = 0;
  const HostAudioState state = QueryHostMute(&backend, &os_error);
  CHECK_EQ(backend.get_calls, 1);
  CHECK_EQ(backend.set_calls, 0);
  CHECK(state.ok);
  CHECK(state.muted);
  CHECK_EQ(state.seq, std::uint32_t{0});  // 主动推送不是任何请求的回包
  CHECK(state.error_code.empty());
}

TEST(host_mute_query_without_backend_is_unsupported) {
  std::uint32_t os_error = 0;
  const HostAudioState state = QueryHostMute(nullptr, &os_error);
  CHECK(!state.ok);
  CHECK(!state.muted);
  CHECK_EQ(state.error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
}
