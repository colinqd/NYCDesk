// 「对端到底有没有画面」这条判据（NYCD-148）。
//
// 为什么需要它：主机侧所有媒体指标量的都是**我们这边**的事 —— 采到了几帧、编了几帧、交给链路
// 几帧。而对端屏幕是黑的这件事，改前只能由对端自己说：Android 的占位提示
// 「PARTIAL：等待远端 H.264 画面」只在「收到完整帧并解码上屏」之后才撤
// （apps/android/app/src/main/java/com/nycdesk/app/view/VideoDiagText.kt），也就是说它停在那里
// 就等于「对端一帧都没解开」。主机侧对此一无所知，于是出现最坏的一种组合：
//
//   会话起来 → 首发那几帧在媒体通道武装之前被丢掉 → 桌面静止 → 静止跳帧一帧都不再发
//   → 对端永久黑屏，而主机的三层指标（capture_black / video_static / capture_degraded）
//   全都在讲「一切正常」。
//
// 这条判据用的输入早就存在：`session.video_feedback`（id=25）里的 `recv_frames` 是**接收侧
// 自报**的实收完整帧数，Android 客户端每秒发一次。所以它不需要动协议。
//
// 三条刻意的取舍：
//   ① 没收到过反馈 = 老客户端（rev 18 之前），行为必须与改前**逐字节相同**：不强制、不打日志。
//      这也是「不要用开关掩盖」的落地形态 —— 没有新开关，只有「对端会不会说话」这个客观事实；
//   ② 判据是**累计** recv_frames == 0，不是「这一秒收了 0 帧」：静止桌面上每秒 0 帧是正常的，
//      而「从会话开始到现在一帧都没收到」不正常 —— 这一条把两者彻底分开；
//   ③ 连续两个样本（约 2 秒）才动手，且强制发送之间至少隔 1 秒：一颗 IDR 在 1080p 上是
//      几十 KB，判断抖一下就每秒灌一颗会把弱链路压垮，那正是我们要修的东西的反面。

#ifndef NYCDESK_MEDIA_PEER_PICTURE_HPP_
#define NYCDESK_MEDIA_PEER_PICTURE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

class PeerPictureGate {
 public:
  struct Input {
    bool feedback_seen{false};     // 对端发过反馈 = 它的接收侧活着、而且会说话
    std::uint64_t recv_frames{0};  // 对端**累计**收到的完整帧数（接收侧自报）
    std::uint64_t tx_frames{0};    // 我们累计提交给链路的帧数
    std::uint64_t now_us{0};
  };

  struct Decision {
    bool force_send{false};      // 这一拍不许走静止跳过
    bool force_keyframe{false};  // 并且补一颗 IDR（对端没有参考帧，后续 P 帧解不出来）
    std::uint32_t zero_samples{0};  // 连续「反馈在来、对端却一帧没有」的样本数（给日志用）
  };

  // 连续多少个样本（对端每秒一个）判定「它没有画面」。2 个 = 约 2 秒。
  static constexpr std::uint32_t kSamplesToForce = 2;
  // 两次强制之间至少隔多久（微秒）。1 秒 = 静止桌面上最贵也就每秒一颗 IDR。
  static constexpr std::uint64_t kMinForceIntervalUs = 1000000ull;

  Decision Observe(const Input& in) noexcept;

 private:
  std::uint32_t zero_samples_{0};
  std::uint64_t last_force_us_{0};
  bool has_forced_{false};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_PEER_PICTURE_HPP_
