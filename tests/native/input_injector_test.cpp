// input_injector 套件：桌面主控端运行时输入队列的丢弃策略与 seq 契约。
//
// 核心不变量：绝不出现「队列里保留了 down、却把对应 up 丢了」。
// 全部用小容量 InputInjector 确定性构造，不 sleep、不碰 socket / host。

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/client_runner.hpp"

namespace {

using nycdesk::protocol::Input;
using nycdesk::protocol::InputKind;
using nycdesk::protocol::MouseButton;
using nycdesk::session::InputInjector;

Input MakeMove(std::uint16_t x) {
  Input event;
  event.kind = InputKind::MouseMove;
  event.x_norm = x;
  return event;
}

Input MakeKey(std::uint16_t scan_code, bool down) {
  Input event;
  event.kind = InputKind::Key;
  event.scan_code = scan_code;
  event.down = down;
  return event;
}

Input MakeButton(MouseButton button, bool down) {
  Input event;
  event.kind = InputKind::MouseButton;
  event.button = button;
  event.down = down;
  return event;
}

Input MakeWheel() {
  Input event;
  event.kind = InputKind::MouseWheel;
  event.wheel = 120;
  return event;
}

Input MakeReleaseAll() {
  Input event;
  event.kind = InputKind::ReleaseAll;
  return event;
}

std::vector<Input> Drain(InputInjector* injector) {
  std::vector<Input> result;
  Input out;
  while (injector->Peek(&out)) {
    result.push_back(out);
    injector->Pop();
  }
  return result;
}

TEST(input_injector_push_pop_seq_monotonic) {
  InputInjector injector(8);
  for (std::uint16_t i = 0; i < 3; ++i) {
    injector.Push(MakeMove(i + 1));
  }
  // 消费三轮。
  Input out;
  for (std::uint32_t expected = 0; expected < 3; ++expected) {
    CHECK(injector.Peek(&out));
    CHECK_EQ(out.seq, expected);
    injector.Pop();
  }
  CHECK(!injector.Peek(&out));
  // 再入队：seq 跨「轮次」继续单调，不重置。
  injector.Push(MakeMove(9));
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.seq, 3u);
}

TEST(input_injector_capacity_drops_oldest_move) {
  InputInjector injector(3);
  injector.Push(MakeMove(1));
  injector.Push(MakeMove(2));
  injector.Push(MakeMove(3));
  injector.Push(MakeMove(4));  // 满：丢最旧 seq=0 (x=1)
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 3u);
  CHECK_EQ(drained[0].x_norm, 2u);
  CHECK_EQ(drained[0].seq, 1u);
  CHECK_EQ(drained[1].x_norm, 3u);
  CHECK_EQ(drained[1].seq, 2u);
  CHECK_EQ(drained[2].x_norm, 4u);
  CHECK_EQ(drained[2].seq, 3u);
}

TEST(input_injector_non_toggle_dropped_singly) {
  InputInjector injector(3);
  injector.Push(MakeMove(1));
  injector.Push(MakeWheel());
  injector.Push(MakeReleaseAll());
  injector.Push(MakeMove(4));  // 满：单项丢队首 MouseMove
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 3u);
  CHECK_EQ(drained[0].kind, InputKind::MouseWheel);
  CHECK_EQ(drained[0].seq, 1u);
  CHECK_EQ(drained[1].kind, InputKind::ReleaseAll);
  CHECK_EQ(drained[2].kind, InputKind::MouseMove);
  CHECK_EQ(drained[2].x_norm, 4u);
}

TEST(input_injector_keeps_adjacent_pair_when_move_available) {
  InputInjector injector(4);
  injector.Push(MakeKey(0x1E, true));   // seq 0
  injector.Push(MakeKey(0x1E, false));  // seq 1
  injector.Push(MakeMove(3));           // seq 2
  injector.Push(MakeMove(4));           // seq 3
  injector.Push(MakeMove(5));           // 满：段1 单项丢 seq2 的 MouseMove，整对保留
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 4u);
  CHECK_EQ(drained[0].kind, InputKind::Key);
  CHECK_EQ(drained[0].down, true);
  CHECK_EQ(drained[0].seq, 0u);
  CHECK_EQ(drained[1].kind, InputKind::Key);
  CHECK_EQ(drained[1].down, false);
  CHECK_EQ(drained[1].seq, 1u);
  CHECK_EQ(drained[2].kind, InputKind::MouseMove);
  CHECK_EQ(drained[2].seq, 3u);
  CHECK_EQ(drained[3].seq, 4u);
  Input out;
  CHECK(!injector.TakeReleaseAllIfPending(&out));  // 段1 不产生 ReleaseAll
}

TEST(input_injector_drops_move_before_non_adjacent_pair) {
  InputInjector injector(5);
  injector.Push(MakeKey(0x1E, true));   // seq 0，down
  injector.Push(MakeMove(2));           // seq 1
  injector.Push(MakeKey(0x1E, false));  // seq 2，up（非紧邻）
  injector.Push(MakeMove(4));           // seq 3
  injector.Push(MakeMove(5));           // seq 4
  injector.Push(MakeMove(6));           // 满：段1 丢 seq1 的 MouseMove，down/up 均留
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 5u);
  CHECK_EQ(drained[0].kind, InputKind::Key);
  CHECK_EQ(drained[0].seq, 0u);
  CHECK_EQ(drained[1].kind, InputKind::Key);
  CHECK_EQ(drained[1].seq, 2u);
  CHECK_EQ(drained[2].seq, 3u);
  CHECK_EQ(drained[3].seq, 4u);
  CHECK_EQ(drained[4].seq, 5u);
}

TEST(input_injector_keeps_button_pair_when_move_available) {
  InputInjector injector(3);
  injector.Push(MakeButton(MouseButton::Left, true));   // seq 0
  injector.Push(MakeButton(MouseButton::Left, false));  // seq 1
  injector.Push(MakeMove(3));                           // seq 2
  injector.Push(MakeMove(4));                           // 满：段1 丢 seq2 的 MouseMove
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 3u);
  CHECK_EQ(drained[0].kind, InputKind::MouseButton);
  CHECK_EQ(drained[0].down, true);
  CHECK_EQ(drained[1].kind, InputKind::MouseButton);
  CHECK_EQ(drained[1].down, false);
  CHECK_EQ(drained[2].seq, 3u);
}

TEST(input_injector_keeps_unpaired_down) {
  InputInjector injector(3);
  injector.Push(MakeKey(0x1E, true));  // seq 0，up 尚未入队
  injector.Push(MakeMove(2));          // seq 1
  injector.Push(MakeMove(3));          // seq 2
  injector.Push(MakeMove(4));          // 满：保留 down，丢队首可安全丢的 MouseMove
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 3u);
  CHECK_EQ(drained[0].kind, InputKind::Key);
  CHECK_EQ(drained[0].down, true);
  CHECK_EQ(drained[0].seq, 0u);
  CHECK_EQ(drained[1].kind, InputKind::MouseMove);
  CHECK_EQ(drained[1].seq, 2u);
  CHECK_EQ(drained[2].seq, 3u);
}

TEST(input_injector_keeps_orphan_up) {
  InputInjector injector(3);
  injector.Push(MakeKey(0x1E, false));  // seq 0，孤立 up（队列内无对应 down）
  injector.Push(MakeMove(2));           // seq 1
  injector.Push(MakeMove(3));           // seq 2
  injector.Push(MakeMove(4));           // 满：段1 丢 MouseMove，up 永不丢
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 3u);
  CHECK_EQ(drained[0].kind, InputKind::Key);
  CHECK_EQ(drained[0].down, false);
  CHECK_EQ(drained[0].seq, 0u);
  CHECK_EQ(drained[1].kind, InputKind::MouseMove);
  CHECK_EQ(drained[1].seq, 2u);
  CHECK_EQ(drained[2].seq, 3u);
}

// verifier 复现的残余反例：down 已被 pump 发出、up 仍滞留队列时触发丢弃，
// 旧策略会把 up 当「孤立 up」删掉 → host 卡键。新策略必须保留该 up。
TEST(input_injector_keeps_up_when_down_already_sent) {
  InputInjector injector(2);
  injector.Push(MakeKey(0x1E, true));  // seq 0
  Input sent;
  CHECK(injector.Peek(&sent));  // 模拟 pump：Peek + Pop 把 down 发给 host
  CHECK_EQ(sent.seq, 0u);
  injector.Pop();
  injector.Push(MakeKey(0x1E, false));  // seq 1，up 滞留队列
  injector.Push(MakeMove(2));           // seq 2
  injector.Push(MakeMove(3));           // 满：段1 丢 seq2 的 MouseMove
  Input out;
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.kind, InputKind::Key);
  CHECK_EQ(out.down, false);
  CHECK_EQ(out.seq, 1u);
  CHECK(!injector.TakeReleaseAllIfPending(&out));  // 未丢 up → 无 ReleaseAll
  injector.Pop();
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.seq, 3u);
}

// 段3 兜底：队列只剩 up（其 down 早已发出）时丢最旧 up，并请求一次 ReleaseAll。
TEST(input_injector_all_up_triggers_release_all) {
  InputInjector injector(2);
  injector.Push(MakeKey(0x1E, true));  // seq 0
  Input sent;
  CHECK(injector.Peek(&sent));
  injector.Pop();                       // down 已由 pump 发出
  injector.Push(MakeKey(0x1E, false));  // seq 1，up A
  injector.Push(MakeKey(0x1F, false));  // seq 2，up B
  injector.Push(MakeKey(0x20, false));  // seq 3，up C；满：段1/段2 无命中 → 段3
  Input out;
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.kind, InputKind::Key);
  CHECK_EQ(out.scan_code, 0x1Fu);  // 最旧 up A 被 pop_front 丢弃
  CHECK_EQ(out.seq, 2u);
  CHECK(!injector.TakeReleaseAllIfPending(&out));  // 队列非空：拒绝，避免 seq 倒序
  injector.Pop();
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.seq, 3u);
  injector.Pop();
  CHECK(!injector.Peek(&out));
  CHECK(injector.TakeReleaseAllIfPending(&out));  // 队列排空后才取
  CHECK_EQ(out.kind, InputKind::ReleaseAll);
  CHECK_EQ(out.seq, 4u);  // 锁内分配，大于此前所有输入
  CHECK(!injector.TakeReleaseAllIfPending(&out));  // 只发一次
  injector.MarkReleaseAllPending();               // 通道忙时放回，下一拍重试
  CHECK(injector.TakeReleaseAllIfPending(&out));
  CHECK_EQ(out.kind, InputKind::ReleaseAll);
  CHECK_EQ(out.seq, 5u);
}

// verifier 抓到的 seq 倒序残余：pump 判定「已排空」与取 ReleaseAll 若不在同一临界区，
// UI 线程可能在这之间 Push 一条更小 seq 的事件，而它下一拍才发 → host 判 stale 丢掉。
// 现在 Take 在锁内要求队列为空，故该事件在队时拒绝取出，下一拍先发它再取新 ReleaseAll。
TEST(input_injector_release_all_waits_for_empty_queue) {
  InputInjector injector(3);
  injector.Push(MakeKey(0x1E, true));  // seq 0
  Input sent;
  CHECK(injector.Peek(&sent));
  injector.Pop();                       // down 已由 pump 发出
  injector.Push(MakeKey(0x1E, false));  // seq 1，up A
  injector.Push(MakeKey(0x1F, false));  // seq 2，up B
  injector.Push(MakeKey(0x20, false));  // seq 3，up C
  injector.Push(MakeKey(0x21, false));  // seq 4，up D；满 → 段3 丢 up A 并置标志
  // 模拟 pump 排空：此刻 drained 为真，但取 ReleaseAll 之前 UI 线程抢到锁。
  Input out;
  while (injector.Peek(&out)) {
    injector.Pop();
  }
  injector.Push(MakeMove(7));  // seq 5，窗口内插入
  CHECK(!injector.TakeReleaseAllIfPending(&out));  // 队列非空：本次不取
  CHECK(injector.Peek(&out));
  CHECK_EQ(out.kind, InputKind::MouseMove);
  CHECK_EQ(out.seq, 5u);  // 先发它
  injector.Pop();
  CHECK(injector.TakeReleaseAllIfPending(&out));  // 再取，seq 必大于 5
  CHECK_EQ(out.kind, InputKind::ReleaseAll);
  CHECK_EQ(out.seq, 6u);
}

TEST(input_injector_all_unpaired_down_fallback) {
  InputInjector injector(2);
  injector.Push(MakeKey(0x1E, true));  // seq 0，down A
  injector.Push(MakeKey(0x1F, true));  // seq 1，down B
  injector.Push(MakeKey(0x20, true));  // seq 2，down C；满：兜底丢最旧 down A
  const std::vector<Input> drained = Drain(&injector);
  CHECK_EQ(drained.size(), 2u);
  CHECK_EQ(drained[0].kind, InputKind::Key);
  CHECK_EQ(drained[0].scan_code, 0x1Fu);
  CHECK_EQ(drained[0].seq, 1u);
  CHECK_EQ(drained[1].scan_code, 0x20u);
  CHECK_EQ(drained[1].seq, 2u);
}

// ---- 文本通道（session.text）----
//
// 核心不变量：
//   1. 文本 seq 与输入 seq **各自独立**（共用一个序列会让文本把输入窗口推高，
//      后续输入被判 stale 丢弃）；
//   2. 队满时**拒收**而不是丢旧项（文本没有配对语义，丢一次就是永久缺字）；
//   3. 文本与输入互不干扰对方的队列与丢弃策略。

nycdesk::protocol::Text MakeText(const char* utf8) {
  nycdesk::protocol::Text event;
  event.text = utf8;
  return event;
}

// 文本不许越过仍在队列里的按键帧。
//
// 两条通道各自有队列、各有发送循环：输入队首因为背压（Busy）停住时，文本循环照样把
// 文本发出去，被控端就会「先上屏、后落键」，同一个字符出现两次。这里的断言是发送端
// 唯一能保证的跨通道顺序事实：输入队列没排空，文本就不许发。
TEST(input_injector_text_waits_for_pending_input) {
  InputInjector injector;
  CHECK(injector.PushText(MakeText("a")));
  // 空输入队列：文本可以发（正常输入之后紧跟的上屏文本）。
  CHECK(injector.TextMayProceed());

  injector.Push(MakeKey(0x001E, true));
  // 队列里还压着一条按键帧（发送端没确认发出去）：文本必须等。
  CHECK(!injector.TextMayProceed());

  (void)Drain(&injector);  // 模拟「这一拍把输入发完了」
  CHECK(injector.TextMayProceed());
  CHECK_EQ(injector.text_pending(), 1u);  // 等待期间文本一条都没丢
}

TEST(input_injector_text_seq_is_independent_of_input_seq) {  InputInjector injector;
  // 先塞几条输入，把输入 seq 推到 3。
  injector.Push(MakeMove(1));
  injector.Push(MakeMove(2));
  injector.Push(MakeMove(3));

  CHECK(injector.PushText(MakeText("hi")));
  nycdesk::protocol::Text text;
  CHECK(injector.PeekText(&text));
  CHECK_EQ(text.text, std::string("hi"));
  // 关键断言：文本 seq 从 0 起，**不受**输入 seq 影响。
  CHECK_EQ(text.seq, 0u);
  injector.PopText();

  CHECK(injector.PushText(MakeText("yo")));
  CHECK(injector.PeekText(&text));
  CHECK_EQ(text.seq, 1u);

  // 输入侧 seq 也没被文本推动，仍然从 0 开始递增。
  Input input;
  CHECK(injector.Peek(&input));
  CHECK_EQ(input.seq, 0u);
}

TEST(input_injector_text_queue_rejects_when_full_instead_of_dropping) {
  InputInjector injector;
  // 文本容量 64：塞满后必须拒收（返回 false），而不是悄悄丢掉最早那条。
  for (int i = 0; i < 64; ++i) {
    CHECK(injector.PushText(MakeText("x")));
  }
  CHECK_EQ(injector.text_pending(), 64u);
  CHECK(!injector.PushText(MakeText("overflow")));
  CHECK_EQ(injector.text_pending(), 64u);

  // 队首仍是第一条，没有被「丢最旧」替换。
  nycdesk::protocol::Text head;
  CHECK(injector.PeekText(&head));
  CHECK_EQ(head.seq, 0u);
}

TEST(input_injector_text_and_input_queues_are_independent) {
  InputInjector injector(2);
  // 输入队列只装 2 条，塞 3 条会触发丢弃；文本队列不受影响。
  injector.Push(MakeMove(1));
  injector.Push(MakeMove(2));
  CHECK(injector.PushText(MakeText("keep")));
  injector.Push(MakeMove(3));  // 输入队列满：丢最旧 Move（段1 非 toggle）

  CHECK_EQ(injector.text_pending(), 1u);
  nycdesk::protocol::Text text;
  CHECK(injector.PeekText(&text));
  CHECK_EQ(text.text, std::string("keep"));

  // 输入队列确实发生了丢弃（只剩 2 条），且与文本无关。
  std::size_t input_count = 0;
  Input input;
  while (injector.Peek(&input)) {
    injector.Pop();
    ++input_count;
  }
  CHECK_EQ(input_count, 2u);
}

TEST(input_injector_text_replace_len_passes_through) {
  InputInjector injector;
  nycdesk::protocol::Text event;
  event.text = "x";
  event.replace_len = 2;  // 回改：先删末尾 2 个 UTF-16 码元
  CHECK(injector.PushText(event));

  nycdesk::protocol::Text out;
  CHECK(injector.PeekText(&out));
  CHECK_EQ(out.replace_len, 2u);
  CHECK_EQ(out.text, std::string("x"));
}

TEST(input_injector_empty_text_still_consumes_a_seq) {
  InputInjector injector;
  // 空文本是「无操作」但不该打乱序号语义：仍然入队、仍然分配 seq，
  // 由发送方/接收方按空串忽略。这样调用方不必自己判断空串。
  CHECK(injector.PushText(MakeText("")));
  nycdesk::protocol::Text out;
  CHECK(injector.PeekText(&out));
  CHECK_EQ(out.seq, 0u);
  CHECK(out.text.empty());
}

}  // namespace

// ---------------------------------------------------------------------------
// DisplayTarget：多屏切屏请求的「只发最新一次」语义
//
// 这一段守的是两件事：
//   1. 连点两次屏表只该发最后一块屏的 START（中间那块白重建一次采集 + 一个关键帧）；
//   2. 发失败时请求不能丢（MarkPending 之后下一拍必须重发），否则「切了屏但画面没换」
//      会变成一个没有任何日志的静默错位。
// ---------------------------------------------------------------------------
TEST(display_target_only_latest_request_survives) {
  nycdesk::session::DisplayTarget target(0);
  std::uint32_t out = 0;
  CHECK(!target.TakePending(&out));  // 初始没有待发请求（默认 0 = 主屏，不用发）

  target.Set(2);
  target.Set(3);
  CHECK(target.TakePending(&out));
  CHECK_EQ(out, static_cast<std::uint32_t>(3));
  CHECK(!target.TakePending(&out));  // 取走之后不再重复发送
  CHECK_EQ(target.current(), static_cast<std::uint32_t>(3));
}

TEST(display_target_requeue_after_send_failure) {
  nycdesk::session::DisplayTarget target(1);
  std::uint32_t out = 0;
  target.Set(2);
  CHECK(target.TakePending(&out));
  CHECK_EQ(out, static_cast<std::uint32_t>(2));
  target.MarkPending();  // 通道忙：这条 START 没发出去
  CHECK(target.TakePending(&out));
  CHECK_EQ(out, static_cast<std::uint32_t>(2));
  CHECK(!target.TakePending(&out));
}

// ---------------------------------------------------------------------------
// CameraControl：主控端「打开对端摄像头」按钮的请求语义
//
// 守三件事：
//   1. 会话建立本身**不**产生请求（不看按钮就不该碰对方的摄像头）；
//   2. 起流请求里带的是用户这一次点下去的规格，不是上一次的残留；
//   3. 通道忙时请求不能丢 —— 丢了就是「点了没反应」，而界面上还显示"正在启动"。
// ---------------------------------------------------------------------------
TEST(camera_control_has_no_request_until_requested) {
  nycdesk::session::CameraControl control;
  nycdesk::session::CameraRequest request;
  CHECK(!control.TakePending(&request));
}

TEST(camera_control_start_carries_latest_request) {
  nycdesk::session::CameraControl control;
  nycdesk::session::CameraRequest first;
  first.start = true;
  first.width = 640;
  first.height = 480;
  first.fps = 15;
  first.kbps = 800;
  control.RequestStart(first);

  nycdesk::session::CameraRequest second;
  second.start = true;
  second.camera_id = "cam-2";
  second.width = 1280;
  second.height = 720;
  second.fps = 30;
  second.kbps = 2000;
  control.RequestStart(second);  // 第一次还没发出去就又点了一次：只发最新那一次

  nycdesk::session::CameraRequest out;
  CHECK(control.TakePending(&out));
  CHECK(out.start);
  CHECK_EQ(out.camera_id, std::string("cam-2"));
  CHECK_EQ(out.width, static_cast<std::uint16_t>(1280));
  CHECK_EQ(out.height, static_cast<std::uint16_t>(720));
  CHECK_EQ(out.fps, static_cast<std::uint16_t>(30));
  CHECK_EQ(out.kbps, static_cast<std::uint32_t>(2000));
  CHECK(!control.TakePending(&out));
}

TEST(camera_control_stop_overrides_pending_start) {
  nycdesk::session::CameraControl control;
  nycdesk::session::CameraRequest start;
  start.start = true;
  start.width = 640;
  start.height = 480;
  start.fps = 15;
  start.kbps = 800;
  control.RequestStart(start);
  control.RequestStop();  // 用户打开后立刻又关掉：不能先起流再停

  nycdesk::session::CameraRequest out;
  CHECK(control.TakePending(&out));
  CHECK(!out.start);
  CHECK(out.camera_id.empty());
  CHECK(!control.TakePending(&out));
}

TEST(camera_control_requeue_after_send_failure) {
  nycdesk::session::CameraControl control;
  nycdesk::session::CameraRequest start;
  start.start = true;
  start.width = 640;
  start.height = 480;
  start.fps = 15;
  start.kbps = 800;
  control.RequestStart(start);
  nycdesk::session::CameraRequest out;
  CHECK(control.TakePending(&out));
  control.MarkPending();  // 通道忙：这条 camera_start 没发出去
  nycdesk::session::CameraRequest again;
  CHECK(control.TakePending(&again));
  CHECK(again.start);
  CHECK_EQ(again.width, static_cast<std::uint16_t>(640));
  CHECK(!control.TakePending(&again));
}

// 停流请求必须带非空 camera_id（判别键）：空串会被对端 DecodeCameraStop 直接拒掉，
// 停流静默丢失、被控端摄像头一直开着（2026-12-25 实测：关窗后宿主 camera_live 照旧）。
TEST(camera_stop_uses_actual_camera_id_from_state) {
  nycdesk::protocol::CameraState state{};
  state.camera_id = "synthetic:pattern";
  state.state = nycdesk::protocol::CameraStreamState::Streaming;
  const nycdesk::protocol::CameraStop stop =
      nycdesk::session::MakeCameraStop(state, "requested-id");
  CHECK_EQ(stop.camera_id, std::string("synthetic:pattern"));
  // 用产品自己的解码器判：这条 stop 在线上成立。
  nycdesk::protocol::CameraStop decoded{};
  CHECK(nycdesk::protocol::DecodeCameraStop(nycdesk::protocol::EncodeCameraStop(stop), &decoded));
  CHECK_EQ(decoded.camera_id, std::string("synthetic:pattern"));
  // 还没收到 camera_state 时退回起流请求里的 id。
  nycdesk::protocol::CameraState empty{};
  CHECK_EQ(nycdesk::session::MakeCameraStop(empty, "requested-id").camera_id,
           std::string("requested-id"));
  // 两边都没有：结果为空，调用方据此不发（空 id 发出去必然被拒）。
  CHECK(nycdesk::session::MakeCameraStop(empty, "").camera_id.empty());
  // 坏输入对照：空 camera_id 的 stop 确实过不了解码器 —— 证明上面那条断言不是恒绿。
  nycdesk::protocol::CameraStop bad{};
  nycdesk::protocol::CameraStop ignored{};
  CHECK(!nycdesk::protocol::DecodeCameraStop(nycdesk::protocol::EncodeCameraStop(bad), &ignored));
}
