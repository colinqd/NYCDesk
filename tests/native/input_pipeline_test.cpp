// input_pipeline 套件：策略层契约（seq 窗口、移动合并、扫描码/kind 拒收、ReleaseAll）。
//
// 全部用 FakeInputBackend + FakeClock：不 sleep、不碰 SendInput，CI 上确定性可跑。

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/input/input_pipeline.hpp"
#include "nycdesk/input/input_stats_throttle.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace {

using nycdesk::FakeClock;
using nycdesk::Modifiers;
using nycdesk::NormPoint;
using nycdesk::RelDelta;
using nycdesk::ScanCode;
using nycdesk::Status;
using nycdesk::input::InputPipeline;
using nycdesk::input::kInputModifierShift;
using nycdesk::input::ReleaseReason;
using nycdesk::media::InputBackend;
using nycdesk::protocol::Input;
using nycdesk::protocol::InputKind;
using nycdesk::protocol::MouseButton;

// 类成员名 MouseButton 会遮蔽同名类型，类内用这个别名。
using ProtocolMouseButton = nycdesk::protocol::MouseButton;

// 按调用顺序记录，用于验证「移动合并后仍保持 Button 顺序」这类时序契约。
struct Call {
  enum class Kind { Absolute, Relative, Button, Wheel, HWheel, Key, ReleaseAll, Text };
  Kind kind{Kind::Absolute};
  float u{0.0f};
  float v{0.0f};
  std::uint32_t display_id{0};
  std::int32_t dx{0};
  std::int32_t dy{0};
  MouseButton button{MouseButton::None};
  bool down{false};
  std::int16_t wheel{0};
  ScanCode scan{0};
  bool key_down{false};
  bool ctrl{false};
  bool shift{false};
  bool alt{false};
  bool meta{false};
  std::string text;
};

class FakeInputBackend final : public InputBackend {
 public:
  Status MouseAbsolute(NormPoint point, std::uint32_t display_id) override {
    Call call;
    call.kind = Call::Kind::Absolute;
    call.u = point.u;
    call.v = point.v;
    call.display_id = display_id;
    calls.push_back(call);
    if (display_id == missing_display_id) {
      return Status::NotFound;  // 模拟「本机没有这块屏」
    }
    return fail_absolute;
  }

  Status MouseRelative(RelDelta delta) override {
    Call call;
    call.kind = Call::Kind::Relative;
    call.dx = delta.dx;
    call.dy = delta.dy;
    calls.push_back(call);
    return Status::Ok;
  }

  Status MouseButton(ProtocolMouseButton button, bool down) override {
    Call call;
    call.kind = Call::Kind::Button;
    call.button = button;
    call.down = down;
    calls.push_back(call);
    return Status::Ok;
  }

  Status MouseWheel(std::int16_t delta) override {
    Call call;
    call.kind = Call::Kind::Wheel;
    call.wheel = delta;
    calls.push_back(call);
    return Status::Ok;
  }

  Status MouseWheelX(std::int16_t delta) override {
    Call call;
    call.kind = Call::Kind::HWheel;
    call.wheel = delta;
    calls.push_back(call);
    return Status::Ok;
  }

  Status Key(ScanCode code, bool down, Modifiers modifiers) override {
    Call call;
    call.kind = Call::Kind::Key;
    call.scan = code;
    call.key_down = down;
    call.ctrl = modifiers.ctrl;
    call.shift = modifiers.shift;
    call.alt = modifiers.alt;
    call.meta = modifiers.meta;
    calls.push_back(call);
    return fail_key;
  }

  Status ReleaseAll() override {
    Call call;
    call.kind = Call::Kind::ReleaseAll;
    calls.push_back(call);
    return fail_release_all;
  }

  // 文本注入：默认成功。fail_text 用于验证 NotSupported 计入 text_rejected。
  Status Text(std::string_view utf8) override {
    Call call;
    call.kind = Call::Kind::Text;
    call.text = std::string(utf8);
    calls.push_back(call);
    return fail_text;
  }

  // 「这条键在这台机器的布局下产不产字符」。夹具默认 true（普通键盘上的普通键），
  // 需要模拟死键 / 输入法组合 / 无字符键时置 false —— 那是文本那一份唯一能落地的情形。
  bool KeyProducesCharacter(ScanCode code, Modifiers modifiers) override {
    last_character_query_code = code;
    last_character_query_modifiers = modifiers;
    ++character_queries;
    return key_produces_character;
  }

  bool key_produces_character{true};
  ScanCode last_character_query_code{0};
  Modifiers last_character_query_modifiers{};
  std::uint64_t character_queries{0};

  std::vector<Call> calls;
  // 注入失败用；默认 Ok。
  Status fail_absolute{Status::Ok};
  Status fail_release_all{Status::Ok};
  // 看门狗用例：模拟 keyup 注入被系统临时拒绝（UIPI / 桌面切换），看是否会留到下一拍再试。
  Status fail_key{Status::Ok};
  Status fail_text{Status::Ok};
  // 该 display_id 返回 NotFound（模拟对端报了本机不存在的屏）；默认值不会命中任何 id。
  std::uint32_t missing_display_id{0xFFFFFFFFu};
};

Input MakeMove(std::uint32_t seq, std::int32_t x, std::int32_t y) {
  // 夹具必须按**线上字段**构造：x_norm/y_norm 是唯一写入坐标（0..10000），
  // x/y 是 DEPRECATED 的物理像素字段。夹具以前写 x/y，与实现一起错在同一个假设上，
  // 于是单测全绿而真机注入全落到 (0,0)。
  Input in;
  in.kind = InputKind::MouseMove;
  in.seq = seq;
  in.x_norm = static_cast<std::uint16_t>(x);
  in.y_norm = static_cast<std::uint16_t>(y);
  return in;
}

Input MakeRelativeMove(std::uint32_t seq, std::int32_t dx, std::int32_t dy) {
  Input in;
  in.kind = InputKind::MouseMove;
  in.seq = seq;
  in.dx = dx;
  in.dy = dy;
  return in;
}

Input MakeKey(std::uint32_t seq, ScanCode code, bool down, std::uint16_t modifiers = 0) {
  Input in;
  in.kind = InputKind::Key;
  in.seq = seq;
  in.scan_code = code;
  in.down = down;
  in.modifiers = modifiers;
  return in;
}

Input MakeButton(std::uint32_t seq, MouseButton button, bool down) {
  Input in;
  in.kind = InputKind::MouseButton;
  in.seq = seq;
  in.button = button;
  in.down = down;
  return in;
}

Input MakeWheel(std::uint32_t seq, std::int16_t delta) {
  Input in;
  in.kind = InputKind::MouseWheel;
  in.seq = seq;
  in.wheel = delta;
  return in;
}

Input MakeHWheel(std::uint32_t seq, std::int16_t delta) {
  Input in;
  in.kind = InputKind::MouseWheel;
  in.seq = seq;
  in.hwheel = delta;
  return in;
}

Input MakeReleaseAll(std::uint32_t seq) {
  Input in;
  in.kind = InputKind::ReleaseAll;
  in.seq = seq;
  return in;
}

}  // namespace

// contracts.md §4 的三个逐字样例必须原样到达后端。
TEST(input_pipeline_contract_scancodes) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);   // A
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x014B, true)), Status::Ok);   // 左方向键 E0 0x4B
  CHECK_EQ(pipeline.Apply(MakeKey(3, 0x011C, true)), Status::Ok);   // 小键盘回车 E0 0x1C

  CHECK_EQ(backend.calls.size(), std::size_t{3});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Key);
  CHECK_EQ(backend.calls[0].scan, static_cast<ScanCode>(0x001E));
  CHECK_EQ(backend.calls[1].scan, static_cast<ScanCode>(0x014B));
  CHECK_EQ(backend.calls[2].scan, static_cast<ScanCode>(0x011C));
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{3});
  CHECK_EQ(pipeline.stats().rejected, std::uint64_t{0});
}

// 「扩展位放高字节」是 docs/contracts.md §4 明确禁止的写法，必须拒收。
TEST(input_pipeline_rejects_high_byte_extended) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x1E00, true)), Status::InvalidArgument);  // A 的错位写法
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0xE04B, true)), Status::InvalidArgument);  // 把 E0 前缀当高字节
  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.stats().rejected, std::uint64_t{2});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{0});
}

// seq 回退/重复必须丢弃；回退到「窗口内但未见过」的 seq 也按回退处理（TCP 有序流）。
TEST(input_pipeline_drops_stale_sequences) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  for (std::uint32_t seq = 100; seq < 110; ++seq) {
    CHECK_EQ(pipeline.Apply(MakeKey(seq, 0x001E, true)), Status::Ok);
  }
  CHECK_EQ(backend.calls.size(), std::size_t{10});

  // 回退 3 个：109 / 108 / 107 都是已见 seq（重复）。
  CHECK_EQ(pipeline.Apply(MakeKey(109, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(108, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(107, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.stats().dropped_stale, std::uint64_t{3});
  CHECK_EQ(backend.calls.size(), std::size_t{10});

  // 未见过但小于 max 的 seq 同样不允许插队。
  CHECK_EQ(pipeline.Apply(MakeKey(50, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.stats().dropped_stale, std::uint64_t{4});
  CHECK_EQ(backend.calls.size(), std::size_t{10});
}

// 同一 tick 的 3 条 MouseMove 只下发最后一条：merged_moves = 2，applied = 1。
TEST(input_pipeline_merges_moves_within_tick) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 1000, 2000)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeMove(2, 3000, 4000)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeMove(3, 10000, 5000)), Status::Ok);
  CHECK_EQ(pipeline.stats().merged_moves, std::uint64_t{2});
  CHECK_EQ(backend.calls.size(), std::size_t{0});  // 尚未 Flush

  pipeline.Flush();
  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_NEAR(backend.calls[0].u, 1.0, 1e-6);
  CHECK_NEAR(backend.calls[0].v, 0.5, 1e-6);
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{1});

  // 时钟推进 = 新周期：上一条先落地，新的单独下发。
  clock.AdvanceUs(1000);
  CHECK_EQ(pipeline.Apply(MakeMove(4, 0, 10000)), Status::Ok);
  pipeline.Flush();
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(pipeline.stats().merged_moves, std::uint64_t{2});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{2});
}

// 拖动的主路径：**每拍一条**的绝对定位帧一条都不能少（NYCD-200）。
//
// 与"同一拍合并"是同一枚硬币的两面：合并只在同一时钟读数内发生，而生产侧每条消息处理完
// 都 Flush 一次，所以 60Hz 的拖动必须是 60 次下发、坐标逐拍推进。真机报「指针不跟随」时，
// 这条用例是判"断在接收侧"还是"断在别处"的唯一分界 —— 它红就意味着阈值去重吃掉了位移。
TEST(input_pipeline_delivers_every_move_across_ticks) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  constexpr std::uint32_t kMoves = 20;
  for (std::uint32_t i = 0; i < kMoves; ++i) {
    clock.AdvanceMs(16);  // 约 60Hz：每一拍都是新的时钟读数
    CHECK_EQ(pipeline.Apply(MakeMove(i + 1, 1000 + static_cast<std::int32_t>(i) * 300,
                                     2000 + static_cast<std::int32_t>(i) * 200)),
             Status::Ok);
    CHECK_EQ(pipeline.Flush(), Status::Ok);
  }

  CHECK_EQ(backend.calls.size(), static_cast<std::size_t>(kMoves));
  CHECK_EQ(pipeline.stats().applied, static_cast<std::uint64_t>(kMoves));
  CHECK_EQ(pipeline.stats().merged_moves, std::uint64_t{0});
  // 归一化换算逐条对齐：wire 的 0..10000 线性映射到 [0,1]，不是"取整成同一格"。
  for (std::uint32_t i = 0; i < kMoves; ++i) {
    CHECK_EQ(backend.calls[i].kind, Call::Kind::Absolute);
    CHECK_NEAR(backend.calls[i].u, (1000.0 + static_cast<double>(i) * 300.0) / 10000.0, 1e-6);
    CHECK_NEAR(backend.calls[i].v, (2000.0 + static_cast<double>(i) * 200.0) / 10000.0, 1e-6);
  }
}

// 指针时刻只在**真的落地**时前进（NYCD-200）：被后端拒掉的移动没有改变屏幕像素，
// 拿它去逼一帧只会白编一张一模一样的图。
TEST(input_pipeline_pointer_clock_advances_only_on_delivery) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);
  CHECK_EQ(pipeline.last_pointer_move_us(), std::uint64_t{0});

  clock.AdvanceMs(5);
  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::Ok);
  CHECK_EQ(pipeline.last_pointer_move_us(), clock.NowUs());

  const std::uint64_t delivered = pipeline.last_pointer_move_us();
  clock.AdvanceMs(16);
  backend.fail_absolute = Status::IoError;   // UIPI / 桌面切换之类：注入没成功
  // 移动是**挂起**下发的：Apply 只入 pending，失败在 Flush 那一刻才发生。
  CHECK_EQ(pipeline.Apply(MakeMove(2, 6000, 6000)), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::IoError);
  CHECK_EQ(pipeline.last_pointer_move_us(), delivered);   // 没落地就不许前进
}

// 相对位移同样走合并，但方向字段不能被丢掉。
TEST(input_pipeline_merges_relative_moves) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeRelativeMove(1, 3, 4)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeRelativeMove(2, -7, 9)), Status::Ok);
  pipeline.Flush();

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Relative);
  CHECK_EQ(backend.calls[0].dx, std::int32_t{-7});
  CHECK_EQ(backend.calls[0].dy, std::int32_t{9});
  CHECK_EQ(pipeline.stats().merged_moves, std::uint64_t{1});
}

// 宿主日志的 input_stats 按类型拆分（NYCD-488）：只有 applied 一个总数时，
// 「光标不动」分不清是没收到 move 还是 move 注进去了却没落地。
TEST(input_pipeline_stats_break_down_applied_by_kind) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);
  pipeline.Flush();
  CHECK_EQ(pipeline.Apply(MakeRelativeMove(2, 3, -4)), Status::Ok);
  pipeline.Flush();
  CHECK_EQ(pipeline.Apply(MakeButton(3, MouseButton::Left, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeButton(4, MouseButton::Left, false)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeWheel(5, -120)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(6, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(7, 0x001E, false)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(8)), Status::Ok);

  const nycdesk::input::InputStats& stats = pipeline.stats();
  CHECK_EQ(stats.abs_moves, std::uint64_t{1});
  CHECK_EQ(stats.rel_moves, std::uint64_t{1});
  CHECK_EQ(stats.buttons, std::uint64_t{2});
  CHECK_EQ(stats.wheels, std::uint64_t{1});
  CHECK_EQ(stats.keys, std::uint64_t{2});
  CHECK_EQ(stats.release_all_count, std::uint64_t{1});
  CHECK_EQ(stats.applied, std::uint64_t{8});

  // 注入失败的移动不进拆分计数（否则「发过」会被读成「落地过」）。
  backend.fail_absolute = Status::IoError;
  CHECK_EQ(pipeline.Apply(MakeMove(9, 1000, 1000)), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::IoError);
  CHECK_EQ(pipeline.stats().abs_moves, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().delivery_errors, std::uint64_t{1});
}

// Button 绝不合并：连点 3 次必须 3 个事件且顺序不变（down/up/down）。
TEST(input_pipeline_buttons_never_merge) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeButton(1, MouseButton::Left, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeButton(2, MouseButton::Left, false)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeButton(3, MouseButton::Left, true)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{3});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Button);
  CHECK(backend.calls[0].down);
  CHECK(!backend.calls[1].down);
  CHECK(backend.calls[2].down);
  CHECK_EQ(pipeline.stats().merged_moves, std::uint64_t{0});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{3});
}

// 挂起的移动遇到 Button 必须先落地，否则点击会发生在旧光标位置。
TEST(input_pipeline_flushes_move_before_button) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeButton(2, MouseButton::Right, true)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_EQ(backend.calls[1].kind, Call::Kind::Button);
}

// 移动下发失败必须显式返回错误，不能静默；随后的点击也不能发出去（R-13）。
TEST(input_pipeline_move_failure_blocks_following_click) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);
  backend.fail_absolute = Status::IoError;

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);  // 只入 pending
  CHECK_EQ(pipeline.Apply(MakeButton(2, MouseButton::Left, true)), Status::IoError);

  CHECK_EQ(backend.calls.size(), std::size_t{1});  // 只尝试了移动，没有点击
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_EQ(pipeline.stats().delivery_errors, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{0});
}

// Flush 不再吞错：失败一次返回一次错误，且 pending 不会重复下发。
TEST(input_pipeline_flush_reports_move_failure) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);
  backend.fail_absolute = Status::IoError;

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::IoError);
  CHECK_EQ(pipeline.Flush(), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(pipeline.stats().delivery_errors, std::uint64_t{1});
}

// ReleaseAll 是安全动作：即使挂起移动失败也必须释放。
TEST(input_pipeline_release_all_survives_move_failure) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);
  backend.fail_absolute = Status::IoError;

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(2)), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_EQ(backend.calls[1].kind, Call::Kind::ReleaseAll);
  CHECK_EQ(pipeline.stats().release_all_count, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().delivery_errors, std::uint64_t{1});
}

// 未知 kind 不能猜语义：拒收 + rejected++。
TEST(input_pipeline_rejects_unknown_kind) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  Input unknown;
  unknown.kind = static_cast<InputKind>(0x7F);
  unknown.seq = 1;
  CHECK_EQ(pipeline.Apply(unknown), Status::InvalidArgument);
  CHECK_EQ(pipeline.stats().rejected, std::uint64_t{1});
  CHECK_EQ(backend.calls.size(), std::size_t{0});
}

// MouseButton::None 没有可注入的键：拒收。
TEST(input_pipeline_rejects_none_button) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeButton(1, MouseButton::None, true)), Status::InvalidArgument);
  CHECK_EQ(pipeline.stats().rejected, std::uint64_t{1});
  CHECK_EQ(backend.calls.size(), std::size_t{0});
}

// modifiers 位定义：bit0 Ctrl / bit1 Alt / bit2 Shift / bit3 Meta。
TEST(input_pipeline_decodes_modifier_bits) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true, 0x0005)), Status::Ok);  // Ctrl + Shift
  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK(backend.calls[0].ctrl);
  CHECK(backend.calls[0].shift);
  CHECK(!backend.calls[0].alt);
  CHECK(!backend.calls[0].meta);
}

// 收到的 ReleaseAll 消息：先落地挂起的移动，再释放，计数 release_all_count。
TEST(input_pipeline_handles_release_all_message) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 1000, 1000)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(2)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_EQ(backend.calls[1].kind, Call::Kind::ReleaseAll);
  CHECK_EQ(pipeline.stats().release_all_count, std::uint64_t{1});
}

// 本地 ReleaseAll(SessionClosed) 会丢弃挂起移动并重置 seq 窗口（新会话可从 0 开始）。
TEST(input_pipeline_release_all_resets_sequence_window) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 1000, 1000)), Status::Ok);
  CHECK_EQ(pipeline.ReleaseAll(ReleaseReason::SessionClosed), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::ReleaseAll);
  CHECK_EQ(pipeline.stats().release_all_count, std::uint64_t{1});

  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[1].scan, static_cast<ScanCode>(0x001E));
}

// FocusLost 只释放，不重置 seq（同一条流还会继续）。
TEST(input_pipeline_focus_lost_keeps_sequence_window) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(7, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.ReleaseAll(ReleaseReason::FocusLost), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(3, 0x001E, true)), Status::Ok);  // 回退：丢弃

  CHECK_EQ(pipeline.stats().dropped_stale, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().release_all_count, std::uint64_t{1});
}

// Wheel 不参与合并，原样透传。
TEST(input_pipeline_wheel_passthrough) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeWheel(1, -120)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeWheel(2, 120)), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].wheel, std::int16_t{-120});
  CHECK_EQ(backend.calls[1].wheel, std::int16_t{120});
}

// schema_rev 11：横向滚轮走同一条 MouseWheel kind，靠 hwheel 字段分轴。
// 这条用例钉死三件事：值原样到达、**不**混进纵向路径、取 120 的倍数口径不变。
TEST(input_pipeline_hwheel_passthrough) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeHWheel(1, 120)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeHWheel(2, -240)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{2});
  // 横向帧绝不能落进 MouseWheel（否则远端会把横向手势当纵向滚动，方向还反着）。
  CHECK_EQ(backend.calls[0].kind, Call::Kind::HWheel);
  CHECK_EQ(backend.calls[0].wheel, std::int16_t{120});
  CHECK_EQ(backend.calls[1].kind, Call::Kind::HWheel);
  CHECK_EQ(backend.calls[1].wheel, std::int16_t{-240});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{2});
}

// 一帧只表达一个轴：两轴同时非零是非法帧，必须拒收而不是猜哪个优先。
TEST(input_pipeline_rejects_two_wheel_axes) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  Input both;
  both.kind = InputKind::MouseWheel;
  both.seq = 1;
  both.wheel = 120;
  both.hwheel = 120;
  CHECK_EQ(pipeline.Apply(both), Status::InvalidArgument);
  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.stats().rejected, std::uint64_t{1});
}

// 老客户端不发 hwheel：解出来恒为 0，必须继续走纵向那条路（rev 10 行为逐字节不变）。
TEST(input_pipeline_wheel_with_zero_hwheel_stays_vertical) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  Input in;
  in.kind = InputKind::MouseWheel;
  in.seq = 1;
  in.wheel = -120;
  in.hwheel = 0;
  CHECK_EQ(pipeline.Apply(in), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Wheel);
  CHECK_EQ(backend.calls[0].wheel, std::int16_t{-120});
}

// ---------------------------------------------------------------------------
// session.text 文本注入（schema_rev=4 新增通道）
// ---------------------------------------------------------------------------

// 正常文本原样透传给后端，并计入 text_applied。
TEST(input_pipeline_text_passthrough) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  nycdesk::protocol::Text text;
  text.text = "你好Abc";  // UTF-8 多字节必须原样传递，不能截断/转码
  text.seq = 1;
  CHECK_EQ(pipeline.ApplyText(text), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Text);
  CHECK_EQ(backend.calls[0].text, std::string("你好Abc"));
  CHECK_EQ(pipeline.stats().text_applied, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{0});
}

// 空文本是合法但无意义的包：不计 rejected，也不调用后端。
// 理由：行为不当的客户端不断发空包会把统计刷成「大量拒绝」，掩盖真实故障。
TEST(input_pipeline_empty_text_is_ignored) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  nycdesk::protocol::Text text;
  text.text = "";
  text.seq = 1;
  CHECK_EQ(pipeline.ApplyText(text), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.stats().text_applied, std::uint64_t{0});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{0});
}

// 后端不支持文本（如未适配平台返回 NotSupported）时必须计入 text_rejected，
// 让上层能把「文本没打出去」如实暴露，而不是静默成功。
TEST(input_pipeline_text_not_supported_counts_rejected) {
  FakeInputBackend backend;
  backend.fail_text = Status::NotSupported;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  nycdesk::protocol::Text text;
  text.text = "x";
  text.seq = 1;
  CHECK_EQ(pipeline.ApplyText(text), Status::NotSupported);

  CHECK_EQ(pipeline.stats().text_applied, std::uint64_t{0});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{1});
}

// 文本注入前必须先把挂起的移动落地：否则文本会打进旧焦点窗口。
TEST(input_pipeline_text_flushes_pending_move) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeMove(1, 5000, 5000)), Status::Ok);  // 变成挂起
  nycdesk::protocol::Text text;
  text.text = "A";
  text.seq = 1;
  CHECK_EQ(pipeline.ApplyText(text), Status::Ok);

  // 顺序必须是「先移动、后文本」。
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Absolute);
  CHECK_EQ(backend.calls[1].kind, Call::Kind::Text);
}

// 文本的 seq 空间与输入独立：文本不应推进输入的序号窗口。
// 若共用窗口，文本会把 input 的 seq 推高，导致后续输入被判 stale 丢弃。
TEST(input_pipeline_text_seq_does_not_affect_input_window) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);

  nycdesk::protocol::Text text;
  text.text = "zzz";
  text.seq = 9999;  // 远超 input 的 seq
  CHECK_EQ(pipeline.ApplyText(text), Status::Ok);

  // 紧接着的 input seq=2 仍应被接受（若被文本的 9999 污染，这里会判 stale）。
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false)), Status::Ok);
  CHECK_EQ(pipeline.stats().dropped_stale, std::uint64_t{0});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{2});
}


// ---- replace_len：回改与纯删除（schema [session.text] 的硬语义）----
//
// 这一组盯的是一个真实故障形态：主控端把本地删掉的字符用 replace_len 表达，宿主如果
// 忽略它，远端就会**留着用户已经删掉的字符**（典型是输入法回改后残留的一个字母 a）。
// 表现是「远端凭空多出一个字符」，而两端日志都干净——所以只能在这里钉死。

namespace {

nycdesk::protocol::Text MakeText(std::uint32_t seq, std::string body, std::uint32_t replace_len,
                                 std::uint16_t covered_key = 0) {
  nycdesk::protocol::Text text;
  text.seq = seq;
  text.text = std::move(body);
  text.replace_len = replace_len;
  text.covered_key = covered_key;
  return text;
}

constexpr ScanCode kExpectedBackspace = 0x000E;

// 只数「退格 down/up 对」的条数，并把它们的扫描码统一校验一遍。
std::size_t BackspacePresses(const std::vector<Call>& calls) {
  std::size_t presses = 0;
  for (const Call& call : calls) {
    if (call.kind != Call::Kind::Key) {
      continue;
    }
    if (call.scan != kExpectedBackspace) {
      return 0xFFFFu;  // 出现别的键就是实现错了，让断言直接失败得显眼
    }
    if (call.key_down) {
      ++presses;
    }
  }
  return presses;
}

}  // namespace

// 纯删除：text 为空 + replace_len>0 时必须真的退格。
// 这正是「本地删了一个字符、远端还留着」的那条路：REG 的起点。
TEST(input_pipeline_text_pure_delete_is_not_a_noop) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(2, "", 1)), Status::Ok);  // 删掉刚注入的那个 a

  CHECK_EQ(backend.calls.size(), std::size_t{3});  // Text("a") + 退格 down/up
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Text);
  CHECK_EQ(backend.calls[1].kind, Call::Kind::Key);
  CHECK_EQ(backend.calls[1].scan, kExpectedBackspace);
  CHECK_EQ(backend.calls[1].key_down, true);
  CHECK_EQ(backend.calls[2].kind, Call::Kind::Key);
  CHECK_EQ(backend.calls[2].scan, kExpectedBackspace);
  CHECK_EQ(backend.calls[2].key_down, false);
  CHECK_EQ(pipeline.stats().text_applied, std::uint64_t{2});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{0});
  CHECK_EQ(pipeline.text_units_deleted(), std::uint64_t{1});
}

// 回改：先退格再注入，顺序不能反（反了远端会出现「你拟」）。
TEST(input_pipeline_text_replace_len_deletes_before_insert) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "你", 0)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(2, "拟", 1)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{4});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Text);
  CHECK_EQ(backend.calls[0].text, std::string("你"));
  CHECK_EQ(backend.calls[1].scan, kExpectedBackspace);
  CHECK_EQ(backend.calls[1].key_down, true);
  CHECK_EQ(backend.calls[2].key_down, false);
  CHECK_EQ(backend.calls[3].kind, Call::Kind::Text);
  CHECK_EQ(backend.calls[3].text, std::string("拟"));
}

// 代理对（emoji / 扩展区汉字）：UTF-16 占两个码元，但退格删的是**一个字符**。
// 若按码元数按退格，replace_len=2 会删掉两个字符 —— 多删一个，正是「远端少一个字」的成因。
TEST(input_pipeline_text_replace_len_counts_codepoints_not_units) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "\xF0\x9F\x98\x80", 0)), Status::Ok);  // 😀 = 2 个码元
  CHECK_EQ(pipeline.ApplyText(MakeText(2, "", 2)), Status::Ok);

  CHECK_EQ(BackspacePresses(backend.calls), std::size_t{1});
  CHECK_EQ(pipeline.text_units_deleted(), std::uint64_t{2});
}

// 没有可回改的文本时不许猜：宁可不删，也不往远端按一个会删掉用户正文的退格。
TEST(input_pipeline_text_replace_len_without_injected_text_clamps) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "", 3)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{0});
  CHECK_EQ(pipeline.text_units_deleted(), std::uint64_t{0});
}

// 被后端拒掉的文本不许记账：否则下一次 replace_len 会去删一段根本没进远端的文本。
TEST(input_pipeline_text_rejected_does_not_extend_tail) {
  FakeInputBackend backend;
  backend.fail_text = Status::NotSupported;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0)), Status::NotSupported);
  backend.fail_text = Status::Ok;
  backend.calls.clear();

  CHECK_EQ(pipeline.ApplyText(MakeText(2, "", 1)), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{1});
}

// 会话结束（ReleaseAll）必须清掉文本尾巴：跨会话残留会让第一条 replace_len 删错东西。
TEST(input_pipeline_release_all_resets_text_tail) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(1)), Status::Ok);
  backend.calls.clear();

  CHECK_EQ(pipeline.ApplyText(MakeText(2, "", 1)), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{0});
  CHECK_EQ(pipeline.text_units_deleted(), std::uint64_t{0});
}

// 退格中途失败必须如实上报（上层据此计 text_rejected），不许当成删成功。
TEST(input_pipeline_text_delete_failure_is_reported) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "ab", 0)), Status::Ok);
  backend.fail_key = Status::IoError;
  CHECK_EQ(pipeline.ApplyText(MakeText(2, "", 1)), Status::IoError);
  CHECK_EQ(pipeline.stats().text_rejected, std::uint64_t{1});
  CHECK_EQ(pipeline.text_units_deleted(), std::uint64_t{0});
}

// ---- covered_key：同一物理键不许在两条通道上各送一遍（schema_rev 18）----
//
// Windows 上一次物理按键产生 WM_KEYDOWN（→ 扫描码）与 WM_CHAR（→ 文本通道的字符）。
// 两条都到，远端就是「aa」。去重凭据判定放在被控端：只有它知道那条 Key 帧到底注入成功没有。

TEST(input_pipeline_text_covered_key_drops_key_echo) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);   // A down
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false)), Status::Ok);  // A up
  clock.AdvanceMs(12);                                              // 上屏文本紧跟着到
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  // 只有两条按键，没有第二条 Text：字符已经在远端出现过了。
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{1});
  CHECK_EQ(pipeline.stats().text_applied, std::uint64_t{0});
}

// 没有对应的按键帧（那条 Key 丢了，或者这个字符根本不是按键产生的）：文本必须照打。
// 少一个字比多一个字符更糟 —— 宁可重复也不要静默吞掉用户输入。
TEST(input_pipeline_text_covered_key_without_key_still_injects) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Text);
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{0});
}

// 键注入过、但平台说它此刻**不产字符**（死键在等第二个键 / 前台挂着输入法 / 无字符键）：
// 这时字符只在文本那一份里，丢掉它就是吞用户真打的字。判据必须是这个事实，
// 不能退回「SendInput 收下了」——那正是死键与 IME 组合态下唯一出错的地方。
TEST(input_pipeline_text_covered_key_kept_when_key_produces_no_character) {
  FakeInputBackend backend;
  backend.key_produces_character = false;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);   // A down 注入成功
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false)), Status::Ok);  // A up 注入成功
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  // 文本必须真的注入：这条键没有产出字符。
  CHECK_EQ(backend.calls.size(), std::size_t{3});
  CHECK_EQ(backend.calls.back().kind, Call::Kind::Text);
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{0});
  CHECK_EQ(pipeline.text_kept_no_character(), std::uint64_t{1});
}

// 判「产不产字符」必须按**那条键注入时的修饰状态**翻译：Ctrl/AltGr 会改变结果，
// 事后拿空修饰键去猜就会猜错（猜错的方向取决于键，两个方向都不可接受）。
TEST(input_pipeline_text_covered_key_asks_with_injected_modifiers) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true, kInputModifierShift)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false, kInputModifierShift)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "A", 0, 0x001E)), Status::Ok);

  CHECK(backend.character_queries >= 1u);
  CHECK_EQ(backend.last_character_query_code, static_cast<ScanCode>(0x001E));
  CHECK(backend.last_character_query_modifiers.shift);
  CHECK(!backend.last_character_query_modifiers.ctrl);
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{1});
}

// 没有凭据的文本（不是按键产生的）不该去问平台「这条键产不产字符」：那是一次无意义的
// 系统调用，而且答案会被误当成凭据。
TEST(input_pipeline_text_without_covered_key_never_queries_character) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0)), Status::Ok);

  CHECK_EQ(backend.character_queries, std::uint64_t{0});
  CHECK_EQ(backend.calls.size(), std::size_t{1});
}

// 晚到的副本仍然是副本：Key 帧与上屏文本之间没有时间上界（发送队列背压、一次重连、
// 宿主侧一次 UIPI 重试都能把它推到几百毫秒之后）。上一版用 250ms 窗口判，窗口一过副本
// 照打 —— 远端就多一个字符，而两端日志全绿。判据必须只问「这条键注入过没有」。
TEST(input_pipeline_text_covered_key_survives_long_delay) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, false)), Status::Ok);
  clock.AdvanceMs(4000);  // 远超过任何「窗口」：事实不随时间过期
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].kind, Call::Kind::Key);
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{1});
}

// 中间夹了别的按键时凭据仍然对得上：只记「最近一条」的实现会把这里判成「不是副本」
// （最近一条是 B），于是 A 的上屏副本照打，远端出现第二个 a。
TEST(input_pipeline_text_covered_key_after_other_key) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);   // A down
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false)), Status::Ok);  // A up
  CHECK_EQ(pipeline.Apply(MakeKey(3, 0x0030, true)), Status::Ok);   // B down
  CHECK_EQ(pipeline.Apply(MakeKey(4, 0x0030, false)), Status::Ok);  // B up
  clock.AdvanceMs(40);
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{4});  // 两条键，没有多余的上屏
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{1});
}

// 长按（系统自动重复的 down 连着来）+ 副本晚到：一条键只产生一个字符，副本必须丢。
TEST(input_pipeline_text_covered_key_long_press_repeat) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(300);
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, true)), Status::Ok);  // 自动重复
  clock.AdvanceMs(300);
  CHECK_EQ(pipeline.Apply(MakeKey(3, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(300);
  CHECK_EQ(pipeline.Apply(MakeKey(4, 0x001E, false)), Status::Ok);
  clock.AdvanceMs(120);
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{4});
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{1});
}

// 快速连打（同一字符 50ms 内两次）：两个字符都应该出现在远端，两条副本都该丢。
// 「宁可多一个字符也不吞用户的字」在这里表现为：丢的是**文本副本**，不是按键。
TEST(input_pipeline_text_covered_key_fifty_ms_repeat) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(2, 0x001E, false)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);
  clock.AdvanceMs(50);
  CHECK_EQ(pipeline.Apply(MakeKey(3, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeKey(4, 0x001E, false)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(2, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{4});  // 两次按键，都没有被吞
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{2});
}

// 凭据对不上（上屏说的是 A，最近按下的却是 B）时不判重：宁可多一个字符也不要错杀。
TEST(input_pipeline_text_covered_key_must_match_last_key) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x0030, false)), Status::Ok);  // B
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[1].kind, Call::Kind::Text);
}

// ReleaseAll 之后凭据作废：下一个会话的第一条文本不该跟上一个会话的按键扯上关系。
TEST(input_pipeline_text_covered_key_cleared_by_release_all) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, false)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(2)), Status::Ok);
  CHECK_EQ(pipeline.ApplyText(MakeText(1, "a", 0, 0x001E)), Status::Ok);

  CHECK_EQ(backend.calls.back().kind, Call::Kind::Text);
  CHECK_EQ(pipeline.text_dedup_dropped(), std::uint64_t{0});
}
// ---- input_stats 推送节奏（Q1 诊断通道，host_runner 用）----
//
// 这些用例替代「跑一遍 host + client 数推送条数」的端到端验证：节奏是纯函数，
// 在假时钟上断言次数比在 socket 上数行可靠得多（端到端留一条冒烟兜底）。

TEST(input_pipeline_stats_throttle_burst_is_bounded) {
  nycdesk::input::InputStatsThrottle throttle;
  nycdesk::input::InputStats counters{};

  // 100 条输入、无 rejected、同一毫秒内到达：只有「每 20 条」这一条路径会触发。
  // 时间不动是刻意的——Android 拖动就是这么打的，节流不能靠「1s 到了」蒙混过去。
  int pushes = 0;
  for (int index = 0; index < 100; ++index) {
    counters.applied = static_cast<std::uint64_t>(index) + 1u;
    if (throttle.ShouldPushNow(counters, 5000)) {
      ++pushes;
      throttle.MarkPushed(counters, 5000);
    }
  }
  // 100 条 → 5 次（每 20 条一次）：上限就是任务要求的 ≤5，且不是「一次都不推」。
  CHECK_EQ(pushes, 5);

  // 会话收尾时计数与上次推出的一致 → 不补（重复推只浪费带宽）。
  CHECK(!throttle.NeedsFinalPush(counters));
}

TEST(input_pipeline_stats_throttle_rejected_pushes_immediately) {
  nycdesk::input::InputStatsThrottle throttle;
  nycdesk::input::InputStats counters{};

  // 首拍只记起点（全零基线不推），这样下面的「立刻推」确实来自事件而不是首推。
  CHECK(!throttle.ShouldPushNow(counters, 1000));

  // 紧接着一条被拒：条数远没到 20、时间也没到 1s，但事件必须立刻出去。
  ++counters.applied;
  ++counters.rejected;
  CHECK(throttle.ShouldPushNow(counters, 1001));
  throttle.MarkPushed(counters, 1001);

  // delivery_errors 与 text_rejected 同属事件类（UIPI 注入失败 / 文本被拒）。
  ++counters.delivery_errors;
  CHECK(throttle.ShouldPushNow(counters, 1002));
  throttle.MarkPushed(counters, 1002);
  ++counters.text_rejected;
  CHECK(throttle.ShouldPushNow(counters, 1003));
  throttle.MarkPushed(counters, 1003);

  // 纯状态计数（applied）不该立刻触发：条数与时间都没到。
  ++counters.applied;
  CHECK(!throttle.ShouldPushNow(counters, 1004));
}

TEST(input_pipeline_stats_throttle_interval_and_final_value) {
  nycdesk::input::InputStatsThrottle throttle;
  nycdesk::input::InputStats counters{};

  CHECK(!throttle.ShouldPushNow(counters, 0));  // 首拍只记起点

  // 3 条之后时间满 1s：按「1s 先到」推一次。
  counters.applied = 3;
  CHECK(!throttle.ShouldPushNow(counters, 500));
  CHECK(throttle.ShouldPushNow(counters, 1000));
  throttle.MarkPushed(counters, 1000);

  // 会话收尾补终值：与上次推出去的不同才补。
  counters.applied = 4;
  counters.release_all_count = 1;  // 断开时的全键释放也要让主控端看见
  CHECK(throttle.NeedsFinalPush(counters));
  throttle.MarkPushed(counters, 1200);
  CHECK(!throttle.NeedsFinalPush(counters));
}

// display_id 必须原样透传到后端：被控端选第 2 块屏，注入就落在第 2 块屏。
TEST(input_pipeline_passes_display_id_to_backend) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  Input move = MakeMove(1, 5000, 5000);
  move.display_id = 2;
  CHECK_EQ(pipeline.Apply(move), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::Ok);

  CHECK_EQ(backend.calls.size(), std::size_t{1});
  CHECK_EQ(backend.calls[0].display_id, std::uint32_t{2});
  CHECK_EQ(pipeline.stats().display_fallback, std::uint64_t{0});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{1});
}

// 未知 display_id（对端报了本机不存在的屏）：回退主屏并计数，不丢事件、不崩。
TEST(input_pipeline_unknown_display_falls_back_to_primary) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);
  backend.missing_display_id = 9;

  Input move = MakeMove(1, 5000, 5000);
  move.display_id = 9;
  CHECK_EQ(pipeline.Apply(move), Status::Ok);
  CHECK_EQ(pipeline.Flush(), Status::Ok);

  // 第一次尝试（id=9）被后端拒绝，第二次落到主屏（id=0）并成功。
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[0].display_id, std::uint32_t{9});
  CHECK_EQ(backend.calls[1].display_id, std::uint32_t{0});
  CHECK_EQ(pipeline.stats().display_fallback, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().applied, std::uint64_t{1});
  CHECK_EQ(pipeline.stats().delivery_errors, std::uint64_t{0});
}

// ---- COL-86：stuck key 看门狗 ----
//
// 现场：主控端发出一条 keydown，keyup 在半路丢了（socket 抖动 / 客户端那条发送异常被
// 吃掉）。宿主这边计数正常、日志干净，而系统按自动重复速率一直出那个字符 —— 用户报的
// 「连续 aaaa…」就是这个。看门狗是最后一道防线：按下超过 kStuckKeyTimeoutUs 还没抬，
// 就地补一条 keyup。

TEST(input_pipeline_watchdog_releases_stuck_key) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);  // 'a' down
  CHECK_EQ(backend.calls.size(), std::size_t{1});

  // 超时之前不许动手：真正在打字时 down/up 之间也可能有几百毫秒。
  clock.AdvanceMs(1500);
  std::vector<nycdesk::input::StuckKeyRelease> released;
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK(released.empty());
  CHECK_EQ(backend.calls.size(), std::size_t{1});

  // 超过 2 秒：补一条 keyup，并且把「按了多久」报出来。
  clock.AdvanceMs(700);
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK_EQ(released.size(), std::size_t{1});
  CHECK_EQ(released[0].scan_code, static_cast<std::uint16_t>(0x001E));
  CHECK_EQ(released[0].held_us, static_cast<std::uint64_t>(2200000));
  CHECK_EQ(backend.calls.size(), std::size_t{2});
  CHECK_EQ(backend.calls[1].kind, Call::Kind::Key);
  CHECK_EQ(backend.calls[1].scan, static_cast<ScanCode>(0x001E));
  CHECK_EQ(backend.calls[1].key_down, false);
  // 补的 up 不带修饰键：卡住的若是 Shift，带着它抬会把修饰键再按回去。
  CHECK_EQ(backend.calls[1].shift, false);
  CHECK_EQ(pipeline.stuck_key_released(), std::uint64_t{1});

  // 释放过就出账本，下一拍不会再补一次。
  CHECK_EQ(pipeline.Tick(nullptr), Status::Ok);
  CHECK_EQ(backend.calls.size(), std::size_t{2});
}

TEST(input_pipeline_watchdog_ignores_paired_key_up) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(40);
  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, false)), Status::Ok);

  clock.AdvanceMs(5000);
  std::vector<nycdesk::input::StuckKeyRelease> released;
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK(released.empty());
  CHECK_EQ(pipeline.stuck_key_released(), std::uint64_t{0});
}

TEST(input_pipeline_watchdog_keeps_earliest_press_on_repeat) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  // 连打同一个键（用户按住不放 / 客户端连发 down）：每次都刷新起点的话，
  // 看门狗永远追不上「一直按着」这个正是要修的状态。
  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(1500);
  CHECK_EQ(pipeline.Apply(MakeKey(1, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(600);

  std::vector<nycdesk::input::StuckKeyRelease> released;
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK_EQ(released.size(), std::size_t{1});
  CHECK_EQ(released[0].held_us, static_cast<std::uint64_t>(2100000));
}

TEST(input_pipeline_watchdog_cleared_by_release_all) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);
  CHECK_EQ(pipeline.Apply(MakeReleaseAll(1)), Status::Ok);

  clock.AdvanceMs(5000);
  std::vector<nycdesk::input::StuckKeyRelease> released;
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK(released.empty());
  CHECK_EQ(pipeline.stuck_key_released(), std::uint64_t{0});
}

TEST(input_pipeline_watchdog_retries_when_backend_refuses) {
  FakeInputBackend backend;
  FakeClock clock;
  InputPipeline pipeline(backend, clock);

  CHECK_EQ(pipeline.Apply(MakeKey(0, 0x001E, true)), Status::Ok);
  clock.AdvanceMs(2500);
  backend.fail_key = Status::Busy;  // 注入被系统拒（UIPI）：留到下一拍再试
  std::vector<nycdesk::input::StuckKeyRelease> released;
  CHECK_EQ(pipeline.Tick(&released), Status::Busy);
  CHECK(released.empty());
  CHECK_EQ(pipeline.stuck_key_released(), std::uint64_t{0});

  backend.fail_key = Status::Ok;
  CHECK_EQ(pipeline.Tick(&released), Status::Ok);
  CHECK_EQ(released.size(), std::size_t{1});
  CHECK_EQ(pipeline.stuck_key_released(), std::uint64_t{1});
}
