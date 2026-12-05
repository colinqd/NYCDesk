// 「对端有没有画面」这条判据（NYCD-148）。
//
// 现场：手机经中继连上家里的电脑，屏幕全黑，手机自己停在
// 「PARTIAL：等待远端 H.264 画面（收到完整帧并解码上屏后自动撤掉此提示）」——
// 那句话的意思是**对端一帧都没解开**。而在主机日志里，三层指标（capture_black frames=0、
// video_static skipped 一路涨、capture_degraded=0）全都在讲「一切正常」：
// 它们量的都是主机自己的事（采到了几帧、跳过了几帧），没有一个字提到对端收到了什么。
//
// 这条判据把接收侧的自报接进来（`video_feedback.recv_frames`，Android 客户端每秒发一次，
// 协议 rev 18 就有，不需要改协议）。三条边界各有用例：
//   ① 老客户端不发反馈 → 一个字都不动（行为与改前逐字节相同）；
//   ② 对端收到过东西 → 立刻解除（恢复路径必须能自愈）；
//   ③ 强制发送有节流（一套一秒的量级），不许把弱链路灌满。
#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/peer_picture.hpp"

namespace {

using nycdesk::media::PeerPictureGate;

PeerPictureGate::Input Make(bool seen, std::uint64_t recv, std::uint64_t tx, std::uint64_t now_us) {
  PeerPictureGate::Input in;
  in.feedback_seen = seen;
  in.recv_frames = recv;
  in.tx_frames = tx;
  in.now_us = now_us;
  return in;
}

}  // namespace

TEST(peer_picture_silent_client_is_never_forced) {
  // 老客户端（rev 18 之前不发 video_feedback）：无论我们发了多少帧、过了多久，都不许动手。
  // 这条是「不要用开关掩盖」的反面：新行为必须由对端的客观事实触发，不是由开关。
  PeerPictureGate gate;
  for (std::uint64_t t = 0; t < 10; ++t) {
    const PeerPictureGate::Decision d = gate.Observe(Make(false, 0, 100 + t, t * 1000000ull));
    CHECK(!d.force_send);
    CHECK(!d.force_keyframe);
  }
}

TEST(peer_picture_no_picture_forces_after_two_samples) {
  PeerPictureGate gate;
  // 反馈在来、对端一帧都没有：第一个样本只记账（不立刻动手），第二个样本开始强制发送 + IDR。
  const PeerPictureGate::Decision first = gate.Observe(Make(true, 0, 12, 2000000ull));
  CHECK(!first.force_send);
  CHECK_EQ(first.zero_samples, 1u);
  const PeerPictureGate::Decision second = gate.Observe(Make(true, 0, 12, 3000000ull));
  CHECK(second.force_send);
  CHECK(second.force_keyframe);
  CHECK_EQ(second.zero_samples, 2u);
}

TEST(peer_picture_force_is_throttled_to_one_per_second) {
  PeerPictureGate gate;
  (void)gate.Observe(Make(true, 0, 12, 2000000ull));
  const PeerPictureGate::Decision fired = gate.Observe(Make(true, 0, 12, 3000000ull));
  CHECK(fired.force_send);
  // 同一秒内再来样本：不再强制（一颗 1080p IDR 几十 KB，抖一下就灌满等于把弱链路打垮）。
  CHECK(!gate.Observe(Make(true, 0, 13, 3500000ull)).force_send);
  CHECK(!gate.Observe(Make(true, 0, 14, 3900000ull)).force_send);
  // 满一秒再动手。
  CHECK(gate.Observe(Make(true, 0, 15, 4000000ull)).force_send);
}

TEST(peer_picture_recovers_and_resets) {
  PeerPictureGate gate;
  (void)gate.Observe(Make(true, 0, 12, 2000000ull));
  CHECK(gate.Observe(Make(true, 0, 12, 3000000ull)).force_send);
  // 对端收到了第一帧：立刻解除，计数清零。
  const PeerPictureGate::Decision recovered = gate.Observe(Make(true, 1, 13, 3100000ull));
  CHECK(!recovered.force_send);
  CHECK_EQ(recovered.zero_samples, 0u);
  // 之后又断（对端累计值不变 = 再没收到过新的）：要重新从 1 开始数，而不是立刻再强制。
  const PeerPictureGate::Decision again = gate.Observe(Make(true, 1, 20, 5000000ull));
  CHECK(!again.force_send);
  CHECK_EQ(again.zero_samples, 0u);
  // 累计值「有」就永远不强制 —— 判据是累计，不是这一秒的增量。
  CHECK(!gate.Observe(Make(true, 1, 40, 9000000ull)).force_send);
}

TEST(peer_picture_does_not_fire_before_we_sent_anything) {
  // 我们一帧都还没交出去：首帧由 `video_tx_frames == 0` 那条路保证会发，
  // 这里再强制只会把同一颗首帧重复发一遍。
  PeerPictureGate gate;
  CHECK(!gate.Observe(Make(true, 0, 0, 1000000ull)).force_send);
  CHECK(!gate.Observe(Make(true, 0, 0, 2000000ull)).force_send);
  CHECK(!gate.Observe(Make(true, 0, 1, 3000000ull)).force_send);  // 刚交出去一帧，先等一拍
  CHECK(gate.Observe(Make(true, 0, 1, 4000000ull)).force_send);
}
