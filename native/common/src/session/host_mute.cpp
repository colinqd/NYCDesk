// 被控端外放静音：结果 → 协议回包的唯一翻译点（schema_rev 29，COL-255）。
//
// 为什么翻译只此一份：宿主壳、会话层、以后的别的入口都会调它；各写一份的结果是
// 某一条路径忘了把 failed 翻成 HOST_AUDIO_FAILED，界面上就会出现"点了没反应"。

#include "nycdesk/session/host_mute.hpp"

#include <cstdio>

#include "nycdesk/errors_gen.hpp"

namespace nycdesk {
namespace session {
namespace {

protocol::HostAudioState MakeState(std::uint32_t seq, bool ok, bool muted,
                                   protocol::ErrorCode code, std::string message) {
  protocol::HostAudioState state{};
  state.seq = seq;
  state.ok = ok;
  state.muted = muted;
  if (!ok) {
    state.error_code = std::string(protocol::ErrorCodeName(code));
    state.message = std::move(message);
  }
  return state;
}

// 失败原因的自由文本：只写"哪一步失败了 + 平台码"，不带任何本机路径。
std::string FailureMessage(const char* what, std::uint32_t os_error) {
  char buffer[96];
  if (os_error == 0) {
    std::snprintf(buffer, sizeof(buffer), "%s failed on this host", what);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%s failed on this host (0x%08X)",
                  what, static_cast<unsigned>(os_error));
  }
  return std::string(buffer);
}

protocol::HostAudioState Unsupported(std::uint32_t seq) {
  return MakeState(seq, false, false, protocol::ErrorCode::HostAudioUnsupported,
                   "this host build has no speaker-mute backend");
}

}  // namespace

const char* HostMuteOutcomeName(HostMuteOutcome outcome) noexcept {
  switch (outcome) {
    case HostMuteOutcome::Ok:
      return "Ok";
    case HostMuteOutcome::Unsupported:
      return "Unsupported";
    case HostMuteOutcome::Failed:
      return "Failed";
  }
  return "Unknown";
}

protocol::HostAudioState ApplyHostMute(HostMuteBackend* backend, const protocol::HostAudio& request,
                                       std::uint32_t* os_error) {
  std::uint32_t local_error = 0;
  std::uint32_t* error_out = os_error != nullptr ? os_error : &local_error;
  *error_out = 0;
  if (backend == nullptr) {
    return Unsupported(request.seq);
  }
  const bool want_muted = request.action == protocol::HostAudioAction::Mute;
  bool actual = false;
  const HostMuteOutcome outcome = backend->SetMuted(want_muted, &actual, error_out);
  switch (outcome) {
    case HostMuteOutcome::Ok:
      return MakeState(request.seq, true, actual, protocol::ErrorCode::HostAudioFailed, {});
    case HostMuteOutcome::Unsupported:
      return Unsupported(request.seq);
    case HostMuteOutcome::Failed:
      // muted 报的是**回读失败前的已知值**（实现里置的 false）：不知道就不许说"已静音"。
      return MakeState(request.seq, false, actual, protocol::ErrorCode::HostAudioFailed,
                       FailureMessage("speaker mute", *error_out));
  }
  return Unsupported(request.seq);
}

protocol::HostAudioState QueryHostMute(HostMuteBackend* backend, std::uint32_t* os_error) {
  std::uint32_t local_error = 0;
  std::uint32_t* error_out = os_error != nullptr ? os_error : &local_error;
  *error_out = 0;
  if (backend == nullptr) {
    return Unsupported(0);
  }
  bool muted = false;
  const HostMuteOutcome outcome = backend->GetMuted(&muted, error_out);
  switch (outcome) {
    case HostMuteOutcome::Ok:
      return MakeState(0, true, muted, protocol::ErrorCode::HostAudioFailed, {});
    case HostMuteOutcome::Unsupported:
      return Unsupported(0);
    case HostMuteOutcome::Failed:
      return MakeState(0, false, muted, protocol::ErrorCode::HostAudioFailed,
                       FailureMessage("speaker mute query", *error_out));
  }
  return Unsupported(0);
}

}  // namespace session
}  // namespace nycdesk
