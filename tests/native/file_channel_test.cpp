// 独立文件通道（schema_rev 33，NYCD-328）单测。
//
// 分两层：
//   1. 纯逻辑（令牌一次性/过期、任务表、续传起点、暂停、并行上限、状态消息的判别）；
//   2. 一条**真回环 socket** 的端到端：宿主监听 + 主控端拨号，双向各传一份文件并比对字节。
//
// 为什么第 2 层必须存在：第 1 层用 RecordingChannel 时，"消息发出去"就等于"对端收到了"，
// 而这条功能最贵的失败恰恰在两者之间（令牌没被消费、hello 没到、ready 没写出去就断链）。
// 回环用例把"两端真的用同一份协议说话"变成断言。

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fs_test_support.hpp"
#include "byte_pattern.hpp"
#include "file_channel_client_support.hpp"
#include "file_io.hpp"
#include "mini_test.hpp"
#include "poll_until.hpp"
#include "nycdesk/common/crc32c.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "recording_channel.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::protocol::FileMessageKind;
using nycdesk::protocol::FileTaskState;
using nycdesk::session::FileChannelClient;
using nycdesk::session::FileChannelClientConfig;
using nycdesk::session::FileChannelServer;
using nycdesk::session::FileChannelServerConfig;
using nycdesk::session::FileChannelSession;
using nycdesk::session::FileChannelTokens;
using nycdesk::session::FileDirection;
using nycdesk::session::FileReceivePolicy;
using nycdesk::session::FileSendResult;
using nycdesk::session::FileTask;
using nycdesk_test::RecordingChannel;
using nycdesk::test::MakeLoopbackFileClientConfig;
using nycdesk::test::SendPatternFile;
using nycdesk::test::StaleTokenRejected;
using nycdesk::test::StartConnectedFileClient;
using nycdesk::test::WaitUntil;

// 从 RecordingChannel 里挑出某类消息的原文（判别走产品代码的 ClassifyFileMessage）。
std::vector<std::string> MessagesOfKind(const RecordingChannel& channel, FileMessageKind kind) {
  std::vector<std::string> out;
  for (const std::vector<std::uint8_t>& raw : channel.messages) {
    const std::string text(raw.begin(), raw.end());
    nycdesk::json::Value root;
    if (!IsOk(nycdesk::json::Parse(text, &root))) {
      continue;
    }
    if (nycdesk::protocol::ClassifyFileMessage(root) == kind) {
      out.push_back(text);
    }
  }
  return out;
}

FileChannelServerConfig LoopbackServerConfig() {
  FileChannelServerConfig config;
  config.bind_addr = "127.0.0.1";
  config.port = 0;
  config.tls_identity = nullptr;
  config.max_tasks = 4;
  return config;
}

nycdesk::protocol::FileOffer MakeOffer(const std::string& id, const std::string& name,
                                       std::uint64_t size, const char* direction) {
  nycdesk::protocol::FileOffer offer{};
  offer.transfer_id = id;
  offer.direction = direction;
  offer.name = name;
  offer.size = size;
  offer.sha256 = std::vector<std::uint8_t>(32, 0);
  offer.resume_from = 0;
  return offer;
}

void Deliver(FileChannelSession& session, const std::string& text) {
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(text, &root)));
  session.OnMessage(text, root);
}

void DeliverOffer(FileChannelSession& session, const nycdesk::protocol::FileOffer& offer) {
  Deliver(session, nycdesk::protocol::EncodeFileOffer(offer));
}

void DeliverChunk(FileChannelSession& session, const std::string& transfer_id,
                  std::uint64_t offset, const std::vector<std::uint8_t>& data) {
  nycdesk::protocol::FileChunk chunk{};
  chunk.transfer_id = transfer_id;
  chunk.offset = offset;
  chunk.data = data;
  chunk.crc32c = nycdesk::Crc32c(nycdesk::MakeSpan(data.data(), data.size()));
  Deliver(session, nycdesk::protocol::EncodeFileChunk(chunk));
}

nycdesk::protocol::FileTaskStatus MakeTaskStatus(const std::string& id, const std::string& name,
                                                 FileTaskState state, std::uint64_t transferred,
                                                 std::uint64_t total) {
  nycdesk::protocol::FileTaskStatus status{};
  status.transfer_id = id;
  status.direction = "client_to_host";
  status.name = name;
  status.transferred = transferred;
  status.total = total;
  status.rate_bps = 0;
  status.state = state;
  status.error_code = "";
  return status;
}

}  // namespace

// ---------------------------------------------------------------------------
// 令牌
// ---------------------------------------------------------------------------

TEST(file_channel_token_is_one_time) {
  FileChannelTokens tokens;
  const std::string token = tokens.Issue(1000, 30000);
  CHECK_EQ(token.size(), static_cast<std::size_t>(64));
  CHECK(tokens.Consume(token, 2000));
  // 第二次必须失败：一次性令牌被重放是这条新监听面最直接的一种攻击。
  CHECK(!tokens.Consume(token, 2000));
  CHECK_EQ(tokens.size(), static_cast<std::size_t>(0));
}

TEST(file_channel_token_expires) {
  FileChannelTokens tokens;
  const std::string token = tokens.Issue(1000, 500);
  CHECK(!tokens.Consume(token, 1600));  // 过期：必须拒
  CHECK(!tokens.Consume(token, 1600));  // 过期条目已被删掉，仍然拒
}

TEST(file_channel_token_revoke_all) {
  FileChannelTokens tokens;
  const std::string token = tokens.Issue(0, 60000);
  tokens.RevokeAll();
  CHECK(!tokens.Consume(token, 1));
}

TEST(file_channel_token_rejects_empty) {
  FileChannelTokens tokens;
  CHECK(!tokens.Consume("", 0));
  CHECK(!tokens.Consume("deadbeef", 0));
}

// ---------------------------------------------------------------------------
// 判别：新消息不许被读成旧消息
// ---------------------------------------------------------------------------

TEST(file_channel_classify_new_kinds) {
  nycdesk::protocol::FileTaskStatus status{};
  status.transfer_id = "t1";
  status.direction = "client_to_host";
  status.name = "a.bin";
  status.transferred = 1;
  status.total = 2;
  status.rate_bps = 3;
  status.state = FileTaskState::Active;
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileTaskStatus(status), &root)));
  // 关键断言：task_status 同时带 direction 与 name，先判 offer 会把一条状态读成一次新传输。
  CHECK_EQ(static_cast<int>(nycdesk::protocol::ClassifyFileMessage(root)),
           static_cast<int>(FileMessageKind::TaskStatus));

  nycdesk::protocol::FileTaskControl control{};
  control.transfer_id = "t1";
  control.action = nycdesk::protocol::FileTaskAction::Pause;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileTaskControl(control), &root)));
  CHECK_EQ(static_cast<int>(nycdesk::protocol::ClassifyFileMessage(root)),
           static_cast<int>(FileMessageKind::TaskControl));

  nycdesk::protocol::FileResume resume{};
  resume.transfer_id = "t1";
  resume.offset = 4096;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileResume(resume), &root)));
  CHECK_EQ(static_cast<int>(nycdesk::protocol::ClassifyFileMessage(root)),
           static_cast<int>(FileMessageKind::Resume));
}

// ---------------------------------------------------------------------------
// 任务表 / 状态推送 / 并行上限（RecordingChannel，无网络）
// ---------------------------------------------------------------------------

TEST(file_channel_offer_publishes_pending_then_active) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  nycdesk::test::ScratchDirectory dir("file-channel-offer");
  CHECK(dir.ok);
  const fs::path source = dir.root / "upload.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(4096, 7));

  CHECK(IsOk(session.Offer(source.u8string(), FileDirection::ClientToHost)));
  const std::vector<FileTask> tasks = session.Tasks();
  CHECK_EQ(tasks.size(), static_cast<std::size_t>(1));
  if (!tasks.empty()) {
    CHECK_EQ(static_cast<int>(tasks[0].state), static_cast<int>(FileTaskState::Pending));
    CHECK_EQ(tasks[0].name, std::string("upload.bin"));
    CHECK_EQ(tasks[0].total, static_cast<std::uint64_t>(4096));
  }
  // 状态消息必须真的发出去了：界面靠它显示"排队中"。
  const std::vector<std::string> statuses = MessagesOfKind(channel, FileMessageKind::TaskStatus);
  CHECK(!statuses.empty());
}

TEST(file_channel_rejects_beyond_max_tasks) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 2, nycdesk::session::kFileMaxBytes);

  nycdesk::test::ScratchDirectory dir("file-channel-max");
  CHECK(dir.ok);
  const fs::path source = dir.root / "a.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(1024, 3));

  CHECK(IsOk(session.Offer(source.u8string(), FileDirection::ClientToHost)));
  CHECK(IsOk(session.Offer(source.u8string(), FileDirection::ClientToHost)));
  // 第三条必须被拒（Busy），而不是静默排队：静默排队会让用户看到"点了没反应"。
  CHECK_EQ(static_cast<int>(session.Offer(source.u8string(), FileDirection::ClientToHost)),
           static_cast<int>(Status::Busy));
}

TEST(file_channel_accept_offer_reports_busy_when_pool_full) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = false;  // 交互式：offer 挂起等用户决定
  FileChannelSession session(channel, clock, policy, 1, nycdesk::session::kFileMaxBytes);
  std::vector<nycdesk::session::FileReceiveResult> results;
  session.set_receive_result_sink([&](const nycdesk::session::FileReceiveResult& result) {
    results.push_back(result);
  });
  session.set_offer_sink([](const nycdesk::protocol::FileOffer&) {});
  nycdesk::test::ScratchDirectory dir("file-channel-accept-busy");
  CHECK(dir.ok);
  const std::string dir_text = dir.utf8();
  for (const char* id : {"busy-1", "busy-2"}) {
    DeliverOffer(session, MakeOffer(id, std::string(id) + ".bin", 16, "host_to_client"));
  }
  // 第一条接受占满唯一接收槽；第二条必须被拒（Busy）并回报失败，不能让上层一直等。
  CHECK(session.AcceptOffer("busy-1", dir_text));
  CHECK(!session.AcceptOffer("busy-2", dir_text));
  CHECK_EQ(results.size(), static_cast<std::size_t>(1));
  if (!results.empty()) {
    CHECK(!results[0].ok);
    CHECK_EQ(results[0].name, std::string("busy-2.bin"));
    CHECK(results[0].error.find("busy") != std::string::npos);
  }
  const std::vector<std::string> rejects = MessagesOfKind(channel, FileMessageKind::Reject);
  CHECK_EQ(rejects.size(), static_cast<std::size_t>(1));
  if (!rejects.empty()) {
    nycdesk::protocol::FileReject reject{};
    CHECK(nycdesk::protocol::DecodeFileReject(rejects[0], &reject));
    CHECK_EQ(reject.transfer_id, std::string("busy-2"));
    CHECK_EQ(static_cast<int>(reject.reason),
             static_cast<int>(nycdesk::protocol::FileRejectReason::Busy));
  }
}

// S-07：接收侧暂停/继续必须真的生效：暂停时停发新信用并通知对端，继续时补 accept。
TEST(file_channel_pause_resume_receive_task) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.window_bytes = 128u * 1024u;
  nycdesk::test::ScratchDirectory dir("file-channel-recv-pause");
  CHECK(dir.ok);
  policy.directory = dir.utf8();
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(256u * 1024u, 0x21);
  const nycdesk::protocol::FileOffer offer =
      MakeOffer("rx-pause", "rx-pause.bin", bytes.size(), "client_to_host");
  DeliverOffer(session, offer);
  channel.messages.clear();

  const auto send_chunk = [&](std::uint64_t offset) {
    const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
    DeliverChunk(session, offer.transfer_id, offset,
                 std::vector<std::uint8_t>(begin, begin + 64u * 1024u));
  };
  send_chunk(0);
  CHECK_EQ(MessagesOfKind(channel, FileMessageKind::Accept).size(), static_cast<std::size_t>(1));
  channel.messages.clear();

  CHECK(session.Pause(offer.transfer_id));
  const std::vector<std::string> pause_controls =
      MessagesOfKind(channel, FileMessageKind::TaskControl);
  CHECK_EQ(pause_controls.size(), static_cast<std::size_t>(1));
  if (!pause_controls.empty()) {
    nycdesk::protocol::FileTaskControl control{};
    CHECK(nycdesk::protocol::DecodeFileTaskControl(pause_controls[0], &control));
    CHECK_EQ(control.transfer_id, offer.transfer_id);
    CHECK_EQ(static_cast<int>(control.action),
             static_cast<int>(nycdesk::protocol::FileTaskAction::Pause));
  }
  channel.messages.clear();
  send_chunk(64u * 1024u);
  // 暂停期间不再发新信用（在途块照常写入，保持 offset 连续）。
  CHECK(MessagesOfKind(channel, FileMessageKind::Accept).empty());
  bool paused_state = false;
  for (const FileTask& task : session.Tasks()) {
    if (task.transfer_id == offer.transfer_id) {
      paused_state = task.state == FileTaskState::Paused;
    }
  }
  CHECK(paused_state);

  CHECK(session.Resume(offer.transfer_id));
  const std::vector<std::string> accepts = MessagesOfKind(channel, FileMessageKind::Accept);
  CHECK_EQ(accepts.size(), static_cast<std::size_t>(1));
  if (!accepts.empty()) {
    nycdesk::protocol::FileAccept accept{};
    CHECK(nycdesk::protocol::DecodeFileAccept(accepts[0], &accept));
    CHECK_EQ(accept.resume_from, static_cast<std::uint64_t>(128u * 1024u));
  }
  CHECK_EQ(MessagesOfKind(channel, FileMessageKind::TaskControl).size(),
           static_cast<std::size_t>(1));

  // 对端发来的 Pause 控制也必须把接收任务标成 Paused（旧实现只匹配发送槽）。
  channel.messages.clear();
  nycdesk::protocol::FileTaskControl remote_pause{};
  remote_pause.transfer_id = offer.transfer_id;
  remote_pause.action = nycdesk::protocol::FileTaskAction::Pause;
  Deliver(session, nycdesk::protocol::EncodeFileTaskControl(remote_pause));
  bool remote_paused = false;
  for (const FileTask& task : session.Tasks()) {
    if (task.transfer_id == offer.transfer_id) {
      remote_paused = task.state == FileTaskState::Paused;
    }
  }
  CHECK(remote_paused);
}

// S-08：同一连接并发收到同名 offer 必须回 Busy，不能让两个 receiver 交错写同一个 .part。
TEST(file_channel_same_name_concurrent_offer_is_busy) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  nycdesk::test::ScratchDirectory dir("file-channel-same-name");
  CHECK(dir.ok);
  policy.directory = dir.utf8();
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);
  DeliverOffer(session, MakeOffer("same-1", "same.bin", 4096, "client_to_host"));
  channel.messages.clear();
  DeliverOffer(session, MakeOffer("same-2", "same.bin", 4096, "client_to_host"));
  const std::vector<std::string> rejects = MessagesOfKind(channel, FileMessageKind::Reject);
  CHECK_EQ(rejects.size(), static_cast<std::size_t>(1));
  if (!rejects.empty()) {
    nycdesk::protocol::FileReject reject{};
    CHECK(nycdesk::protocol::DecodeFileReject(rejects[0], &reject));
    CHECK_EQ(reject.transfer_id, std::string("same-2"));
    CHECK_EQ(static_cast<int>(reject.reason),
             static_cast<int>(nycdesk::protocol::FileRejectReason::Busy));
  }
  CHECK(MessagesOfKind(channel, FileMessageKind::Accept).empty());
  // 正对照：不同名的 offer 仍然能并行接收。
  DeliverOffer(session, MakeOffer("other-1", "other.bin", 4096, "client_to_host"));
  CHECK_EQ(MessagesOfKind(channel, FileMessageKind::Accept).size(), static_cast<std::size_t>(1));
}

// S-08（交互式）：两条同名挂起 offer 依次接受时，第二条必须 Busy 并回报结果。
TEST(file_channel_accept_same_name_offer_is_busy) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = false;
  nycdesk::test::ScratchDirectory dir("file-channel-accept-same-name");
  CHECK(dir.ok);
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);
  std::vector<nycdesk::session::FileReceiveResult> results;
  session.set_receive_result_sink([&](const nycdesk::session::FileReceiveResult& result) {
    results.push_back(result);
  });
  session.set_offer_sink([](const nycdesk::protocol::FileOffer&) {});
  for (const char* id : {"dup-1", "dup-2"}) {
    DeliverOffer(session, MakeOffer(id, "dup.bin", 16, "host_to_client"));
  }
  CHECK(session.AcceptOffer("dup-1", dir.utf8()));
  CHECK(!session.AcceptOffer("dup-2", dir.utf8()));
  CHECK_EQ(results.size(), static_cast<std::size_t>(1));
  if (!results.empty()) {
    CHECK(!results[0].ok);
    CHECK_EQ(results[0].transfer_id, std::string("dup-2"));
    CHECK(results[0].error.find("busy") != std::string::npos);
  }
  const std::vector<std::string> rejects = MessagesOfKind(channel, FileMessageKind::Reject);
  CHECK_EQ(rejects.size(), static_cast<std::size_t>(1));
  if (!rejects.empty()) {
    nycdesk::protocol::FileReject reject{};
    CHECK(nycdesk::protocol::DecodeFileReject(rejects[0], &reject));
    CHECK_EQ(reject.transfer_id, std::string("dup-2"));
    CHECK_EQ(static_cast<int>(reject.reason),
             static_cast<int>(nycdesk::protocol::FileRejectReason::Busy));
  }
}

// S-13：任务表必须有上限（长会话里对端不断发新 transfer_id 不能无限增长）。
TEST(file_channel_task_table_is_bounded) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);
  const std::size_t total = nycdesk::session::kFileChannelMaxRetainedTasks + 20;
  for (std::size_t i = 0; i < total; ++i) {
    Deliver(session, nycdesk::protocol::EncodeFileTaskStatus(MakeTaskStatus(
                         "task-" + std::to_string(i), "f.bin", FileTaskState::Done, 1, 1)));
  }
  const std::vector<FileTask> tasks = session.Tasks();
  CHECK(tasks.size() <= nycdesk::session::kFileChannelMaxRetainedTasks);
  bool newest_present = false;
  for (const FileTask& task : tasks) {
    if (task.transfer_id == "task-" + std::to_string(total - 1)) {
      newest_present = true;
    }
  }
  CHECK(newest_present);

  // 对端持续发 Active 状态（没有终态可淘汰）也不能把任务表撑过上限。
  for (std::size_t i = 0; i < total + 100; ++i) {
    Deliver(session, nycdesk::protocol::EncodeFileTaskStatus(MakeTaskStatus(
                         "active-" + std::to_string(i), "f.bin", FileTaskState::Active, 0, 1)));
  }
  CHECK(session.Tasks().size() <= nycdesk::session::kFileChannelMaxRetainedTasks);
}

// S-13：接收结果按 transfer_id 归属，同名任务不能把 Done 记到另一条上。
TEST(file_channel_receive_result_attributed_by_transfer_id) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  nycdesk::test::ScratchDirectory dir("file-channel-attribution");
  CHECK(dir.ok);
  policy.directory = dir.utf8();
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  Deliver(session, nycdesk::protocol::EncodeFileTaskStatus(
                       MakeTaskStatus("aaa-ghost", "same.bin", FileTaskState::Active, 0, 5)));

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(5, 0x33);
  nycdesk::crypto::Sha256Hasher hasher;
  hasher.Update(nycdesk::MakeSpan(bytes.data(), bytes.size()));
  const auto digest = hasher.Finish();
  nycdesk::protocol::FileOffer offer = MakeOffer("zzz-real", "same.bin", bytes.size(), "client_to_host");
  offer.sha256.assign(digest.begin(), digest.end());
  DeliverOffer(session, offer);
  DeliverChunk(session, offer.transfer_id, 0, bytes);

  nycdesk::protocol::FileDone done{};
  done.transfer_id = offer.transfer_id;
  done.size = bytes.size();
  done.sha256.assign(digest.begin(), digest.end());
  done.ok = true;
  Deliver(session, nycdesk::protocol::EncodeFileDone(done));

  bool real_done = false;
  bool ghost_still_active = false;
  for (const FileTask& task : session.Tasks()) {
    if (task.transfer_id == "zzz-real") {
      real_done = task.state == FileTaskState::Done;
    }
    if (task.transfer_id == "aaa-ghost") {
      ghost_still_active = task.state == FileTaskState::Active;
    }
  }
  CHECK(real_done);
  CHECK(ghost_still_active);
}

TEST(file_channel_pause_stops_chunks) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  nycdesk::test::ScratchDirectory dir("file-channel-pause");
  CHECK(dir.ok);
  const fs::path source = dir.root / "big.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(512u * 1024u, 11));
  CHECK(IsOk(session.Offer(source.u8string(), FileDirection::ClientToHost)));

  // 先喂一条 accept 把窗口打开，再泵一次：应当有块出去。
  const std::vector<std::string> offers = MessagesOfKind(channel, FileMessageKind::Offer);
  CHECK_EQ(offers.size(), static_cast<std::size_t>(1));
  nycdesk::protocol::FileOffer offer{};
  CHECK(nycdesk::protocol::DecodeFileOffer(offers[0], &offer));
  nycdesk::protocol::FileAccept accept{};
  accept.transfer_id = offer.transfer_id;
  accept.resume_from = 0;
  // 窗口刻意小于文件：否则一次 Pump 就把整份发完，暂停/继续就没有可观察的差别。
  accept.window_bytes = 128u * 1024u;
  nycdesk::json::Value accept_root;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileAccept(accept), &accept_root)));
  session.OnMessage(nycdesk::protocol::EncodeFileAccept(accept), accept_root);
  session.Pump();
  const std::size_t chunks_before = MessagesOfKind(channel, FileMessageKind::Chunk).size();
  CHECK(chunks_before > 0);

  CHECK(session.Pause(offer.transfer_id));
  channel.messages.clear();
  session.Pump();
  session.Pump();
  // 暂停之后一个块都不许再出去（接收端的窗口仍然开着，所以这不是"没信用"）。
  CHECK_EQ(MessagesOfKind(channel, FileMessageKind::Chunk).size(), static_cast<std::size_t>(0));

  // 暂停超过 Streaming 超时后再继续：不能把恢复的第一拍当成超时取消。
  clock.AdvanceMs(nycdesk::session::kFileStreamTimeoutMs + 1000u);
  CHECK(session.Resume(offer.transfer_id));
  // 接收端在暂停期间照常发信用（它不知道发送端停了），继续之后必须能接着发。
  accept.resume_from = 128u * 1024u;
  accept.window_bytes = 128u * 1024u;
  nycdesk::json::Value accept_root2;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileAccept(accept), &accept_root2)));
  session.OnMessage(nycdesk::protocol::EncodeFileAccept(accept), accept_root2);
  session.Pump();
  CHECK(MessagesOfKind(channel, FileMessageKind::Chunk).size() > 0);
  CHECK(MessagesOfKind(channel, FileMessageKind::Cancel).empty());
}

// 任务表里的每一条都必须带着自己的 transfer_id。
//
// 这条用例守的是一个真实缺陷（NYCD-328 阶段三）：`UpsertTask` 只往 map 里插键，
// 没把键写回 `FileTask::transfer_id`，于是任务表里每一条的 id 都是空串 ——
// 状态消息发出去没有 id，对端建出不可寻址的幽灵任务，暂停/取消按 id 全部落空。
// 而它**不会**让任何既有用例变红：单任务 E2E 里所有空 id 都塌成同一个 UI id，
// 进度条照样动，只有"点暂停没反应"这一条症状。
TEST(file_channel_task_carries_its_transfer_id) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  nycdesk::test::ScratchDirectory dir("file-channel-task-id");
  CHECK(dir.ok);
  const fs::path source = dir.root / "a.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(4096, 3));
  CHECK(IsOk(session.Offer(source.u8string(), FileDirection::ClientToHost)));

  const std::vector<FileTask> tasks = session.Tasks();
  CHECK_EQ(tasks.size(), static_cast<std::size_t>(1));
  CHECK(!tasks[0].transfer_id.empty());
  // 上层（UI / CLI）手上只有任务表里的这个 id，按它暂停必须真的找得到发送槽。
  CHECK(session.Pause(tasks[0].transfer_id));
  CHECK(session.Resume(tasks[0].transfer_id));
}

TEST(file_channel_resume_uses_part_size) {
  // 接收端：.part 里已有 1000 字节时，accept.resume_from 必须是 1000（不是 offer 里说的 0）。
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  nycdesk::test::ScratchDirectory dir("file-channel-resume");
  CHECK(dir.ok);
  policy.directory = dir.utf8();
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(4000, 5);
  const nycdesk::protocol::FileOffer offer =
      MakeOffer("resume-1", "resume.bin", bytes.size(), "client_to_host");
  DeliverOffer(session, offer);

  // 先写 1000 字节进 .part（模拟上一次断链留下的进度）。
  const fs::path part = dir.root / "resume.bin.part";
  nycdesk_test::WriteBytes(part, std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + 1000));

  // 再发一次同样的 offer（续传路径）：接收端必须从 .part 的实际长度开始。
  channel.messages.clear();
  DeliverOffer(session, offer);
  const std::vector<std::string> accepts = MessagesOfKind(channel, FileMessageKind::Accept);
  CHECK_EQ(accepts.size(), static_cast<std::size_t>(1));
  if (!accepts.empty()) {
    nycdesk::protocol::FileAccept accept{};
    CHECK(nycdesk::protocol::DecodeFileAccept(accepts[0], &accept));
    CHECK_EQ(accept.resume_from, static_cast<std::uint64_t>(1000));
  }
}

// ---------------------------------------------------------------------------
// 端到端：真回环 socket，双向各传一份文件
// ---------------------------------------------------------------------------

TEST(file_channel_e2e_bidirectional) {
  nycdesk::test::ScratchDirectory dir("file-channel-e2e");
  CHECK(dir.ok);
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  fs::create_directories(host_recv);
  fs::create_directories(client_recv);

  const std::vector<std::uint8_t> upload = nycdesk_test::BytePattern(300u * 1024u, 13);
  const std::vector<std::uint8_t> download = nycdesk_test::BytePattern(220u * 1024u, 29);
  const fs::path upload_path = dir.root / "upload.bin";
  const fs::path download_path = dir.root / "download.bin";
  nycdesk_test::WriteBytes(upload_path, upload);
  nycdesk_test::WriteBytes(download_path, download);

  FileChannelServerConfig server_config = LoopbackServerConfig();
  FileChannelServer server;
  CHECK(IsOk(server.Open(server_config)));
  CHECK(server.port() != 0);

  FileReceivePolicy host_policy;
  host_policy.enabled = true;
  host_policy.directory = host_recv.u8string();
  const std::string token = server.BeginSession(host_policy, nullptr);
  CHECK_EQ(token.size(), static_cast<std::size_t>(64));

  FileChannelClient client;
  CHECK(StartConnectedFileClient(client, server.port(), token, client_recv.u8string()));
  CHECK(client.connected());

  // 手机 → 电脑（client_to_host）
  CHECK(IsOk(client.Offer(upload_path.u8string())));
  const fs::path uploaded = host_recv / "upload.bin";
  CHECK(WaitUntil([&]() { return fs::exists(uploaded); }, 10000));
  CHECK_EQ(nycdesk_test::ReadBytes(uploaded), upload);

  // 电脑 → 手机（host_to_client）：宿主侧由会话线程投递请求
  CHECK(server.RequestSend(download_path.u8string(), 0));
  const fs::path downloaded = client_recv / "download.bin";
  CHECK(WaitUntil([&]() { return fs::exists(downloaded); }, 10000));
  CHECK_EQ(nycdesk_test::ReadBytes(downloaded), download);

  // 任务表在两端都留下了记录（界面据此显示"已完成"）。
  CHECK(WaitUntil([&]() {
          for (const FileTask& task : client.Tasks()) {
            if (task.name == "download.bin" && task.state == FileTaskState::Done) {
              return true;
            }
          }
          return false;
        },
        5000));

  client.Stop();
  server.EndSession();
  server.Close();
}

TEST(file_channel_e2e_rejects_bad_token) {
  nycdesk::test::ScratchDirectory dir("file-channel-badtoken");
  CHECK(dir.ok);
  FileChannelServerConfig server_config = LoopbackServerConfig();
  FileChannelServer server;
  CHECK(IsOk(server.Open(server_config)));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = dir.utf8();
  CHECK(!server.BeginSession(policy, nullptr).empty());

  FileChannelClientConfig client_config =
      MakeLoopbackFileClientConfig(server.port(), std::string(64, 'a'), dir.utf8());
  client_config.connect_timeout_ms = 3000;
  FileChannelClient client;
  CHECK(IsOk(client.Start(client_config)));
  // 必须**明确失败**（拿到 ready.ok=false），而不是连上之后什么都不发生。
  CHECK(WaitUntil([&]() { return client.failed(); }, 5000));
  CHECK(!client.connected());
  CHECK(!client.error().empty());
  client.Stop();
  server.EndSession();
  server.Close();
}

// S-01：EndSession 必须关掉当前文件通道连接、作废未消费令牌，下一场会话不能 BUSY。
TEST(file_channel_server_end_session_closes_connection_and_clears_busy) {
  nycdesk::test::ScratchDirectory dir("file-channel-end-session");
  CHECK(dir.ok);
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  fs::create_directories(host_recv);
  fs::create_directories(client_recv);

  FileChannelServer server;
  CHECK(IsOk(server.Open(LoopbackServerConfig())));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = host_recv.u8string();
  const std::string token1 = server.BeginSession(policy, nullptr);
  CHECK_EQ(token1.size(), static_cast<std::size_t>(64));
  FileChannelClient client1;
  CHECK(StartConnectedFileClient(client1, server.port(), token1, client_recv.u8string()));
  CHECK(server.connected());

  server.EndSession();
  CHECK(!server.connected());
  CHECK(WaitUntil([&]() { return !client1.connected(); }, 5000));

  const std::string token2 = server.BeginSession(policy, nullptr);
  CHECK(!token2.empty());
  const std::string token3 = server.BeginSession(policy, nullptr);
  CHECK(!token3.empty());
  CHECK(token2 != token3);
  CHECK(StaleTokenRejected(server.port(), token2, client_recv.u8string()));

  FileChannelClient client2;
  CHECK(StartConnectedFileClient(client2, server.port(), token3, client_recv.u8string()));
  CHECK(SendPatternFile(client2, dir.root / "after-end.bin", host_recv / "after-end.bin",
                        64u * 1024u, 0x19));

  client1.Stop();
  client2.Stop();
  server.EndSession();
  server.Close();
}

// S-01：BeginSession 先 RevokeAll 并踢掉上一场连接；旧令牌/旧连接不能跨会话存活。
TEST(file_channel_begin_session_revokes_previous_token_and_connection) {
  nycdesk::test::ScratchDirectory dir("file-channel-begin-session");
  CHECK(dir.ok);
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  fs::create_directories(host_recv);
  fs::create_directories(client_recv);

  FileChannelServer server;
  CHECK(IsOk(server.Open(LoopbackServerConfig())));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = host_recv.u8string();
  const std::string token1 = server.BeginSession(policy, nullptr);
  const std::string token2 = server.BeginSession(policy, nullptr);
  CHECK(!token1.empty());
  CHECK(!token2.empty());
  CHECK(token1 != token2);

  CHECK(StaleTokenRejected(server.port(), token1, client_recv.u8string()));

  FileChannelClient client2;
  CHECK(StartConnectedFileClient(client2, server.port(), token2, client_recv.u8string()));
  const std::string token3 = server.BeginSession(policy, nullptr);
  CHECK(!token3.empty());
  CHECK(!server.connected());
  CHECK(WaitUntil([&]() { return !client2.connected(); }, 5000));

  FileChannelClient client3;
  CHECK(StartConnectedFileClient(client3, server.port(), token3, client_recv.u8string()));
  CHECK(server.connected());

  client2.Stop();
  client3.Stop();
  server.EndSession();
  server.Close();
}

// S-06：本地取消接收端必须发 file_cancel，发送端立刻进入终态而不是永久挂 Active。
TEST(file_channel_local_cancel_notifies_sender) {
  nycdesk::test::ScratchDirectory dir("file-channel-local-cancel");
  CHECK(dir.ok);
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  fs::create_directories(host_recv);
  fs::create_directories(client_recv);

  FileChannelServer server;
  CHECK(IsOk(server.Open(LoopbackServerConfig())));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = host_recv.u8string();
  const std::string token = server.BeginSession(policy, nullptr);

  struct SendCapture {
    std::mutex mutex;
    bool done{false};
    FileSendResult result;
  };
  auto capture = std::make_shared<SendCapture>();
  FileChannelClient client;
  client.set_send_result_sink([capture](const FileSendResult& result) {
    std::lock_guard<std::mutex> lock(capture->mutex);
    capture->result = result;
    capture->done = true;
  });
  CHECK(StartConnectedFileClient(client, server.port(), token, client_recv.u8string()));
  client.set_rate_limit(512u * 1024u);

  const fs::path source = dir.root / "cancel.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(16u * 1024u * 1024u, 0x37));
  CHECK(IsOk(client.Offer(source.u8string())));
  std::string transfer_id;
  CHECK(WaitUntil(
      [&]() {
        for (const FileTask& task : server.Tasks()) {
          if (task.name == "cancel.bin" && !task.transfer_id.empty() &&
              (task.state == FileTaskState::Pending || task.state == FileTaskState::Active)) {
            transfer_id = task.transfer_id;
            return true;
          }
        }
        return false;
      },
      5000));
  CHECK(!transfer_id.empty());
  CHECK(server.Cancel(transfer_id));
  CHECK(WaitUntil(
      [&]() {
        std::lock_guard<std::mutex> lock(capture->mutex);
        return capture->done;
      },
      5000));
  {
    std::lock_guard<std::mutex> lock(capture->mutex);
    CHECK(!capture->result.ok);
    CHECK(capture->result.error.find("peer_cancel") != std::string::npos);
  }
  CHECK(!fs::exists(host_recv / "cancel.bin.part"));
  client.Stop();
  server.EndSession();
  server.Close();
}

// S-17：文件通道解码失败必须计数并留下可检索日志，不能静默丢帧。
TEST(file_channel_dropped_messages_are_counted) {
  nycdesk::FakeClock clock;
  RecordingChannel channel;
  FileReceivePolicy policy;
  policy.enabled = true;
  FileChannelSession session(channel, clock, policy, 4, nycdesk::session::kFileMaxBytes);
  const std::string bad_offer =
      R"({"transfer_id":"t1","direction":"client_to_host","name":"secret.txt"})";
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(bad_offer, &root)));
  CHECK_EQ(static_cast<int>(nycdesk::protocol::ClassifyFileMessage(root)),
           static_cast<int>(FileMessageKind::Offer));
  session.OnMessage(bad_offer, root);
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(1));
  nycdesk::json::Value other;
  CHECK(IsOk(nycdesk::json::Parse(R"({"hello":"world"})", &other)));
  session.OnMessage(R"({"hello":"world"})", other);
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(2));
}

// S-02：文件通道工作线程并发投递 offer 与会话线程 accept 同时发生，不能破坏桥内状态。
TEST(file_channel_bridge_concurrent_offers_and_accept) {
  nycdesk::test::ScratchDirectory dir("file-channel-bridge-concurrent");
  CHECK(dir.ok);
  const fs::path recv_dir = dir.root / "client_recv";
  fs::create_directories(recv_dir);

  FileChannelServer server;
  CHECK(IsOk(server.Open(LoopbackServerConfig())));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = dir.root.u8string();
  const std::string token = server.BeginSession(policy, nullptr);

  nycdesk::SteadyClock clock;
  RecordingChannel channel;
  nycdesk::session::PeerSessionConfig session_config;
  session_config.local_role = nycdesk::protocol::Role::Client;
  session_config.auto_active = true;
  nycdesk::session::PeerSession session(channel, clock, session_config);
  nycdesk::session::FileTransferBridge bridge("host");
  const std::string recv_dir_text = recv_dir.u8string();
  std::atomic<int> received{0};
  std::atomic<int> failed{0};
  bridge.set_event_sink([&](const nycdesk::session::FileTransferBridge::Event& event) {
    if (event.kind == nycdesk::session::FileTransferBridge::EventKind::kIncoming) {
      (void)bridge.RequestAccept(event.id, recv_dir_text);
    } else if (event.kind == nycdesk::session::FileTransferBridge::EventKind::kResult &&
               !event.outgoing) {
      if (event.outcome == nycdesk::session::FileTransferBridge::Outcome::kReceived) {
        received.fetch_add(1);
      } else {
        failed.fetch_add(1);
      }
    }
  });
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = server.port();
  // 本用例验的是桥的并发状态机，不是工厂的 pin 判据；明文回环服务器没有 TLS 身份，
  // 所以这里直接给一份明文配置（生产工厂对空 pin 一律拒绝，见 file_channel_factory_requires_pinned_tls）。
  bridge.set_file_channel_factory(
      [endpoint](const nycdesk::protocol::FileChannel& announce,
                 nycdesk::session::FileChannelClientConfig* out) {
        if (out == nullptr || !announce.available || announce.port == 0 || announce.token.empty()) {
          return false;
        }
        out->host = endpoint.host;
        out->port = announce.port;
        out->tls.enabled = false;
        out->token = announce.token;
        out->policy.enabled = false;
        out->max_tasks = announce.max_tasks == 0 ? nycdesk::session::kFileChannelMaxTasks
                                                 : announce.max_tasks;
        out->max_bytes = announce.max_bytes == 0 ? nycdesk::session::kFileMaxBytes
                                                 : announce.max_bytes;
        return true;
      });
  bridge.Attach(session, channel, clock);
  nycdesk::protocol::FileChannel announce{};
  announce.available = true;
  announce.port = server.port();
  announce.token = token;
  announce.max_tasks = 4;
  announce.max_bytes = nycdesk::session::kFileMaxBytes;
  bridge.OnFileChannel(announce);
  CHECK(WaitUntil(
      [&]() {
        bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
        return bridge.file_channel_active();
      },
      5000));
  CHECK(bridge.file_channel_active());

  const int kRounds = 3;
  const int kBatch = 4;
  for (int round = 0; round < kRounds; ++round) {
    for (int index = 0; index < kBatch; ++index) {
      const std::string name =
          "bridge-" + std::to_string(round) + "-" + std::to_string(index) + ".bin";
      const fs::path source = dir.root / name;
      nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(32u * 1024u, round * 7 + index));
      CHECK(server.RequestSend(source.u8string(), 0));
    }
    const int expected = (round + 1) * kBatch;
    CHECK(WaitUntil(
        [&]() {
          bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
          if (received.load() < expected) {
            return false;
          }
          int done = 0;
          for (const FileTask& task : server.Tasks()) {
            if (task.name.rfind("bridge-", 0) == 0 && task.state == FileTaskState::Done) {
              ++done;
            }
          }
          return done >= expected;
        },
        15000));
    CHECK_EQ(received.load(), expected);
  }
  CHECK_EQ(failed.load(), 0);
  for (int round = 0; round < kRounds; ++round) {
    for (int index = 0; index < kBatch; ++index) {
      const std::string name =
          "bridge-" + std::to_string(round) + "-" + std::to_string(index) + ".bin";
      CHECK(fs::exists(recv_dir / name));
    }
  }
  bridge.Shutdown("test done");
  server.EndSession();
  server.Close();
}

// 空 pin 会话不得拨独立文件通道（NYCD-359 F-03 的 native 对称收口）。
TEST(file_channel_factory_requires_pinned_tls) {
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = 7813;
  nycdesk::protocol::FileChannel announce{};
  announce.available = true;
  announce.port = 7813;
  announce.token = std::string(64, 'a');
  announce.max_tasks = 4;
  announce.max_bytes = nycdesk::session::kFileMaxBytes;

  nycdesk::transport::SessionTlsConfig unpinned;
  unpinned.enabled = true;
  unpinned.srp_authenticates = true;  // 会话由 SRP 认身份，但文件通道没有 SRP
  nycdesk::session::FileChannelClientConfig config;
  CHECK(!nycdesk::session::MakeFileChannelFactory(endpoint, unpinned)(announce, &config));

  nycdesk::transport::SessionTlsConfig plaintext;
  plaintext.enabled = false;
  CHECK(!nycdesk::session::MakeFileChannelFactory(endpoint, plaintext)(announce, &config));

  nycdesk::transport::SessionTlsConfig pinned;
  pinned.enabled = true;
  pinned.peer_spki_pin_sha256_hex = std::string(64, 'b');
  CHECK(nycdesk::session::MakeFileChannelFactory(endpoint, pinned)(announce, &config));
  CHECK(config.tls.peer_spki_pin_sha256_hex == pinned.peer_spki_pin_sha256_hex);
  CHECK(!config.tls.srp_authenticates);
  CHECK_EQ(config.port, 7813);

  // 直接构造的配置也过不了 Start 的守卫（TLS 开启 + 空 pin）。
  nycdesk::session::FileChannelClient client;
  nycdesk::session::FileChannelClientConfig bad = config;
  bad.tls.peer_spki_pin_sha256_hex.clear();
  CHECK(client.Start(bad) == Status::InvalidArgument);
}

// 跨机复制双向补齐（v1.28）：桥的 target_dir 上传与 file_get 下载。
//
// 上传：RequestSend(path, "sub") 的 offer 必须带 target_dir，宿主按它落到 <root>/sub；
// 下载：RequestGet 发 session.file_get，对端回 file_offer 时绑定到同一个请求 id，accept
// 后落到本机目录。两条都走真回环文件通道（不是 RecordingChannel 的「发出去就算到」）。
TEST(file_channel_bridge_target_dir_upload_and_file_get_download) {
  nycdesk::test::ScratchDirectory dir("file-channel-bridge-cross");
  CHECK(dir.ok);
  const fs::path root = dir.root / "browse";
  const fs::path target = root / "sub";
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  std::error_code error;
  fs::create_directories(target, error);
  fs::create_directories(host_recv, error);
  fs::create_directories(client_recv, error);

  const std::vector<std::uint8_t> upload_bytes = nycdesk_test::BytePattern(4096, 0x31);
  const fs::path upload_source = dir.root / "upload.bin";
  nycdesk_test::WriteBytes(upload_source, upload_bytes);
  const std::vector<std::uint8_t> download_bytes = nycdesk_test::BytePattern(8192, 0x52);
  const fs::path download_source = target / "remote.bin";
  nycdesk_test::WriteBytes(download_source, download_bytes);

  FileChannelServer server;
  CHECK(IsOk(server.Open(LoopbackServerConfig())));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = host_recv.u8string();
  const std::string target_text = target.u8string();
  auto resolve_target = [&target_text](const std::string& request, std::string* absolute,
                                       nycdesk::protocol::FileRejectReason*, std::string*) {
    if (request == "sub") {
      *absolute = target_text;
      return true;
    }
    return false;
  };
  const std::string token = server.BeginSession(policy, resolve_target);

  nycdesk::SteadyClock clock;
  RecordingChannel channel;
  nycdesk::session::PeerSessionConfig session_config;
  session_config.local_role = nycdesk::protocol::Role::Client;
  session_config.auto_active = true;
  nycdesk::session::PeerSession session(channel, clock, session_config);
  nycdesk::session::FileTransferBridge bridge("host");
  std::atomic<int> sent{0};
  std::atomic<int> received{0};
  std::atomic<int> failed{0};
  const std::string client_recv_text = client_recv.u8string();
  bridge.set_event_sink([&](const nycdesk::session::FileTransferBridge::Event& event) {
    if (event.kind == nycdesk::session::FileTransferBridge::EventKind::kIncoming) {
      (void)bridge.RequestAccept(event.id, client_recv_text);
    } else if (event.kind == nycdesk::session::FileTransferBridge::EventKind::kResult) {
      if (event.outcome == nycdesk::session::FileTransferBridge::Outcome::kSent) {
        sent.fetch_add(1);
      } else if (event.outcome == nycdesk::session::FileTransferBridge::Outcome::kReceived) {
        received.fetch_add(1);
      } else {
        failed.fetch_add(1);
      }
    }
  });
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = server.port();
  bridge.set_file_channel_factory(
      [endpoint](const nycdesk::protocol::FileChannel& announce,
                 nycdesk::session::FileChannelClientConfig* out) {
        if (out == nullptr || !announce.available || announce.port == 0 || announce.token.empty()) {
          return false;
        }
        out->host = endpoint.host;
        out->port = announce.port;
        out->tls.enabled = false;
        out->token = announce.token;
        out->policy.enabled = false;
        out->max_tasks = announce.max_tasks == 0 ? nycdesk::session::kFileChannelMaxTasks
                                                 : announce.max_tasks;
        out->max_bytes = announce.max_bytes == 0 ? nycdesk::session::kFileMaxBytes
                                                 : announce.max_bytes;
        return true;
      });
  bridge.Attach(session, channel, clock);
  nycdesk::protocol::FileChannel announce{};
  announce.available = true;
  announce.port = server.port();
  announce.token = token;
  announce.max_tasks = 4;
  announce.max_bytes = nycdesk::session::kFileMaxBytes;
  bridge.OnFileChannel(announce);
  CHECK(WaitUntil(
      [&]() {
        bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
        return bridge.file_channel_active();
      },
      5000));
  CHECK(bridge.file_channel_active());

  const std::uint32_t upload_id = bridge.RequestSend(upload_source.u8string(), "sub");
  CHECK(upload_id != nycdesk::session::FileTransferBridge::kNoTransferId);
  CHECK(WaitUntil(
      [&]() {
        bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
        return sent.load() == 1;
      },
      10000));
  CHECK_EQ(failed.load(), 0);
  CHECK(fs::exists(target / "upload.bin"));
  CHECK(nycdesk_test::ReadBytes(target / "upload.bin") == upload_bytes);
  CHECK(!fs::exists(host_recv / "upload.bin"));

  const std::uint32_t get_id = bridge.RequestGet("sub/remote.bin", 0);
  CHECK(get_id != nycdesk::session::FileTransferBridge::kNoTransferId);
  CHECK(WaitUntil(
      [&]() {
        bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
        for (const std::vector<std::uint8_t>& raw : channel.messages) {
          const std::string text(raw.begin(), raw.end());
          nycdesk::json::Value root_json;
          if (IsOk(nycdesk::json::Parse(text, &root_json)) &&
              nycdesk::protocol::ClassifyFileBrowseMessage(root_json) ==
                  nycdesk::protocol::FileBrowseKind::GetRequest) {
            return true;
          }
        }
        return false;
      },
      5000));
  CHECK(server.RequestSend(download_source.u8string(), 0));
  CHECK(WaitUntil(
      [&]() {
        bridge.Pump(nycdesk::session::FileTransferBridge::kPumpBudgetUs);
        return received.load() == 1;
      },
      10000));
  CHECK_EQ(failed.load(), 0);
  CHECK(fs::exists(client_recv / "remote.bin"));
  CHECK(nycdesk_test::ReadBytes(client_recv / "remote.bin") == download_bytes);
  bridge.Shutdown("test done");
  server.EndSession();
  server.Close();
}
