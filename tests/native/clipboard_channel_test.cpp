// 剪贴板延迟渲染（schema_rev 34，NYCD-328 阶段二）单测。
//
// 分两层：
//   1. 纯逻辑：通知只带格式、seq 一致性、分块与拼装、UTF-8 切点、三种失败码；
//   2. 消息判别：三条消息在线上没有 id，只能按键集合分流 —— 判错一次就是"把内容块
//      当成通知"（对端永远收不到内容）或"把通知当成内容块"（拼出一份垃圾）。
//
// 为什么第 2 层必须用**产品代码的** ClassifyClipboardMessage 而不是自己写一份键判断：
// CREW.md 的硬教训是"夹具和实现错在同一个假设上，单测会永远绿"。这里直接调产品函数，
// 于是"判别顺序写错"会当场变红。

#include <cstdint>
#include <string>
#include <vector>

#include "byte_pattern.hpp"
#include "fake_clipboard.hpp"
#include "mini_test.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/clipboard_channel.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::protocol::Clipboard;
using nycdesk::protocol::ClipboardData;
using nycdesk::protocol::ClipboardFormat;
using nycdesk::protocol::ClipboardGet;
using nycdesk::protocol::ClipboardMessageKind;
using nycdesk::protocol::ErrorCode;
using nycdesk::session::ClipboardBackend;
using nycdesk::session::ClipboardChannel;
using nycdesk::session::ClipboardDescription;
using nycdesk::session::ClipboardHint;
using nycdesk::session::ClipboardKind;
using nycdesk::session::ClipboardPayload;
using nycdesk::session::kClipboardChunkBytes;
using nycdesk::test::FakeClipboard;

// 收集一条通道上发出的全部 clipboard_data（按块顺序）。
struct DataSink {
  std::vector<ClipboardData> chunks;
  std::vector<ClipboardData> assembled;
};

void Wire(ClipboardChannel* channel, DataSink* sink, std::vector<Clipboard>* notices) {
  channel->set_send_sink([sink](const ClipboardData& data) { sink->chunks.push_back(data); });
  channel->set_data_sink([sink](const ClipboardData& data) { sink->assembled.push_back(data); });
  if (notices != nullptr) {
    channel->set_notice_sink(
        [notices](const Clipboard& notice) { notices->push_back(notice); });
  }
}

// 把一串块喂回同一个通道，返回拼好的那一份（没有拼好时为空）。
bool FeedAll(ClipboardChannel* channel, const std::vector<ClipboardData>& chunks,
             DataSink* sink) {
  for (const ClipboardData& chunk : chunks) {
    channel->OnData(chunk);
  }
  return !sink->assembled.empty();
}

}  // namespace

// ---------------------------------------------------------------------------
// 通知：只带格式，不带内容
// ---------------------------------------------------------------------------

TEST(clipboard_first_poll_only_sets_baseline) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Text};
  backend.text = "hello";
  ClipboardChannel channel(&backend);
  std::vector<Clipboard> notices;
  DataSink sink;
  Wire(&channel, &sink, &notices);

  // 会话刚建立就把用户几小时前复制的东西推过去是错的 —— 第一次只记基线。
  CHECK(!channel.Poll(1000));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(0));
}

TEST(clipboard_poll_pushes_notice_on_change) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Text};
  backend.text = "hello";
  ClipboardChannel channel(&backend);
  std::vector<Clipboard> notices;
  DataSink sink;
  Wire(&channel, &sink, &notices);

  CHECK(!channel.Poll(1000));  // 基线
  backend.seq = 2;
  backend.text = "hello world";
  CHECK(channel.Poll(2000));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(1));
  CHECK_EQ(notices[0].seq, 2u);
  CHECK_EQ(notices[0].formats.size(), static_cast<std::size_t>(1));
  CHECK(notices[0].formats[0] == ClipboardFormat::Text);
  // 通知里**没有**内容字段：延迟渲染的全部意义就在这里。
  CHECK_EQ(notices[0].text_bytes, 11u);
}

TEST(clipboard_poll_throttles_within_interval) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Text};
  backend.text = "a";
  ClipboardChannel channel(&backend);
  std::vector<Clipboard> notices;
  DataSink sink;
  Wire(&channel, &sink, &notices);

  CHECK(!channel.Poll(1000));  // 基线，同时记下 last_poll_ms_
  backend.seq = 2;
  // 100ms 后：节流窗口内，不许推（宿主主循环一拍可能只有几毫秒）。
  CHECK(!channel.Poll(1100));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(0));
  // 过了窗口就推。
  CHECK(channel.Poll(1300));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(1));
  backend.seq = 3;
  CHECK(!channel.Poll(1400));
  CHECK(channel.Poll(1600));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(2));
}

TEST(clipboard_notice_drops_late_older_seq) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  Clipboard newer{};
  newer.seq = 9;
  newer.formats = {ClipboardFormat::Text};
  channel.OnNotice(newer);

  Clipboard older{};
  older.seq = 4;
  older.formats = {ClipboardFormat::Png};
  channel.OnNotice(older);

  // 迟到的旧通知必须被丢：不丢的话界面会在"文本"与"图片"之间来回跳。
  CHECK_EQ(channel.remote().seq, 9u);
  CHECK(channel.remote().formats[0] == ClipboardFormat::Text);
}

// ---------------------------------------------------------------------------
// 拉取：挑格式（对称于 Android ClipboardChannel.pasteRemote()）
// ---------------------------------------------------------------------------

TEST(clipboard_paste_request_picks_text_and_uses_notice_seq) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  ClipboardGet request{};

  // 没有远端公告时不发请求：seq=0 只会让对端回 CLIPBOARD_STALE。
  CHECK(!channel.BuildPasteRequest(&request));

  Clipboard notice{};
  notice.seq = 9;
  notice.formats = {ClipboardFormat::Png, ClipboardFormat::Text};
  channel.OnNotice(notice);
  CHECK(channel.BuildPasteRequest(&request));
  CHECK_EQ(request.seq, 9u);
  CHECK(request.format == ClipboardFormat::Text);
}

TEST(clipboard_paste_request_falls_back_to_image_and_skips_files) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  ClipboardGet request{};

  Clipboard image{};
  image.seq = 11;
  image.formats = {ClipboardFormat::Dib, ClipboardFormat::Png};
  channel.OnNotice(image);
  CHECK(channel.BuildPasteRequest(&request));
  CHECK_EQ(request.seq, 11u);
  CHECK(request.format == ClipboardFormat::Png);

  // 只有文件时没有可拉的剪贴板内容（文件要逐条 file_get，不走 clipboard_data）。
  Clipboard files{};
  files.seq = 12;
  files.formats = {ClipboardFormat::Files};
  channel.OnNotice(files);
  CHECK(!channel.BuildPasteRequest(&request));
}

// ---------------------------------------------------------------------------
// 拉取：分块
// ---------------------------------------------------------------------------

TEST(clipboard_get_chunks_large_image_and_reassembles) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Png};
  backend.bytes = nycdesk_test::BytePattern(200 * 1024, 7);
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Png;
  channel.OnGet(request);

  // 200 KiB / 64 KiB = 4 块（3 满 + 1 余）。
  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(4));
  for (const ClipboardData& chunk : sink.chunks) {
    CHECK(chunk.bytes.size() <= kClipboardChunkBytes);
    CHECK_EQ(chunk.total, static_cast<std::uint32_t>(200 * 1024));
  }
  CHECK(sink.chunks.back().is_final);
  CHECK(!sink.chunks.front().is_final);

  // 拼回去必须逐字节相同。
  FakeClipboard receiver_backend;
  ClipboardChannel receiver(&receiver_backend);
  DataSink received;
  Wire(&receiver, &received, nullptr);
  CHECK(FeedAll(&receiver, sink.chunks, &received));
  CHECK_EQ(received.assembled.size(), static_cast<std::size_t>(1));
  CHECK(received.assembled[0].bytes == backend.bytes);
}

TEST(clipboard_get_text_chunks_on_utf8_boundary) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Text};
  // 每个汉字 3 字节；64 KiB 不是 3 的倍数，所以切点必然落在字符中间 —— 这正是要验的。
  std::string text;
  while (text.size() < 100 * 1024) {
    text += "剪贴板";
  }
  backend.text = text;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Text;
  channel.OnGet(request);

  CHECK(sink.chunks.size() > 1);
  std::string joined;
  for (const ClipboardData& chunk : sink.chunks) {
    // 每一块本身必须是合法 UTF-8：切在字符中间的话 JSON 解析层会直接拒收整条消息。
    nycdesk::json::Value parsed;
    const std::string body = nycdesk::protocol::EncodeClipboardData(chunk);
    CHECK(IsOk(nycdesk::json::Parse(body, &parsed)));
    joined += chunk.text;
  }
  CHECK(joined == text);
}

TEST(clipboard_get_stale_seq_is_rejected) {
  FakeClipboard backend;
  backend.seq = 5;
  backend.kinds = {ClipboardKind::Text};
  backend.text = "new";
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = 3;  // 用户又复制了别的东西
  request.format = ClipboardFormat::Text;
  channel.OnGet(request);

  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.chunks[0].error_code,
           std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardStale)));
  CHECK(sink.chunks[0].is_final);
}

TEST(clipboard_get_busy_backend_maps_to_unavailable) {
  FakeClipboard backend;
  backend.read_status = Status::Busy;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Text;
  channel.OnGet(request);

  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.chunks[0].error_code,
           std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardUnavailable)));
}

TEST(clipboard_get_too_large_is_rejected) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Png};
  backend.bytes = nycdesk_test::BytePattern(nycdesk::session::kClipboardMaxImageBytes + 1, 3);
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Png;
  channel.OnGet(request);

  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.chunks[0].error_code,
           std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardTooLarge)));
}

TEST(clipboard_get_files_maps_relative_and_skips_outside) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Files};
  backend.files = {"/root/a.txt", "/elsewhere/b.txt", "/root/c.txt"};
  ClipboardChannel channel(&backend);
  channel.set_path_mapper([](const std::string& absolute, std::string* relative) {
    if (absolute.rfind("/root/", 0) != 0) {
      return false;
    }
    *relative = absolute.substr(6);
    return true;
  });
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Files;
  channel.OnGet(request);

  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(1));
  // 根外那一个被跳过，而不是让整份失败：用户复制了三个文件、其中一个在根外时，
  // 传那两个是对的。
  CHECK_EQ(sink.chunks[0].files.size(), static_cast<std::size_t>(2));
  CHECK_EQ(sink.chunks[0].files[0], std::string("a.txt"));
  CHECK_EQ(sink.chunks[0].files[1], std::string("c.txt"));
  CHECK(sink.chunks[0].is_final);
}

TEST(clipboard_get_files_all_outside_is_error) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Files};
  backend.files = {"/elsewhere/b.txt"};
  ClipboardChannel channel(&backend);
  channel.set_path_mapper([](const std::string&, std::string*) { return false; });
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardGet request{};
  request.seq = backend.seq;
  request.format = ClipboardFormat::Files;
  channel.OnGet(request);

  // 回一张空表会让接收端显示"0 个文件"，而用户明明复制了一个 —— 必须如实报错。
  CHECK_EQ(sink.chunks.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.chunks[0].error_code,
           std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardUnavailable)));
}

// ---------------------------------------------------------------------------
// 拼装
// ---------------------------------------------------------------------------

TEST(clipboard_assembler_drops_on_seq_change) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData first{};
  first.seq = 1;
  first.format = ClipboardFormat::Text;
  first.offset = 0;
  first.total = 10;
  first.is_final = false;
  first.text = "hello";
  channel.OnData(first);

  // seq 变了：半份旧内容拼上新的半份，得到的是一份**看起来完整**的坏数据。
  ClipboardData second{};
  second.seq = 2;
  second.format = ClipboardFormat::Text;
  second.offset = 0;
  second.total = 5;
  second.is_final = true;
  second.text = "world";
  channel.OnData(second);

  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].text, std::string("world"));
}

TEST(clipboard_assembler_drops_on_gap) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData first{};
  first.seq = 1;
  first.format = ClipboardFormat::Text;
  first.offset = 0;
  first.total = 10;
  first.is_final = false;
  first.text = "hello";
  channel.OnData(first);

  // 偏移不连续：中间丢了一块。接着拼出来的内容长度对、内容错，比直接失败更难发现。
  ClipboardData gap{};
  gap.seq = 1;
  gap.format = ClipboardFormat::Text;
  gap.offset = 8;
  gap.total = 10;
  gap.is_final = true;
  gap.text = "xx";
  channel.OnData(gap);

  // 丢掉整份**并且**回一条失败：只丢不报的话，请求方永远等不到 data_sink_，
  // 界面上是"已请求、一直在转"，而没有任何一处能看出这块内容已经不可能到齐了。
  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].error_code, std::string("CLIPBOARD_UNAVAILABLE"));
  CHECK_EQ(sink.assembled[0].seq, 1u);
}

TEST(clipboard_assembler_rejects_oversized_total) {
  ClipboardChannel channel(nullptr);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData huge{};
  huge.seq = 3;
  huge.format = ClipboardFormat::Text;
  huge.offset = 0;
  huge.total = static_cast<std::uint32_t>(nycdesk::session::kClipboardMaxTextBytes + 1u);
  huge.is_final = false;
  huge.text = "x";
  channel.OnData(huge);
  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].error_code, std::string("CLIPBOARD_TOO_LARGE"));
  CHECK_EQ(channel.assembling_total(), 0u);
}

TEST(clipboard_assembler_rejects_early_final_and_chunk_beyond_total) {
  ClipboardChannel channel(nullptr);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData first{};
  first.seq = 4;
  first.format = ClipboardFormat::Text;
  first.offset = 0;
  first.total = 10;
  first.is_final = false;
  first.text = "hello";
  channel.OnData(first);

  ClipboardData early{};
  early.seq = 4;
  early.format = ClipboardFormat::Text;
  early.offset = 5;
  early.total = 10;
  early.is_final = true;
  early.text = "x";
  channel.OnData(early);
  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].error_code, std::string("CLIPBOARD_UNAVAILABLE"));
  CHECK_EQ(channel.assembling_total(), 0u);

  ClipboardData beyond{};
  beyond.seq = 5;
  beyond.format = ClipboardFormat::Text;
  beyond.offset = 0;
  beyond.total = 4;
  beyond.is_final = true;
  beyond.text = "hello";
  channel.OnData(beyond);
  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(2));
  CHECK_EQ(sink.assembled[1].error_code, std::string("CLIPBOARD_UNAVAILABLE"));
  CHECK_EQ(channel.assembling_total(), 0u);
}

TEST(clipboard_assembler_rejects_total_change) {
  ClipboardChannel channel(nullptr);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData first{};
  first.seq = 6;
  first.format = ClipboardFormat::Png;
  first.offset = 0;
  first.total = 10;
  first.is_final = false;
  first.bytes = {1, 2, 3};
  channel.OnData(first);

  ClipboardData changed{};
  changed.seq = 6;
  changed.format = ClipboardFormat::Png;
  changed.offset = 3;
  changed.total = 12;
  changed.is_final = true;
  changed.bytes = {4};
  channel.OnData(changed);
  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].error_code, std::string("CLIPBOARD_UNAVAILABLE"));
  CHECK_EQ(channel.assembling_total(), 0u);
}

TEST(clipboard_assembler_passes_error_through) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData error{};
  error.seq = 1;
  error.format = ClipboardFormat::Text;
  error.is_final = true;
  error.error_code = std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardStale));
  channel.OnData(error);

  CHECK_EQ(sink.assembled.size(), static_cast<std::size_t>(1));
  CHECK_EQ(sink.assembled[0].error_code,
           std::string(nycdesk::protocol::ErrorCodeName(ErrorCode::ClipboardStale)));
}

// ---------------------------------------------------------------------------
// 写本机剪贴板
// ---------------------------------------------------------------------------

TEST(clipboard_apply_remote_writes_and_does_not_echo) {
  FakeClipboard backend;
  backend.kinds = {ClipboardKind::Text};
  backend.text = "local";
  ClipboardChannel channel(&backend);
  std::vector<Clipboard> notices;
  DataSink sink;
  Wire(&channel, &sink, &notices);

  CHECK(!channel.Poll(1000));  // 基线

  ClipboardData data{};
  data.seq = 7;
  data.format = ClipboardFormat::Text;
  data.is_final = true;
  data.text = "from peer";
  CHECK(IsOk(channel.ApplyRemote(data)));
  CHECK_EQ(backend.writes.size(), static_cast<std::size_t>(1));
  CHECK_EQ(backend.writes[0].text, std::string("from peer"));

  // 写本机剪贴板让序号前进了。下一拍**不许**把它当成"用户复制了新东西"再推回对端。
  CHECK(!channel.Poll(2000));
  CHECK_EQ(notices.size(), static_cast<std::size_t>(0));
}

TEST(clipboard_apply_files_is_not_supported) {
  FakeClipboard backend;
  ClipboardChannel channel(&backend);
  DataSink sink;
  Wire(&channel, &sink, nullptr);

  ClipboardData data{};
  data.seq = 1;
  data.format = ClipboardFormat::Files;
  data.is_final = true;
  data.files = {"a.txt"};
  // 文件不写剪贴板：接收端要逐条 file_get 落盘，落完之后再决定贴什么。
  CHECK(channel.ApplyRemote(data) == Status::NotSupported);
  CHECK_EQ(backend.writes.size(), static_cast<std::size_t>(0));
}

TEST(clipboard_apply_without_backend_is_not_supported) {
  ClipboardChannel channel(nullptr);
  CHECK(!channel.available());
  ClipboardData data{};
  data.seq = 1;
  data.format = ClipboardFormat::Text;
  data.is_final = true;
  data.text = "x";
  CHECK(channel.ApplyRemote(data) == Status::NotSupported);
}

// ---------------------------------------------------------------------------
// 提示文案
// ---------------------------------------------------------------------------

TEST(clipboard_hint_prefers_image_over_text) {
  Clipboard notice{};
  notice.formats = {ClipboardFormat::Text, ClipboardFormat::Png};
  notice.text_bytes = 2048;
  notice.image_width = 1920;
  notice.image_height = 1080;
  // 截图通常同时带一个文本格式（某些应用会附带文件名），先说文本会误导。
  CHECK_EQ(ClipboardHint(notice), std::string("图片 1920x1080"));
}

TEST(clipboard_hint_files_and_text) {
  Clipboard files{};
  files.formats = {ClipboardFormat::Files};
  files.file_count = 3;
  CHECK_EQ(ClipboardHint(files), std::string("3 个文件"));

  Clipboard text{};
  text.formats = {ClipboardFormat::Text};
  text.text_bytes = 2048;
  CHECK_EQ(ClipboardHint(text), std::string("文本 2.0 KB"));

  Clipboard empty{};
  CHECK_EQ(ClipboardHint(empty), std::string("空"));
}

// ---------------------------------------------------------------------------
// 消息判别（线上没有 id，只能按键集合分流）
// ---------------------------------------------------------------------------

TEST(clipboard_classify_three_messages) {
  Clipboard notice{};
  notice.seq = 3;
  notice.formats = {ClipboardFormat::Text};
  const std::string notice_body = nycdesk::protocol::EncodeClipboard(notice);

  ClipboardGet request{};
  request.seq = 3;
  request.format = ClipboardFormat::Text;
  const std::string get_body = nycdesk::protocol::EncodeClipboardGet(request);

  ClipboardData data{};
  data.seq = 3;
  data.format = ClipboardFormat::Text;
  data.is_final = true;
  data.text = "x";
  const std::string data_body = nycdesk::protocol::EncodeClipboardData(data);

  const auto classify = [](const std::string& body) {
    nycdesk::json::Value root;
    CHECK(IsOk(nycdesk::json::Parse(body, &root)));
    return nycdesk::protocol::ClassifyClipboardMessage(root);
  };
  CHECK(classify(notice_body) == ClipboardMessageKind::Notice);
  CHECK(classify(get_body) == ClipboardMessageKind::Get);
  CHECK(classify(data_body) == ClipboardMessageKind::Data);
}

TEST(clipboard_classify_ignores_file_messages) {
  // 文件族没有 seq/format/formats/final 里的任何一个组合，必须判成 None ——
  // 否则一次 file_offer 会被当成剪贴板通知。
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(
      R"({"transfer_id":"t1","direction":"client_to_host","name":"a.bin","size":10})", &root)));
  CHECK(nycdesk::protocol::ClassifyClipboardMessage(root) == ClipboardMessageKind::None);
}

TEST(clipboard_roundtrip_through_codec) {
  ClipboardData data{};
  data.seq = 42;
  data.format = ClipboardFormat::Png;
  data.offset = 65536;
  data.total = 131072;
  data.is_final = false;
  data.bytes = nycdesk_test::BytePattern(1024, 11);

  const std::string body = nycdesk::protocol::EncodeClipboardData(data);
  ClipboardData decoded{};
  CHECK(nycdesk::protocol::DecodeClipboardData(body, &decoded));
  CHECK_EQ(decoded.seq, 42u);
  CHECK(decoded.format == ClipboardFormat::Png);
  CHECK_EQ(decoded.offset, 65536u);
  CHECK_EQ(decoded.total, 131072u);
  CHECK(!decoded.is_final);
  CHECK(decoded.bytes == data.bytes);
}
