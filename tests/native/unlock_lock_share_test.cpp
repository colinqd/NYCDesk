// 锁屏共享布局/几何/令牌的纯逻辑单测。
//
// 这些数字一旦算错，现场表现是「画面有、点击偏」或「助手与宿主对同一块内存的长度理解
// 不一致」——两种都只能在真机锁屏时暴露，所以必须在这里先钉死。

#include <cstdint>
#include <string>

#include "mini_test.hpp"

#ifdef _WIN32
#include <windows.h>
#endif
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/lock_stop_event_win.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

}  // namespace

TEST(unlock_lock_share_layout_aligns_sections) {
  LockShareLayout layout{};
  CHECK(ComputeLockShareLayout(1920, 1080, &layout) == Status::Ok);
  CHECK_EQ(layout.header_offset, static_cast<std::size_t>(0));
  CHECK_EQ(layout.ring_offset, static_cast<std::size_t>(128));
  CHECK_EQ(layout.frames_offset % 64, static_cast<std::size_t>(0));
  CHECK_EQ(layout.frame_bytes, static_cast<std::size_t>(1920 * 1080 * 4));
  CHECK_EQ(layout.total_bytes,
           layout.frames_offset + layout.frame_bytes * kLockFrameBuffers);
  // 33 MB 量级：不为 4K 预留（上限压到 1080p 是刻意的，见头文件）。
  CHECK(layout.total_bytes > 30u * 1024u * 1024u);
  CHECK(layout.total_bytes < 36u * 1024u * 1024u);
}

TEST(unlock_lock_share_layout_rejects_bad_bounds) {
  LockShareLayout layout{};
  CHECK(ComputeLockShareLayout(0, 1080, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 0, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1921, 1080, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 1081, &layout) == Status::InvalidArgument);
  CHECK(ComputeLockShareLayout(1920, 1080, nullptr) == Status::InvalidArgument);
}

TEST(unlock_lock_share_capture_size_keeps_small_and_scales_large) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(ComputeLockScreenCaptureSize(800, 600, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(800));
  CHECK_EQ(height, static_cast<std::uint32_t>(600));

  CHECK(ComputeLockScreenCaptureSize(3840, 2160, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(1920));
  CHECK_EQ(height, static_cast<std::uint32_t>(1080));

  // 超宽屏：按较紧的那一维缩，另一边留余量，不拉伸。
  CHECK(ComputeLockScreenCaptureSize(3440, 1440, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(width, static_cast<std::uint32_t>(1920));
  CHECK_EQ(height, static_cast<std::uint32_t>(802));
  CHECK(width <= 1920 && height <= 1080);

  // 竖屏：宽度成为紧约束，高度顶满。
  CHECK(ComputeLockScreenCaptureSize(1080, 1920, 1920, 1080, &width, &height) == Status::Ok);
  CHECK_EQ(height, static_cast<std::uint32_t>(1080));
  CHECK(width <= 1080);
  CHECK_EQ(width % 2, static_cast<std::uint32_t>(0));
}

TEST(unlock_lock_share_capture_size_rejects_invalid) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(ComputeLockScreenCaptureSize(0, 1080, 1920, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 0, 1920, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 1080, 0, 1080, &width, &height) ==
        Status::InvalidArgument);
  CHECK(ComputeLockScreenCaptureSize(1920, 1080, 1920, 1080, nullptr, &height) ==
        Status::InvalidArgument);
}

TEST(unlock_lock_share_point_maps_frame_back_to_source_rect) {
  std::int32_t x = 0;
  std::int32_t y = 0;
  // 源矩形 3840x2160 从 x=-100 开始，帧缩到 1920x1080。
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, -100, 0, 3840, 2160, &x, &y) == Status::Ok);
  CHECK_EQ(x, -100);
  CHECK_EQ(y, 0);
  CHECK(MapLockScreenPoint(10000, 10000, 1920, 1080, -100, 0, 3840, 2160, &x, &y) ==
        Status::Ok);
  CHECK_EQ(x, 3739);
  CHECK_EQ(y, 2159);
  CHECK(MapLockScreenPoint(5000, 5000, 1920, 1080, -100, 0, 3840, 2160, &x, &y) ==
        Status::Ok);
  CHECK_EQ(x, 1821);
  CHECK_EQ(y, 1081);
}

TEST(unlock_lock_share_point_rejects_zero_geometry) {
  std::int32_t x = 0;
  std::int32_t y = 0;
  CHECK(MapLockScreenPoint(0, 0, 0, 1080, 0, 0, 1920, 1080, &x, &y) == Status::InvalidArgument);
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, 0, 0, 0, 1080, &x, &y) == Status::InvalidArgument);
  CHECK(MapLockScreenPoint(0, 0, 1920, 1080, 0, 0, 1920, 1080, nullptr, &y) ==
        Status::InvalidArgument);
}

TEST(unlock_lock_share_sendinput_absolute_handles_negative_origin) {
  // 副屏在主屏左侧（origin=-1920, extent=3840）时，point=0 是虚拟桌面正中间。
  CHECK_EQ(ToSendInputAbsolute(0, -1920, 3840), static_cast<std::int32_t>(32776));
  CHECK_EQ(ToSendInputAbsolute(-1920, -1920, 3840), static_cast<std::int32_t>(0));
  CHECK_EQ(ToSendInputAbsolute(1919, -1920, 3840), static_cast<std::int32_t>(65535));
  // 越界夹住，不产生负的绝对坐标。
  CHECK_EQ(ToSendInputAbsolute(-5000, -1920, 3840), static_cast<std::int32_t>(0));
  CHECK_EQ(ToSendInputAbsolute(5000, -1920, 3840), static_cast<std::int32_t>(65535));
  // 退化几何：没有可映射的区域。
  CHECK_EQ(ToSendInputAbsolute(10, 0, 1), static_cast<std::int32_t>(0));
}

TEST(unlock_lock_share_token_and_object_names) {
  const std::string token = "0123456789abcdef";
  CHECK(IsValidLockShareToken(token));
  CHECK(!IsValidLockShareToken("0123456789ABCDEF"));
  CHECK(!IsValidLockShareToken("0123456789abcde"));
  CHECK(!IsValidLockShareToken("g123456789abcdef"));
  CHECK(LockShareObjectName(token, "mem") == "Global\\NYCDeskLock-0123456789abcdef-mem");
  CHECK(LockShareObjectName(token, "frame") == "Global\\NYCDeskLock-0123456789abcdef-frame");
  CHECK(LockShareObjectName(token, "input") == "Global\\NYCDeskLock-0123456789abcdef-input");
  CHECK(LockShareObjectName(token, "stop") == "Global\\NYCDeskLock-0123456789abcdef-stop");
  CHECK(LockShareObjectName(token, "ready") == "Global\\NYCDeskLock-0123456789abcdef-ready");
  CHECK(LockShareObjectName(token, "other").empty());
  CHECK(LockShareObjectName("bad", "mem").empty());
}

TEST(unlock_lock_share_token_from_bytes_is_lowercase_hex) {
  const std::uint8_t bytes[8] = {0x00, 0x0F, 0xA5, 0x5A, 0xFF, 0x10, 0x01, 0x80};
  CHECK(LockShareTokenFromBytes(bytes, sizeof(bytes)) == "000fa55aff100180");
  CHECK(LockShareTokenFromBytes(bytes, 4).empty());
  CHECK(LockShareTokenFromBytes(nullptr, 8).empty());
}

TEST(unlock_lock_share_start_validation) {
  LockScreenStart request;
  std::string why;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);  // 宽高都为 0 = 取主屏
  request.width = 1920;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.height = 1080;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);
  request.max_fps = 0;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.max_fps = 61;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.max_fps = 30;
  request.width = 20000;
  CHECK(ValidateLockScreenStart(request, &why) == Status::InvalidArgument);
  request.width = 3840;
  request.height = 2160;
  request.x = -1920;
  CHECK(ValidateLockScreenStart(request, &why) == Status::Ok);
}

TEST(unlock_lock_share_caps_failure_says_three_different_things) {
  // 三种失败在真机上对应三个不同的下一步动作；压成一句就会让用户做错事。
  ClientResult result;
  std::string why;
  session::LockShareFailure failure = session::LockShareFailure::None;

  result.outcome = ClientOutcome::ServiceUnavailable;
  result.status = Status::NotFound;
  CHECK(ClassifyLockShareCaps(result, 0, &failure, &why) == Status::NotSupported);
  CHECK(why.find("不可达") != std::string::npos);
  CHECK(why.find("过旧") == std::string::npos);
  // 分类必须与文案同源：宿主把这一项原样变成主控端的 LockShareReason。
  CHECK(failure == session::LockShareFailure::ServiceUnavailable);

  // 管道通了但没回包：服务忙，重试有用，不许说成能力缺失。
  result = ClientResult{};
  result.status = Status::Timeout;
  CHECK(ClassifyLockShareCaps(result, 0, &failure, &why) == Status::Busy);
  CHECK(why.find("稍后重试") != std::string::npos);
  CHECK(why.find("过旧") == std::string::npos);
  CHECK(failure == session::LockShareFailure::ServiceBusy);

  // 连上了但能力位里没有锁屏共享：这才是「组件过旧」。
  result = ClientResult{};
  result.outcome = ClientOutcome::Ok;
  result.status = Status::Ok;
  CHECK(ClassifyLockShareCaps(result, kCapsUnlock, &failure, &why) == Status::NotSupported);
  CHECK(why.find("过旧") != std::string::npos);
  CHECK(failure == session::LockShareFailure::ServiceTooOld);

  // 带锁屏共享位：Ok，且不改动 detail（调用方可能已经填了别的原因）。
  why = "unchanged";
  CHECK(ClassifyLockShareCaps(result, kCapsUnlock | kCapsLockScreenShare, &failure, &why) ==
        Status::Ok);
  CHECK_EQ(why, std::string("unchanged"));
  CHECK(failure == session::LockShareFailure::None);
}

// NYCD-321 第 2 项：锁屏采集的桌面跟随判据。
//
// 现场（2026-12-21）：`lock_screen share=on` 之后 24–29ms 就 `share=lost reason=IoError`。
// 根因是助手把"桌面名恒等于 Winlogon"当成继续采集的前提：锁屏那一刻输入桌面短暂是
// Winlogon（ready 因此置位、宿主因此报 share=on），几十毫秒后系统切回 Default（壁纸态），
// 下一拍读到 Default 就退出 —— 助手退出、capture_alive=0、宿主 Acquire 立刻 IoError。
//
// 这条用例钉住的是"桌面名变了该换桌面，不是该退出"。
TEST(unlock_lock_share_desktop_follow_rebinds_instead_of_exiting) {
  using nycdesk::unlock::DecideLockDesktop;
  using nycdesk::unlock::LockDesktopAction;

  // 锁着、已绑在 Winlogon、这一拍读到 Default：**换桌面**（现场那一跳）。
  //
  // 2026-12-21 窗口 7e 曾把这条改成 kKeep（「锁着只跟随安全桌面」），实测更差 ——
  // 用户看不到幕布了。输入桌面在锁屏态本来就会在 Winlogon 与 Default 之间跳，
  // 跟着跳才是能出画面的那条路。已回滚。
  CHECK(DecideLockDesktop("Default", "Winlogon", true, true) == LockDesktopAction::kBind);
  // 锁着、还没绑过：绑。
  CHECK(DecideLockDesktop("Winlogon", "", true, true) == LockDesktopAction::kBind);
  // 锁着、桌面没变：照常采集。
  CHECK(DecideLockDesktop("Winlogon", "Winlogon", true, true) == LockDesktopAction::kKeep);
  CHECK(DecideLockDesktop("Default", "Default", true, true) == LockDesktopAction::kKeep);
  // 读不到桌面（切换中）：等下一拍，不许当成"解锁"也不许退出。
  CHECK(DecideLockDesktop("", "Winlogon", true, true) == LockDesktopAction::kWait);
  // 会话解锁：退出（这是唯一该退出的条件之一，另一个是宿主心跳消失）。
  CHECK(DecideLockDesktop("Default", "Winlogon", true, false) == LockDesktopAction::kExitUnlocked);
  // 锁态未知：**不退出**（宁可多采一拍，也不许把"不知道"当成"解锁"）。桌面照旧跟着走 ——
  // 绑定本身没有副作用，而"锁态未知"那几拍本来就不出帧（循环里 !lock_known 会 continue）。
  CHECK(DecideLockDesktop("Default", "Winlogon", false, false) == LockDesktopAction::kBind);
}

// 宿主判「助手没了」之前必须先核实它是否还在跳（2026-12-21 两轮现场的鸡生蛋）。
// 现场形状：宿主 `acquire_fault branch=helper_gone capture_alive=0` ↔ 助手「宿主要求停止」，
// 而 `capture_reinit=Ok` 说明通道本身可恢复 —— 只凭一次 capture_alive==0 就收掉整条共享，
// 会把「这一拍没等到」升级成「共享断了」。
TEST(unlock_lock_share_helper_liveness_needs_heartbeat) {
  using nycdesk::unlock::DecideHelperLiveness;
  using nycdesk::unlock::HelperHeartbeatAlive;
  using nycdesk::unlock::HelperLiveness;
  constexpr std::uint64_t kWindow = 1500;
  constexpr std::uint64_t kNow = 100000;
  // capture_alive 为真：活着，不看心跳。
  CHECK(DecideHelperLiveness(1, 0, kNow, kWindow) == HelperLiveness::kAlive);
  CHECK(DecideHelperLiveness(1, kNow - 99999, kNow, kWindow) == HelperLiveness::kAlive);
  // 现场那一拍：capture_alive=0 但心跳刚跳过 → 还活着（不许判死）。
  CHECK(DecideHelperLiveness(0, kNow - 40, kNow, kWindow) == HelperLiveness::kAlive);
  CHECK(DecideHelperLiveness(0, kNow - kWindow, kNow, kWindow) == HelperLiveness::kAlive);
  // 心跳过期 → 真的没了。
  CHECK(DecideHelperLiveness(0, kNow - (kWindow + 1), kNow, kWindow) == HelperLiveness::kGone);
  // 心跳从没写过（老助手 / 还没进循环）：只能信 capture_alive。
  CHECK(DecideHelperLiveness(0, 0, kNow, kWindow) == HelperLiveness::kGone);
  // 2026-12-23 解锁现场：助手退出前最后一拍心跳与 capture_alive=0 落在同一毫秒，
  // age=0 不是「从没写过」—— 刚写过的心跳是最新鲜的一拍，必须判活着。
  CHECK(DecideHelperLiveness(0, kNow, kNow, kWindow) == HelperLiveness::kAlive);
}

// 2026-12-23 现场：幕布在 Default 上掀开之后，助手在 Default 上就调 AdvanceToPasswordScreen，
// 阻塞 600ms + 2000ms 等「线程桌面 == 输入桌面」，而线程桌面只有主循环的桌面跟随才会变 ——
// 每次都等满 2 秒再 SendInput 失败（err=5），心跳停摆 2.6 秒，宿主 1.5 秒就判 helper_stale，
// 锁屏共享每 ~30 秒断一次。
//
// 判据：只有线程已经绑在安全桌面（Winlogon）且它就是当前输入桌面时才推进；Default 上等
// 桌面跟随把线程绑到 Winlogon，不在这里点。
TEST(unlock_lock_share_advance_waits_for_secure_desktop) {
  using nycdesk::unlock::AdvanceAction;
  using nycdesk::unlock::DecideAdvancePasswordScreen;

  // 幕布态（Default）：不推进，等系统切到 Winlogon。
  CHECK(DecideAdvancePasswordScreen("Default", "Default") == AdvanceAction::kWait);
  // 线程还在 Default、输入桌面已经切到 Winlogon：等桌面跟随重新绑。
  CHECK(DecideAdvancePasswordScreen("Default", "Winlogon") == AdvanceAction::kWait);
  // 线程在 Winlogon、输入桌面已经切回 Default：SendInput 必然 err=5，等重新绑。
  CHECK(DecideAdvancePasswordScreen("Winlogon", "Default") == AdvanceAction::kWait);
  // 输入桌面读不到（切换中）：等下一拍。
  CHECK(DecideAdvancePasswordScreen("Winlogon", "") == AdvanceAction::kWait);
  CHECK(DecideAdvancePasswordScreen("", "Winlogon") == AdvanceAction::kWait);
  // 线程与输入桌面都在 Winlogon：可以推进。
  CHECK(DecideAdvancePasswordScreen("Winlogon", "Winlogon") == AdvanceAction::kAdvance);
  // 大小写不敏感（IsSecureDesktopName 的口径）。
  CHECK(DecideAdvancePasswordScreen("winlogon", "WINLOGON") == AdvanceAction::kAdvance);
}

// 助手心跳的写入间隔必须远小于宿主判「助手没了」的窗口：心跳线程每 100ms 写一次，
// 宿主 1500ms 才判死，中间能容下十几次调度延迟。
TEST(unlock_lock_share_helper_heartbeat_interval_fits_alive_window) {
  // volatile 挡住 MSVC /W4 的 C4127（`if (!(常量表达式))`，/WX 下即失败）。
  volatile std::uint64_t interval = kLockHelperHeartbeatIntervalMs;
  volatile std::uint64_t window = kLockHelperAliveWindowMs;
  volatile std::uint64_t grace = kLockHelperStartGraceMs;
  CHECK(interval > 0);
  CHECK(interval * 3 <= window);
  CHECK(window < grace);
}

#ifdef _WIN32
// 「停止」事件必须每轮 Start 前清回未置位。
//
// 2026-12-21 的根因：`stop` 是**手动复位**的命名事件，跨进程共享；`Stop()` 只 SetEvent
// 从不 ResetEvent，而手动复位事件一旦置位就永远保持置位。助手循环第一拍就
// `WaitForMultipleObjects({stop, input})`，看到已置位立刻退出 —— 于是**只要历史上发生过
// 一次 Stop()，之后每个新助手都会在首帧后几十毫秒自杀**（现场 helper-1.log 里
// 「切到安全桌面 → 首帧 → 23~48ms 后宿主要求停止」）。宿主侧却没有任何 share=lost，
// frame_id 冻结 —— 宿主以为通道还活着，助手已经退了。
//
// 这条用例直接验那个机制：手动复位事件置位后，ResetLockShareStopEvent 必须把它清回
// 未置位，并且如实回报「之前是置位的」。
TEST(unlock_lock_share_stop_event_reset_between_runs) {
  using nycdesk::unlock::ResetLockShareStopEvent;
  const std::wstring name = L"nycdesk-test-stop-" + std::to_wstring(::GetCurrentProcessId());
  HANDLE event = ::CreateEventW(nullptr, TRUE /* manual-reset：与生产同一口径 */, FALSE,
                                name.c_str());
  CHECK(event != nullptr);
  if (event == nullptr) {
    return;
  }
  // 第一轮：未置位 → 复位是空操作，回报 false。
  CHECK(!ResetLockShareStopEvent(event));
  CHECK(::WaitForSingleObject(event, 0) == WAIT_TIMEOUT);

  // 模拟一次 Stop()：置位之后手动复位事件会**一直**保持置位。
  CHECK(::SetEvent(event) != FALSE);
  CHECK(::WaitForSingleObject(event, 0) == WAIT_OBJECT_0);

  // 下一轮 Start 之前复位：必须清掉，并且回报「之前是置位的」。
  CHECK(ResetLockShareStopEvent(event));
  CHECK(::WaitForSingleObject(event, 0) == WAIT_TIMEOUT);

  // 再置位再复位一次：连续 Start→Stop→Start 不会把信号漏下去。
  CHECK(::SetEvent(event) != FALSE);
  CHECK(ResetLockShareStopEvent(event));
  CHECK(::WaitForSingleObject(event, 0) == WAIT_TIMEOUT);

  ::CloseHandle(event);
}
// 锁屏界面的「保持」：Windows 无输入约 4 分钟退回壁纸屏，助手要主动抑制空闲。
//
// 红证：把 `DecideKeepAlive` 改成永远返回空决策（不抑制），第一条断言就红 ——
// 现场表现正是「放置 4 分钟后密码框消失」（2026-12-22 真机 v3）。
TEST(unlock_lock_share_keepalive_nudges_on_interval) {
  using nycdesk::unlock::DecideKeepAlive;

  // 间隔没到：什么都不做（抑制动作本身也是输入，不能每拍都发）。
  const auto idle = DecideKeepAlive(1000, 900, 40.0, 40.0, 60000, 8.0);
  CHECK(!idle.nudge);
  CHECK(!idle.re_advance);
  CHECK(!idle.set_baseline);

  // 间隔到了、还没有基线：发一次抑制，并把这一拍记成基线。
  const auto first = DecideKeepAlive(61000, 1000, 40.0, 0.0, 60000, 8.0);
  CHECK(first.nudge);
  CHECK(first.set_baseline);
  CHECK(!first.re_advance);

  // 间隔到了、界面还在密码框那一屏（亮度没变）：只抑制，不点击。
  const auto steady = DecideKeepAlive(121000, 61000, 41.0, 40.0, 60000, 8.0);
  CHECK(steady.nudge);
  CHECK(!steady.set_baseline);
  CHECK(!steady.re_advance);

  // 间隔到了、亮度掉回壁纸屏那一档：补一次点击推进回去。
  const auto reverted = DecideKeepAlive(181000, 121000, 20.0, 40.0, 60000, 8.0);
  CHECK(reverted.nudge);
  CHECK(reverted.re_advance);
}

// 调用点时序：`last_ms == now_ms`（旧调用点先写 `last_keepalive_ms = now` 再传进来）。
// 差 0 < interval 必然早退返回全 false —— 所以调用点必须传更新前的 last_ms。
// 这条用例把「传刚更新的 now 等于什么都没做」钉住，防止再有人把赋值挪回调用之前。
TEST(unlock_lock_share_keepalive_skips_when_last_equals_now) {
  using nycdesk::unlock::DecideKeepAlive;

  const auto same = DecideKeepAlive(61000, 61000, 40.0, 0.0, 60000, 8.0);
  CHECK(!same.nudge);
  CHECK(!same.re_advance);
  CHECK(!same.set_baseline);

  // 同一拍改用更新前的 last_ms（调用点修复后的口径）：间隔已到，抑制与基线都生效。
  const auto prev = DecideKeepAlive(61000, 1000, 40.0, 0.0, 60000, 8.0);
  CHECK(prev.nudge);
  CHECK(prev.set_baseline);
  CHECK(!prev.re_advance);
}

#endif  // _WIN32

// 共享刚起来时不能拿 header 里的旧心跳判死。
//
// 红证（2026-12-22 17:10 真机）：`lock_screen share=on` 与
// `lock_screen share=stale reason=helper_heartbeat` 落在**同一毫秒**，然后 `share=off`、
// 3 秒后重建、再判死 —— 用户看到的是「锁上后主控端没有反应」。
// 根因：共享段是复用的，header 里还留着**上一个助手**的心跳，`now - heartbeat` 早就超窗。
TEST(unlock_lock_share_helper_heartbeat_grace) {
  constexpr std::uint64_t kGrace = 5000;
  constexpr std::uint64_t kWindow = 1500;
  const std::uint64_t now = 1000000;

  // 刚起来（age=0）+ 旧心跳（now-60000）：宽限期内一律当活着。
  CHECK(HelperHeartbeatAlive(now - 60000, now, /*share_age_ms=*/0, kGrace, kWindow));
  CHECK(HelperHeartbeatAlive(now - 60000, now, /*share_age_ms=*/kGrace, kGrace, kWindow));

  // 过了宽限期，旧心跳就该判死 —— 否则「助手真的死了」永远发现不了。
  CHECK(!HelperHeartbeatAlive(now - 60000, now, /*share_age_ms=*/kGrace + 1, kGrace, kWindow));

  // 宽限期之后心跳是新的：活着。
  CHECK(HelperHeartbeatAlive(now - 100, now, kGrace + 1, kGrace, kWindow));
  // 宽限期之后心跳刚好超窗：死了。
  CHECK(!HelperHeartbeatAlive(now - (kWindow + 1), now, kGrace + 1, kGrace, kWindow));

  // 老助手不写心跳（0）：不参与这条判据，别误杀。
  CHECK(HelperHeartbeatAlive(0, now, kGrace + 1, kGrace, kWindow));
}

// 输入环边界（NYCD-352 F-07）：capacity 只用缓存值、积压超容丢弃重同步。
//
// 红证：把 PlanInputDrain 改回 `count = head - tail`（不钳制）时，超容/伪造 head 的断言
// 会得到 0xFFFFFFFF 条（旧实现就是几十亿次注入）；capacity=0 时旧实现直接除零。
TEST(unlock_lock_share_input_drain_bounds) {
  // 正常积压：处理 [tail, head) 这一段。
  LockInputBatch batch = PlanInputDrain(10, 7, 256);
  CHECK_EQ(batch.tail, static_cast<std::uint32_t>(7));
  CHECK_EQ(batch.count, static_cast<std::uint32_t>(3));

  // 空环。
  batch = PlanInputDrain(10, 10, 256);
  CHECK_EQ(batch.tail, static_cast<std::uint32_t>(10));
  CHECK_EQ(batch.count, static_cast<std::uint32_t>(0));

  // 32 位回绕：head 越过 2^32 之后 head - tail 仍然是真实积压条数。
  batch = PlanInputDrain(2, 0xFFFFFFFEu, 256);
  CHECK_EQ(batch.tail, static_cast<std::uint32_t>(0xFFFFFFFEu));
  CHECK_EQ(batch.count, static_cast<std::uint32_t>(4));

  // 伪造/损坏的 head：积压超过容量 → 丢弃并重同步，不迭代几十亿次。
  batch = PlanInputDrain(0xFFFFFFFFu, 0, 256);
  CHECK_EQ(batch.tail, static_cast<std::uint32_t>(0xFFFFFFFFu));
  CHECK_EQ(batch.count, static_cast<std::uint32_t>(0));

  // 共享内存里的 capacity 被改成 0：不能除零，直接重同步。
  batch = PlanInputDrain(42, 7, 0);
  CHECK_EQ(batch.tail, static_cast<std::uint32_t>(42));
  CHECK_EQ(batch.count, static_cast<std::uint32_t>(0));
}
