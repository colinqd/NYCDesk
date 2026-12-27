// B1 基础层单测：Status / ByteSpan / Bytes / Clock + 生成物协议头自洽性。
//
// 这里顺便断言 `static_assert(sizeof(MediaHeader) == kMediaHeaderSize)` 的运行时对偶：
// 媒体包头必须是 20 字节且小端 pack/unpack 可往返 —— 这是 media 层唯一的二进制契约。

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/errors_gen.hpp"   // kErrorCount 在这里（错误码是独立生成物）
#include "nycdesk/protocol_gen.hpp"
#include "mini_test.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace {

// 测试里常用的小工具：构造一个填充过的缓冲。
nycdesk::Bytes MakeBuffer(std::size_t size, std::uint8_t value) {
  nycdesk::Bytes bytes;
  bytes.buf.assign(size, value);
  return bytes;
}

}  // namespace

TEST(types_status_names_cover_all_values) {
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::Ok)), std::string("Ok"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::InvalidArgument)), std::string("InvalidArgument"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::NotSupported)), std::string("NotSupported"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::NotFound)), std::string("NotFound"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::Timeout)), std::string("Timeout"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::IoError)), std::string("IoError"));
  CHECK_EQ(std::string(nycdesk::StatusName(nycdesk::Status::Internal)), std::string("Internal"));
  CHECK(nycdesk::IsOk(nycdesk::Status::Ok));
  CHECK(!nycdesk::IsOk(nycdesk::Status::Internal));
}

TEST(types_default_values_are_zeroed) {
  const nycdesk::AbsPoint point;
  CHECK_EQ(point.x, 0);
  CHECK_EQ(point.y, 0);
  const nycdesk::Modifiers modifiers;
  CHECK(!modifiers.ctrl);
  CHECK(!modifiers.shift);
  CHECK(!modifiers.alt);
  CHECK(!modifiers.meta);
  const nycdesk::NormPoint norm;
  CHECK_NEAR(norm.u, 0.0, 1e-9);
  CHECK_NEAR(norm.v, 0.0, 1e-9);
}

TEST(types_clamp01_handles_nan_and_bounds) {
  CHECK_NEAR(nycdesk::Clamp01(-0.5f), 0.0, 1e-9);
  CHECK_NEAR(nycdesk::Clamp01(0.25f), 0.25, 1e-9);
  CHECK_NEAR(nycdesk::Clamp01(2.0f), 1.0, 1e-9);
  const float nan_value = std::nanf("");
  CHECK_NEAR(nycdesk::Clamp01(nan_value), 0.0, 1e-9);
}

TEST(types_bytes_span_borrow_and_own) {
  const nycdesk::Bytes owned = MakeBuffer(4, 0x7Fu);
  const nycdesk::ByteSpan span = nycdesk::AsSpan(owned);
  CHECK_EQ(span.size, static_cast<std::size_t>(4));
  CHECK(!nycdesk::IsEmpty(span));

  const nycdesk::Bytes copy = nycdesk::FromSpan(span);
  CHECK_EQ(copy.buf.size(), static_cast<std::size_t>(4));
  CHECK_EQ(copy.buf[0], static_cast<std::uint8_t>(0x7F));

  const nycdesk::ByteSpan empty = nycdesk::MakeSpan(nullptr, 8);
  CHECK(nycdesk::IsEmpty(empty));
  CHECK_EQ(nycdesk::FromSpan(empty).buf.size(), static_cast<std::size_t>(0));
}

TEST(types_fake_clock_is_deterministic) {
  nycdesk::FakeClock clock(1000);
  CHECK_EQ(clock.NowUs(), static_cast<std::uint64_t>(1000));
  clock.AdvanceMs(3);
  CHECK_EQ(clock.NowUs(), static_cast<std::uint64_t>(4000));
  clock.AdvanceUs(500);
  CHECK_EQ(clock.NowUs(), static_cast<std::uint64_t>(4500));
  clock.SetUs(0);
  CHECK_EQ(clock.NowUs(), static_cast<std::uint64_t>(0));
}

TEST(types_steady_clock_is_monotonic) {
  nycdesk::SteadyClock clock;
  const std::uint64_t first = clock.NowUs();
  const std::uint64_t second = clock.NowUs();
  CHECK(second >= first);
  CHECK(nycdesk::MonotonicUs() >= second);
}

TEST(types_media_header_is_20_bytes) {
  // 与生成物里的 static_assert 互补：这里断言「运行时 pack 出来就是 20 字节」。
  CHECK_EQ(static_cast<std::size_t>(nycdesk::protocol::kMediaHeaderSize), static_cast<std::size_t>(20));
  CHECK_EQ(sizeof(nycdesk::protocol::MediaHeader), static_cast<std::size_t>(20));
}

TEST(types_media_header_roundtrip_is_little_endian) {
  nycdesk::protocol::MediaHeader header;
  header.version = 1;
  header.kind = static_cast<std::uint8_t>(nycdesk::protocol::MediaKind::Video);
  header.flags = 0x0001;
  header.frame_id = 0x01020304u;
  header.frag_index = 5;
  header.frag_total = 9;
  header.timestamp_ms = 123456u;

  const std::array<std::uint8_t, nycdesk::protocol::kMediaHeaderSize> packed =
      nycdesk::protocol::PackMediaHeader(header);
  CHECK_EQ(packed[0], static_cast<std::uint8_t>(1));
  // frame_id 小端：0x01020304 → 04 03 02 01
  CHECK_EQ(packed[4], static_cast<std::uint8_t>(0x04));
  CHECK_EQ(packed[7], static_cast<std::uint8_t>(0x01));

  nycdesk::protocol::MediaHeader parsed;
  CHECK(nycdesk::protocol::UnpackMediaHeader(packed.data(), packed.size(), &parsed));
  CHECK_EQ(parsed.frame_id, static_cast<std::uint32_t>(0x01020304u));
  CHECK_EQ(parsed.frag_index, static_cast<std::uint16_t>(5));
  CHECK_EQ(parsed.frag_total, static_cast<std::uint16_t>(9));
  CHECK_EQ(parsed.timestamp_ms, static_cast<std::uint32_t>(123456u));

  // 短缓冲必须拒绝，而不是越界读。
  nycdesk::protocol::MediaHeader short_parsed;
  CHECK(!nycdesk::protocol::UnpackMediaHeader(packed.data(), packed.size() - 1, &short_parsed));
  CHECK(!nycdesk::protocol::UnpackMediaHeader(nullptr, packed.size(), &short_parsed));
}

TEST(types_protocol_constants_come_from_generated_header) {
  // 这些值必须来自 protocol.toml [constants]，任何手写副本都算漂移。
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kControlPortTcp), 24800);
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kMediaPortUdp), 24801);
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kSignalingPort), 3000);
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kHeartbeatMs), 3000);
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kHeartbeatMiss), 3);
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kMaxFragmentPayload), 1200);
  // 51 = 37 会话（1..31 见下，32..35 = camera_list / camera_start / camera_stop /
  // camera_state，36/37 = viewport / viewport_ack）
  // + 14 信令（101..112：7 条请求/推送 + 5 条应答；113/114 = punch_offer / punch_reply，
  //   schema_rev 23 的 UDP 打洞撮合）。
  // 1..31 会话：13 = input_stats，14 = input_ack，15..18 = 会话控制族
  // lock_screen / lock_screen_ack / privacy_screen / privacy_screen_ack，19 = lock_state，
  // 20/21 = unlock / unlock_ack，22..24 = unlock_service_get / set / state，
  // 25 = video_feedback，26..31 = 文件互传六条 file_offer / accept / reject / chunk / done / cancel
  // schema_rev 24（NYCD-154）起 55 = 41 会话 + 14 信令：38..41 = audio_list / audio_start /
  // audio_stop / audio_state（麦克风这一族）。
  // schema_rev 26（NYCD-201）起 58 = 44 会话 + 14 信令：42..44 = cursor / cursor_shape /
  // cursor_shape_request（光标通道）。
  // schema_rev 28（COL-248）起 60 = 45 会话 + 15 信令：115 = peer_state（对端状态事件）。
  // schema_rev 29（COL-255）起 62 = 47 会话 + 15 信令：46/47 = host_audio / host_audio_state
  // （被控端外放静音）。
  // schema_rev 30（NYCD-234）起 64 = 49 会话 + 15 信令：48/49 = file_list / file_get
  // （文件管理器：浏览远端目录 / 下载到手机）。
  // schema_rev 31（NYCD-264）起 72 = 57 会话 + 15 信令：50..57 = 建目录 / 删除 / 移动 /
  // 改名 / 批量 stat / 复制 start / progress / done。
  // schema_rev 32 起 73 = 58 会话 + 15 信令：58 = lock_share_state（锁屏画面共享的状态与
  // 失败原因；只有被控端推送，没有请求，因为它由锁屏事件触发）。
  // schema_rev 33 起 79 = 64 会话 + 15 信令：59..64 = file_channel / file_channel_hello /
  // file_channel_ready / file_resume / file_task_status / file_task_control（独立文件通道）。
  // schema_rev 34 起 82 = 67 会话 + 15 信令：65..67 = clipboard / clipboard_get /
  // clipboard_data（剪贴板延迟渲染：通知只带格式，内容在对端要粘贴时才拉）。
  // schema_rev 36 起 83 = 68 会话 + 15 信令：68 = video_enable（NYCD-433 任务 B 画面开关）。
  // schema_rev 37（NYCD-446）不新增消息，只给 camera_state 加可选 occluded；条数不变。
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kMessageCount), 83);
  // （口令被拒 / 非锁屏态 / 执行端不可用 / 内部失败 / 服务被关闭）+ rev 16 的 3 条中继
  // （授权过期 / 中继不可达 / 中继拒票）+ rev 17 的 PAIR_CODE_TAKEN（自设码被占）
  // + rev 21 的 3 条 CAMERA_*（无设备 / 被占用 / 未授权）。
  // schema_rev 24 起 34 条：+ AUDIO_NO_DEVICE / AUDIO_BUSY / AUDIO_DENIED（32..34）。
  // schema_rev 29 起 36 条：+ HOST_AUDIO_UNSUPPORTED / HOST_AUDIO_FAILED（35/36）。
  // schema_rev 30 起 42 条：+ FILE_DENIED / FILE_NOT_FOUND / FILE_ACCESS_DENIED /
  // FILE_IS_DIRECTORY / FILE_BUSY / FILE_NOT_DIRECTORY（37..42，文件管理器）。
  // schema_rev 31 起 46 条：+ FILE_EXISTS / FILE_RECURSIVE_REQUIRED / FILE_DISK_FULL /
  // FILE_IO_ERROR（43..46，写操作）。
  // schema_rev 33 起 50 条：+ FILE_CHANNEL_TOKEN_INVALID / FILE_CHANNEL_TOKEN_EXPIRED /
  // FILE_CHANNEL_BUSY / FILE_CHANNEL_VERSION_UNSUPPORTED（47..50，独立文件通道）。
  // schema_rev 34 起 53 条：+ CLIPBOARD_UNAVAILABLE / CLIPBOARD_STALE / CLIPBOARD_TOO_LARGE
  // （51..53，剪贴板延迟渲染的三种"拉不到"，下一步动作各不相同）。
  CHECK_EQ(static_cast<int>(nycdesk::protocol::kErrorCount), 53);
}
