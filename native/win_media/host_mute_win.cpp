// Windows 被控端外放静音：Core Audio 的 IAudioEndpointVolume（schema_rev 29，COL-255）。
//
// 为什么走 Core Audio 而不是 SendInput/keybd_event 模拟音量键：
//   * 模拟按键要求会话在前台、而且会**改掉用户的默认设备选择**（音量键打到了哪个设备
//     取决于焦点在谁的窗口上）；被控端可能正被主控端看着而用户不在机器前；
//   * IAudioEndpointVolume::SetMute 是**每个设备**的开关，语义与「系统托盘里的静音」完全
//     一致，也是用户对"静音"的唯一理解；
//   * 失败有 HRESULT 可报，模拟按键失败只能靠"听"。
//
// 为什么每次都重新取默认设备：默认输出设备会在会话中间被切走（插耳机、蓝牙连上）。
// 缓存一次 IMMDevice 之后，切到耳机时静音打在了**上一个**设备上 —— 用户听到的仍然是
// 新设备的声音，而回读回来的状态还"成功"。所以每次动作都重新枚举、重新取默认端点。
//
// 为什么设静音之后**再回读一次**：SetMute 返回 S_OK 只代表调用被接受；设备被并发切走时
// 真实状态可能是旧设备上的值。回读这一下是本文件唯一能证明"现在到底静没静"的地方。
//
// 平台层边界：本文件只调 OS API，不出现协议枚举 / 错误码字符串。

#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <cstdio>

#include "nycdesk/session/host_mute.hpp"

#include "mf_common.hpp"

namespace nycdesk {
namespace session {
namespace {

using media::mf_detail::ComPtr;
using media::mf_detail::EnsureCom;

// 这套 COM 对象每次动作都重建：默认设备会变（见文件头），缓存等于把「问题」缓存下来。
// Release 由 ComPtr 负责，不写手工 Release。
Status OpenDefaultVolume(ComPtr<IAudioEndpointVolume>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMMDeviceEnumerator> enumerator;
  const HRESULT created =
      ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator),
                         reinterpret_cast<void**>(enumerator.GetAddressOf()));
  if (FAILED(created) || enumerator == nullptr) {
    return Status::Internal;
  }
  ComPtr<IMMDevice> device;
  const HRESULT found =
      enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
  if (FAILED(found) || device == nullptr) {
    // 没有默认播放设备（无声卡 / 全被禁用）。对用户是「这台机器没有扬声器」。
    return Status::NotFound;
  }
  ComPtr<IAudioEndpointVolume> volume;
  const HRESULT activated =
      device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                       reinterpret_cast<void**>(volume.GetAddressOf()));
  if (FAILED(activated) || volume == nullptr) {
    return Status::Internal;
  }
  *out = volume;
  return Status::Ok;
}

class CoreAudioMuteBackend final : public HostMuteBackend {
 public:
  // 返回是不是"有实现但这次失败"。NoDevice 与 Failed 在协议里映射成不同的错误码：
  // 前者是 AUDIO_NO_DEVICE 的语义（换设备），后者是 HOST_AUDIO_FAILED（再点一次可能就好）。
  HostMuteOutcome SetMuted(bool muted, bool* actual_muted, std::uint32_t* os_error) override {
    return Run(true, muted, actual_muted, os_error);
  }

  HostMuteOutcome GetMuted(bool* muted, std::uint32_t* os_error) override {
    return Run(false, false, muted, os_error);
  }

 private:
  HostMuteOutcome Run(bool set, bool muted, bool* actual_muted, std::uint32_t* os_error) {
    if (actual_muted != nullptr) {
      *actual_muted = false;
    }
    if (os_error != nullptr) {
      *os_error = 0;
    }
    if (actual_muted == nullptr || os_error == nullptr) {
      return HostMuteOutcome::Failed;
    }
    const Status com = EnsureCom();
    if (!IsOk(com)) {
      *os_error = static_cast<std::uint32_t>(media::mf_detail::g_com_hr);
      return HostMuteOutcome::Failed;
    }
    ComPtr<IAudioEndpointVolume> volume;
    const Status opened = OpenDefaultVolume(&volume);
    if (!IsOk(opened)) {
      // 没有默认播放设备在协议层是"不支持这条能力"：重试不会凭空长出扬声器。
      return opened == Status::NotFound ? HostMuteOutcome::Unsupported : HostMuteOutcome::Failed;
    }
    if (set) {
      const HRESULT hr = volume->SetMute(muted ? TRUE : FALSE, nullptr);
      if (FAILED(hr)) {
        *os_error = static_cast<std::uint32_t>(hr);
        return HostMuteOutcome::Failed;
      }
    }
    BOOL current = FALSE;
    const HRESULT read = volume->GetMute(&current);
    if (FAILED(read)) {
      *os_error = static_cast<std::uint32_t>(read);
      return HostMuteOutcome::Failed;
    }
    *actual_muted = current != FALSE;
    return HostMuteOutcome::Ok;
  }
};

}  // namespace

Status CreateHostMuteBackend(HostMuteBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 与摄像头/麦克风同一条纪律：本机没有默认播放设备时返回 Ok + nullptr（"这台机器没有
  // 扬声器"），平台压根没实现才返回 NotSupported。本文件是实现了的，所以只可能前者。
  if (!IsOk(EnsureCom())) {
    std::fprintf(stderr, "host_mute platform=windows supported=0 reason=com_init_failed\n");
    return Status::Internal;
  }
  *out = new CoreAudioMuteBackend();
  std::printf("host_mute platform=windows supported=1\n");
  std::fflush(stdout);
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
