// 被控端外放静音（schema_rev 29，COL-255）：平台接口 + 协议翻译。
//
// 分层与 AudioCaptureBackend / SessionControlBackend 同一条纪律：平台层只碰 OS
// （Windows 是 Core Audio 的 IAudioEndpointVolume），本层持有「结果怎么翻译成协议」
// 与「失败该报哪个错误码」。平台层不认识协议枚举或错误码字符串。
//
// 为什么单独一份而不是塞进 session_control：session_control 的两个能力都作用在**会话本身**
// （锁屏、遮罩窗口），而这条作用在**默认输出设备**上，失败原因也不同（设备被切走/被卸载）。
// 混在一起之后，「锁屏失败」与「静音失败」在日志里只能靠一句话区分。
//
// 为什么 SetMuted 要回读而不是回显入参：设备可能被系统切换、被另一条控制链改过、
// 或者调用"成功"但设备已经换了。按钮跟回显走就会出现「界面已静音、房间里还在响」——
// 这正是本功能最坏的一种错法，而且用户只能靠听来发现。
//
// 本版平台覆盖：Windows 用 IAudioEndpointVolume::SetMute/GetMute（默认输出设备）；
// Linux 本版没有实现，工厂返回 NotSupported，宿主如实回 HOST_AUDIO_UNSUPPORTED。

#ifndef NYCDESK_SESSION_HOST_MUTE_HPP_
#define NYCDESK_SESSION_HOST_MUTE_HPP_

#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 结果的分类，不是错误字符串：会话层按类翻译成 HOST_AUDIO_* 错误码。
enum class HostMuteOutcome : std::uint8_t {
  // 已执行，且 *actual_muted 是回读到的真实状态。
  Ok = 0,
  // 本平台这一版没有这条能力（Linux）。**不是**链路故障，重试无用。
  Unsupported = 1,
  // 有实现但这次没成功（设备被切走/被卸载/COM 失败）。可重试。
  Failed = 2,
};

const char* HostMuteOutcomeName(HostMuteOutcome outcome) noexcept;

class HostMuteBackend {
 public:
  virtual ~HostMuteBackend() = default;

  // 设置默认输出设备静音，并把**回读到的真实状态**写进 *actual_muted。
  // *os_error 带平台原始错误码（Windows 是 HRESULT；0 = 没有可给的码）。
  // 三个出参都由实现负责先置为「未知」（false / 0），调用方据此区分"没有结果"与"结果是否定"。
  virtual HostMuteOutcome SetMuted(bool muted, bool* actual_muted, std::uint32_t* os_error) = 0;

  // 查默认输出设备此刻是否静音。会话建立时用它推一次初值，让按钮从一开始就是真的。
  virtual HostMuteOutcome GetMuted(bool* muted, std::uint32_t* os_error) = 0;
};

// 平台工厂（每个平台一份实现，链接期必须都有定义）。
// Windows：Ok + 后端；没有默认输出设备时 Ok + nullptr（= 这台机器没有扬声器）。
// Linux：NotSupported + nullptr（本版未实现）——**不能**返回 Ok + nullptr：
//   那会被读成"有音频子系统但没有设备"，而这里真正的意思是"这一层还没有"。
Status CreateHostMuteBackend(HostMuteBackend** out);

// 协议翻译：host_audio 请求 → host_audio_state 回包。
// backend 为空 = 本平台不支持（或没有默认输出设备），回 HOST_AUDIO_UNSUPPORTED。
// os_error 由调用方打进日志；协议里不放开台的原始错误码（它不是协议事实，且各平台语义不同）。
protocol::HostAudioState ApplyHostMute(HostMuteBackend* backend, const protocol::HostAudio& request,
                                       std::uint32_t* os_error);

// 会话建立时的初值（seq=0）：让主控端的按钮从一开始就显示被控端的真实状态，
// 而不是"未静音"这种猜出来的默认值。backend 为空时同样回 unsupported。
protocol::HostAudioState QueryHostMute(HostMuteBackend* backend, std::uint32_t* os_error);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_MUTE_HPP_
