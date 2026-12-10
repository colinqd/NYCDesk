// 光标通道发送侧（schema_rev 26，NYCD-201）：单槽 / 节流 / 形状去重 / 几何版本 / 请求重发。
//
// 纪律（CREW.md「夹具必须从生产者那一侧取值」）：坐标与形状 id 都由**生产代码**的
// CursorNormalize / CursorShapeHash 产出后再断言，夹具不另写一份映射；线上字节由
// PeerSession 真实编码，测试从假 socket 的另一端取原始字节再解码 —— 不手拼 JSON。
//
// 每条用例的「怎么让它红过」：
//   * 节流 —— 删掉 min_interval_us_ 的判断，静止的 60 次采样会发出多条；
//   * 单槽/去重 —— 把 SameState 改成恒 false，状态没变的采样也会各发一条；
//   * 形状去重 —— 去掉 shape_id != current_shape_id_，第二次同形状会再发一次位图；
//   * 几何版本 —— 让 OnGeometry 不 bump transform_version，换屏后那条 cursor 的版本号不变；
//   * 请求重发 —— 去掉 OnShapeRequest 里的重发，客户端淘汰后再要一次会永远拿不到形状。

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/cursor_channel.hpp"
#include "nycdesk/session/cursor_client.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace {

using namespace nycdesk;

using nycdesk::FakeClock;

using session::CursorChannelSender;
using session::CursorFrameGeometry;
using session::CursorNormalize;
using session::CursorShapeHash;
using session::PeerSession;
using session::PeerSessionConfig;
using test::FakeSocket;
using test::FakeSocketPair;
using transport::Channel;
using transport::ChannelConfig;
using transport::MakeConnectedChannel;
using transport::Socket;

// 一个可编程的只读光标来源：测试直接写「这一刻指针在哪、什么形状」。与生产实现一样，
// 它没有任何写入能力 —— 测试不借它移动真实指针。
class FakeCursorSource final : public media::CursorSource {
 public:
  bool ReadCursor(media::CursorSample* out) override {
    if (!has_) {
      return false;
    }
    *out = sample_;
    return true;
  }
  void Hide() {
    has_ = true;
    sample_.visible = false;
  }
  void Set(std::int32_t x, std::int32_t y, bool visible = true) {
    sample_.screen_x = x;
    sample_.screen_y = y;
    sample_.visible = visible;
    has_ = true;
  }
  void SetShape(const media::CursorShape& shape) {
    sample_.shape = shape;
    has_ = true;
  }

 private:
  media::CursorSample sample_{};
  bool has_{false};
};

media::CursorShape ArrowShape(std::uint8_t tint) {
  media::CursorShape shape;
  shape.width = 2;
  shape.height = 2;
  shape.hotspot_x = 0;
  shape.hotspot_y = 0;
  shape.color = {tint, 0, 0, 0xFF, tint, 0, 0, 0xFF, tint, 0, 0, 0xFF, tint, 0, 0, 0xFF};
  shape.op.assign(4, static_cast<std::uint8_t>(media::CursorPixelOp::kOpaque));
  return shape;
}

struct Harness {
  FakeSocketPair sockets;
  std::unique_ptr<Channel> host_channel;
  std::unique_ptr<Channel> client_channel;
};

Harness MakeHarness(FakeClock& clock) {
  Harness harness;
  FakeSocket* host_raw = harness.sockets.TakeA();
  FakeSocket* client_raw = harness.sockets.TakeB();
  const ChannelConfig config;
  harness.host_channel = MakeConnectedChannel(std::unique_ptr<Socket>(host_raw), config, clock);
  harness.client_channel = MakeConnectedChannel(std::unique_ptr<Socket>(client_raw), config, clock);
  return harness;
}

std::unique_ptr<PeerSession> MakeHostSession(Harness& harness, FakeClock& clock) {
  PeerSessionConfig config;
  config.local_role = protocol::Role::Host;
  config.auto_active = true;
  return std::make_unique<PeerSession>(*harness.host_channel, clock, config);
}

// 客户端这一侧收到的**原始行**（形状与位置混在一起，顺序就是线上顺序）。
// 先 Pump 一次：Channel::SendMessage 只入队，真正的字节在 Tick/Pump 里才写出去。
std::vector<std::string> DrainRows(Channel& client, PeerSession& sender) {
  (void)sender.Pump();
  std::vector<std::string> rows;
  std::vector<std::uint8_t> incoming;
  while (client.PollMessage(&incoming) == Status::Ok) {
    rows.emplace_back(reinterpret_cast<const char*>(incoming.data()), incoming.size());
  }
  return rows;
}

// 用**生产代码的分派判据**分类，不靠“解码成功”：cursor_shape 的 pixels 是可选的，
// 拿 DecodeCursorShape 去解一条 cursor 也会成功（得到一张空位图），测试就会自己骗自己。
std::vector<protocol::Cursor> CursorsOf(const std::vector<std::string>& rows) {
  std::vector<protocol::Cursor> out;
  for (const std::string& row : rows) {
    nycdesk::json::Value root;
    if (!nycdesk::IsOk(nycdesk::json::Parse(row, &root)) || !protocol::IsCursorJson(root)) {
      continue;
    }
    protocol::Cursor cursor{};
    if (protocol::DecodeCursor(row, &cursor)) {
      out.push_back(cursor);
    }
  }
  return out;
}

std::vector<protocol::CursorShape> ShapesOf(const std::vector<std::string>& rows) {
  std::vector<protocol::CursorShape> out;
  for (const std::string& row : rows) {
    nycdesk::json::Value root;
    if (!nycdesk::IsOk(nycdesk::json::Parse(row, &root)) ||
        !protocol::IsCursorShapeJson(root)) {
      continue;
    }
    protocol::CursorShape shape{};
    if (protocol::DecodeCursorShape(row, &shape)) {
      out.push_back(shape);
    }
  }
  return out;
}

CursorFrameGeometry Geometry(std::uint32_t display_id, std::int32_t x, std::int32_t y,
                             std::uint32_t width, std::uint32_t height, std::uint64_t pts_us) {
  CursorFrameGeometry geometry{};
  geometry.display_id = display_id;
  geometry.display_x = x;
  geometry.display_y = y;
  geometry.display_width = width;
  geometry.display_height = height;
  geometry.frame_width = width;
  geometry.frame_height = height;
  geometry.video_pts_us = pts_us;
  return geometry;
}

}  // namespace

TEST(cursor_normalize_covers_the_display_and_clamps) {
  // 1920 宽：两端与中心。
  CHECK_EQ(CursorNormalize(0, 0, 1920), static_cast<std::uint32_t>(0));
  CHECK_EQ(CursorNormalize(1920, 0, 1920), static_cast<std::uint32_t>(10000));
  CHECK_EQ(CursorNormalize(960, 0, 1920), static_cast<std::uint32_t>(5000));
  // 目标屏之外的像素必须夹进 0..10000：不夹就会把客户端按比例乘出画面外的坐标。
  CHECK_EQ(CursorNormalize(-40, 0, 1920), static_cast<std::uint32_t>(0));
  CHECK_EQ(CursorNormalize(5000, 0, 1920), static_cast<std::uint32_t>(10000));
  // 副屏在主屏左侧（负原点）：-1740 在第二块屏（宽 1000，原点 -1920）的第 180 列 → 1800。
  CHECK_EQ(CursorNormalize(-1740, -1920, 1000), static_cast<std::uint32_t>(1800));
  // 0 宽屏（还没枚举到）：永远 0，不做除零。
  CHECK_EQ(CursorNormalize(10, 0, 0), static_cast<std::uint32_t>(0));
}

TEST(cursor_shape_hash_reuses_identical_shapes_and_never_zero) {
  const media::CursorShape arrow = ArrowShape(0x10);
  const media::CursorShape same = ArrowShape(0x10);
  const media::CursorShape other = ArrowShape(0x11);
  CHECK_EQ(CursorShapeHash(arrow), CursorShapeHash(same));
  CHECK(CursorShapeHash(arrow) != CursorShapeHash(other));
  // 热点属于形状的一部分：同像素不同热点必须换 id（否则客户端会把旧热点套在新形状上）。
  media::CursorShape moved = arrow;
  moved.hotspot_x = 5;
  CHECK(CursorShapeHash(arrow) != CursorShapeHash(moved));
  // 0 是「没有形状」的保留值：任何形状都不能得到 0。
  media::CursorShape empty;
  CHECK(CursorShapeHash(empty) != 0u);
  CHECK(CursorShapeHash(arrow) != 0u);
}

TEST(cursor_sender_stays_silent_until_activated) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x20));
  source.Set(100, 100);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 1000));
  // 未协商（客户端还没声明支持）= 老客户端：一个字节都不许发。
  for (int index = 0; index < 10; ++index) {
    sender.Poll(source);
    clock.AdvanceUs(20000);
  }
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().rows_sent, static_cast<std::uint64_t>(0));
}

TEST(cursor_sender_sends_shape_first_then_rate_limited_positions) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  const media::CursorShape arrow = ArrowShape(0x20);
  source.SetShape(arrow);
  source.Set(0, 0);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 1000));
  sender.Activate();
  sender.Poll(source);
  const std::vector<std::string> first = DrainRows(*harness.client_channel, *session);
  // 第一条必须先是形状、再是位置：客户端拿 cursor 时若 shape_id 还没缓存，只能先不画。
  CHECK_EQ(first.size(), static_cast<std::size_t>(2));
  CHECK(!first.empty() && first[0].find("\"pixels\"") != std::string::npos);
  const std::vector<protocol::Cursor> cursors = CursorsOf(first);
  CHECK_EQ(cursors.size(), static_cast<std::size_t>(1));
  CHECK_EQ(cursors[0].shape_id, CursorShapeHash(arrow));
  CHECK_EQ(cursors[0].x_norm, static_cast<std::uint32_t>(0));
  CHECK_EQ(cursors[0].display_id, static_cast<std::uint32_t>(1));
  CHECK_EQ(cursors[0].transform_version, static_cast<std::uint32_t>(0));
  CHECK_EQ(cursors[0].pts_us, static_cast<std::uint64_t>(1000));
  CHECK(cursors[0].seq >= 1u);

  // 同一时刻再采 5 次（位置在动）：60 Hz 的节流窗口里一条都不许发。
  for (int index = 1; index <= 5; ++index) {
    source.Set(index * 300, index * 100);
    clock.AdvanceUs(1000);  // 1 ms：远小于 16.7 ms 的节流间隔
    sender.Poll(source);
  }
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().rows_coalesced, static_cast<std::uint64_t>(0));

  // 过了窗口：只发**最新**那一个位置（单槽只保留最新），不是补发中间那 5 个。
  clock.AdvanceUs(20000);
  sender.Poll(source);
  const std::vector<protocol::Cursor> next = CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(next.size(), static_cast<std::size_t>(1));
  CHECK_EQ(next[0].x_norm, CursorNormalize(5 * 300, 0, 1920));
  CHECK_EQ(next[0].y_norm, CursorNormalize(5 * 100, 0, 1080));
  CHECK_EQ(next[0].seq, static_cast<std::uint32_t>(cursors[0].seq + 1));

  // 没有任何变化：槽空，一个字节都不产生（"没有新位置本身不该产生流量"）。
  clock.AdvanceUs(20000);
  sender.Poll(source);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().rows_unchanged, static_cast<std::uint64_t>(1));
}

TEST(cursor_sender_does_not_resend_the_same_shape) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x30));
  source.Set(100, 100);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  CHECK_EQ(ShapesOf(DrainRows(*harness.client_channel, *session)).size(), static_cast<std::size_t>(1));

  // 换位置、同形状：只发位置。
  clock.AdvanceUs(20000);
  source.Set(400, 400);
  sender.Poll(source);
  const std::vector<std::string> rows = DrainRows(*harness.client_channel, *session);
  CHECK_EQ(rows.size(), static_cast<std::size_t>(1));
  CHECK_EQ(ShapesOf(rows).size(), static_cast<std::size_t>(0));

  // 形状变了：位图再来一次，而且**先于**位置。
  clock.AdvanceUs(20000);
  source.SetShape(ArrowShape(0x31));
  source.Set(500, 500);
  sender.Poll(source);
  const std::vector<std::string> changed = DrainRows(*harness.client_channel, *session);
  CHECK_EQ(changed.size(), static_cast<std::size_t>(2));
  CHECK(!changed.empty() && changed[0].find("\"pixels\"") != std::string::npos);
  CHECK_EQ(sender.stats().shapes_sent, static_cast<std::uint64_t>(2));
}

TEST(cursor_sender_resends_shape_on_request_and_reports_misses) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  const media::CursorShape arrow = ArrowShape(0x40);
  source.SetShape(arrow);
  source.Set(10, 10);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  DrainRows(*harness.client_channel, *session);

  protocol::CursorShapeRequest request{};
  request.shape_id = CursorShapeHash(arrow);
  sender.OnShapeRequest(request);
  const std::vector<protocol::CursorShape> resent = ShapesOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(resent.size(), static_cast<std::size_t>(1));
  CHECK_EQ(resent[0].shape_id, request.shape_id);
  CHECK_EQ(sender.stats().shape_resends, static_cast<std::uint64_t>(1));

  // 要一个从没见过的 id：如实记 miss，**不许**拿当前形状顶替（客户端按 id 缓存，
  // 塞错位图就是"光标变成另一个形状且不会自愈"）。
  request.shape_id = 0x1234ABCDu;
  sender.OnShapeRequest(request);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().shape_resend_miss, static_cast<std::uint64_t>(1));
  // shape_id = 0 是协商信号，不是"要形状"：不发任何字节。
  request.shape_id = 0;
  sender.OnShapeRequest(request);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().shape_requests, static_cast<std::uint64_t>(2));
}

TEST(cursor_sender_resends_position_when_geometry_changes) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x50));
  source.Set(960, 540);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 1000));
  sender.Activate();
  sender.Poll(source);
  const std::vector<protocol::Cursor> first = CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(first.size(), static_cast<std::size_t>(1));
  CHECK_EQ(first[0].transform_version, static_cast<std::uint32_t>(0));

  // 几何没变（只是又同步了一次同尺寸）：不许发。
  clock.AdvanceUs(20000);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 2000));
  sender.Poll(source);
  CHECK(DrainRows(*harness.client_channel, *session).empty());

  // 换屏（另一块 1280×720 的屏）：transform_version +1，且指针**没动**也要发一条 ——
  // 客户端会丢弃旧几何的坐标，不发就停在旧位置直到用户再动一下鼠标。
  clock.AdvanceUs(20000);
  sender.OnGeometry(Geometry(2, 1920, 0, 1280, 720, 3000));
  sender.Poll(source);
  const std::vector<protocol::Cursor> moved = CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(moved.size(), static_cast<std::size_t>(1));
  CHECK_EQ(moved[0].transform_version, static_cast<std::uint32_t>(1));
  CHECK_EQ(moved[0].display_id, static_cast<std::uint32_t>(2));
  // 960 在第二块屏的左外侧 → 归一后夹到 0（不是负数回绕）。
  CHECK_EQ(moved[0].x_norm, static_cast<std::uint32_t>(0));
  CHECK_EQ(moved[0].pts_us, static_cast<std::uint64_t>(3000));
}

TEST(cursor_sender_reports_an_invisible_cursor_once) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x60));
  source.Set(100, 100);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  DrainRows(*harness.client_channel, *session);

  // 指针被窗口设为不可见：必须发一条 visible=false（客户端据此不画）。
  clock.AdvanceUs(20000);
  source.Hide();
  sender.Poll(source);
  std::vector<protocol::Cursor> rows = CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(rows.size(), static_cast<std::size_t>(1));
  CHECK(!rows[0].visible);

  // 一直不可见：不再产生流量（没有新状态就不写字节）。
  clock.AdvanceUs(20000);
  sender.Poll(source);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().read_failures, static_cast<std::uint64_t>(0));

  // 读不到（平台说“这一刻没有可读指针”）：不产生假样本，也没有新状态可发。
  // 读失败与“指针被隐藏”分开记账 —— 前者可能是平台问题，处置不同。
  FakeCursorSource absent;  // 从没 Set 过 = 总是读不到
  clock.AdvanceUs(20000);
  sender.Poll(absent);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK_EQ(sender.stats().read_failures, static_cast<std::uint64_t>(1));
}

TEST(cursor_client_unbakes_on_the_first_cursor_row) {
  // 收侧的初始态是「烘焙」（没收到 START 就按最安全的假设：画面里可能已经有指针）。
  // 但**收到一条 cursor 就说明对端正在跑通道** —— 被控端只在 SetCursorBaking(false)
  // 成功之后才激活（host_runner 的 activate_cursor_channel），激活才会发 cursor。
  // 停在 baked 上不解除，本地合成光标永远不画，而日志里一切正常（2026-12-09 模拟机现场：
  // cursor_rx rows=1 applied=1 baked=1 enabled=0，屏幕上一颗指针都没有）。
  session::CursorClient client;
  const media::CursorShape arrow = ArrowShape(0x20);
  protocol::CursorShape wire{};
  wire.shape_id = CursorShapeHash(arrow);
  wire.width = static_cast<std::uint16_t>(arrow.width);
  wire.height = static_cast<std::uint16_t>(arrow.height);
  wire.pixels = arrow.color;
  client.OnShape(wire);
  client.OnFramePresented(1000);

  session::CursorClient::View view;
  CHECK(!client.Snapshot(&view, nullptr));  // 一条 cursor 都还没收到：不该画
  CHECK(client.stats().cursor_baked);
  CHECK(!client.stats().enabled);

  protocol::Cursor row{};
  row.seq = 1;
  row.visible = true;
  row.x_norm = 5000;
  row.y_norm = 5000;
  row.shape_id = wire.shape_id;
  row.pts_us = 900;
  client.OnCursor(row);

  CHECK(!client.stats().cursor_baked);
  CHECK(client.stats().enabled);
  std::vector<std::uint8_t> pixels;
  CHECK(client.Snapshot(&view, &pixels));
  CHECK(view.enabled);
  CHECK(view.visible);
  CHECK_EQ(view.x_norm, static_cast<std::uint32_t>(5000));

  // 之后又来一条过期的 START（baked=true）：下一次 cursor 必须重新解除烘焙，
  // 不能因为一条过时的 START 把本地光标永久关掉。
  client.SetCursorBaked(true);
  CHECK(!client.stats().enabled);
  protocol::Cursor next = row;
  next.seq = 2;
  next.x_norm = 6000;
  client.OnCursor(next);
  CHECK(client.stats().enabled);
}

// ---------------------------------------------------------------------------
// 运行期回退（schema_rev 27，COL-228）：3 秒空窗 / 通道关 / 空窗后恢复
// ---------------------------------------------------------------------------

// 空窗：宿主这一拍根本没跑（卡住、被挂起、链路堵死），3 秒之后必须判回退。
// 心跳（1 Hz）是这条判据的前提，所以这里同时钉住"静不等于没发"。
TEST(cursor_fallback_fires_after_three_seconds_of_silence) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x40));
  source.Set(600, 400);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  CHECK_EQ(CursorsOf(DrainRows(*harness.client_channel, *session)).size(),
           static_cast<std::size_t>(1));

  // 静止 2 秒：指针没动、状态没变，但心跳每秒一条 —— 通道是活的，不许判回退。
  for (int index = 0; index < 2; ++index) {
    clock.AdvanceUs(1000000);
    sender.Poll(source);
  }
  CHECK(!sender.NeedsFallback(clock.NowUs()).has_value());
  CHECK(sender.stats().rows_keepalive >= static_cast<std::uint64_t>(2));
  // 心跳真的上线了（不是只加了计数）：两条，位置与上次相同。
  const std::vector<protocol::Cursor> beats =
      CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(beats.size(), static_cast<std::size_t>(2));

  // 再静 3.2 秒（宿主被挂起）：恢复后的**第一拍**也不许用一条心跳把窗口刷新掉 ——
  // 否则"刚发过"会让回退永远不触发（2026-12-10 模拟机实测就是这么漏的）。
  clock.AdvanceUs(3200000);
  sender.Poll(source);
  CHECK(DrainRows(*harness.client_channel, *session).empty());
  CHECK(sender.stats().idle_gaps >= static_cast<std::uint64_t>(1));
  const std::optional<protocol::CursorFallbackReason> reason =
      sender.NeedsFallback(clock.NowUs());
  CHECK(reason.has_value());
  if (reason.has_value()) {
    CHECK(*reason == protocol::CursorFallbackReason::IdleTimeout);
  }
}

// 通道关：写不出去时"再等 3 秒"没有意义，而且 3 秒后原因会被记成 IdleTimeout ——
// 把"通道坏了"错报成"没数据"正是这一轮要消灭的那类日志。
TEST(cursor_fallback_reports_a_dead_channel_before_idle) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x41));
  source.Set(100, 100);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  CHECK_EQ(CursorsOf(DrainRows(*harness.client_channel, *session)).size(),
           static_cast<std::size_t>(1));

  // 链路关掉（对端 bye / 被拒）：位置一变就写不出去。
  harness.host_channel->Close();
  clock.AdvanceUs(20000);
  source.Set(900, 700);
  sender.Poll(source);
  CHECK(sender.stats().send_failures >= static_cast<std::uint64_t>(1));

  const std::optional<protocol::CursorFallbackReason> reason =
      sender.NeedsFallback(clock.NowUs());
  CHECK(reason.has_value());
  if (reason.has_value()) {
    CHECK(*reason == protocol::CursorFallbackReason::SendFailed);
  }
}

// 空窗之后恢复：回退不许把通道锁死 —— 重新激活后位置照常上线，第二次空窗仍能再回退。
TEST(cursor_channel_recovers_after_a_fallback) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);
  FakeCursorSource source;
  source.SetShape(ArrowShape(0x42));
  source.Set(300, 300);

  CursorChannelSender sender(*session, clock);
  sender.OnGeometry(Geometry(1, 0, 0, 1920, 1080, 0));
  sender.Activate();
  sender.Poll(source);
  (void)DrainRows(*harness.client_channel, *session);

  clock.AdvanceUs(3200000);
  CHECK(sender.NeedsFallback(clock.NowUs()).has_value());

  // 客户端重新声明支持 → Reactivate：第一条状态必须立刻上线（上次发过的位置也要重发）。
  sender.Reactivate();
  CHECK(!sender.NeedsFallback(clock.NowUs()).has_value());
  sender.Poll(source);
  const std::vector<protocol::Cursor> resumed =
      CursorsOf(DrainRows(*harness.client_channel, *session));
  CHECK_EQ(resumed.size(), static_cast<std::size_t>(1));

  // 第二次空窗：仍然能判回退（不是一次性开关）。
  clock.AdvanceUs(3200000);
  const std::optional<protocol::CursorFallbackReason> again =
      sender.NeedsFallback(clock.NowUs());
  CHECK(again.has_value());
  if (again.has_value()) {
    CHECK(*again == protocol::CursorFallbackReason::IdleTimeout);
  }
}

// 线上格式与判别：cursor_fallback 与 bye / cursor / keyframe_request 都不能互相吃错。
TEST(cursor_fallback_message_is_recognised_on_the_wire) {
  FakeClock clock;
  Harness harness = MakeHarness(clock);
  auto session = MakeHostSession(harness, clock);

  protocol::CursorFallback out{};
  out.baked = true;
  out.reason = protocol::CursorFallbackReason::BackendRejected;
  out.last_seq = 7;
  out.timestamp_us = 1234567u;
  CHECK(IsOk(session->SendCursorFallback(out)));

  const std::vector<std::string> rows = DrainRows(*harness.client_channel, *session);
  CHECK_EQ(rows.size(), static_cast<std::size_t>(1));
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(rows[0], &root)));
  CHECK(protocol::IsCursorFallbackJson(root));
  // 三条光标消息的判据必须互不吃：这条既不是 cursor 也不是 shape/请求。
  CHECK(!protocol::IsCursorJson(root));
  CHECK(!protocol::IsCursorShapeJson(root));
  CHECK(!protocol::IsCursorShapeRequestJson(root));

  protocol::CursorFallback back{};
  CHECK(protocol::DecodeCursorFallback(rows[0], &back));
  CHECK(back.baked);
  CHECK(back.reason == protocol::CursorFallbackReason::BackendRejected);
  CHECK_EQ(back.last_seq, static_cast<std::uint32_t>(7));
  CHECK_EQ(back.timestamp_us, static_cast<std::uint64_t>(1234567));
}

// 收侧：回退之后本地光标收起；被控端再说不烘焙时恢复（§3.7 绝不双光标 / 绝不无指针）。
TEST(cursor_client_follows_the_fallback_switch) {
  session::CursorClient client;
  const media::CursorShape arrow = ArrowShape(0x43);
  protocol::CursorShape wire{};
  wire.shape_id = CursorShapeHash(arrow);
  wire.width = static_cast<std::uint16_t>(arrow.width);
  wire.height = static_cast<std::uint16_t>(arrow.height);
  wire.pixels = arrow.color;
  client.OnShape(wire);
  client.OnFramePresented(1000);

  protocol::Cursor row{};
  row.seq = 1;
  row.visible = true;
  row.x_norm = 4000;
  row.y_norm = 4000;
  row.shape_id = wire.shape_id;
  row.pts_us = 0;
  client.OnCursor(row);

  session::CursorClient::View view;
  CHECK(client.Snapshot(&view, nullptr));
  CHECK(view.enabled);

  protocol::CursorFallback baked{};
  baked.baked = true;
  baked.reason = protocol::CursorFallbackReason::IdleTimeout;
  baked.last_seq = 1;
  client.OnFallback(baked);
  CHECK(!client.Snapshot(&view, nullptr));
  CHECK(!client.stats().enabled);
  CHECK(client.stats().cursor_baked);
  CHECK_EQ(client.stats().fallbacks, static_cast<std::uint64_t>(1));

  // 恢复：被控端说不烘焙了（采集没烘），本地必须重新画，否则一个指针都没有。
  protocol::CursorFallback unbaked{};
  unbaked.baked = false;
  unbaked.reason = protocol::CursorFallbackReason::ChannelClosed;
  unbaked.last_seq = 1;
  client.OnFallback(unbaked);
  protocol::Cursor next = row;
  next.seq = 2;
  next.x_norm = 4200;
  client.OnCursor(next);
  CHECK(client.Snapshot(&view, nullptr));
  CHECK(view.enabled);
  CHECK_EQ(client.stats().fallbacks, static_cast<std::uint64_t>(2));
}
