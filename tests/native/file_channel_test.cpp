// 独立文件通道（schema_rev 33，NYCD-328）单测。
//
// 分两层：
//   1. 纯逻辑（令牌一次性/过期、任务表、续传起点、暂停、并行上限、状态消息的判别）；
//   2. 一条**真回环 socket** 的端到端：宿主监听 + 主控端拨号，双向各传一份文件并比对字节。
//
// 为什么第 2 层必须存在：第 1 层用 RecordingChannel 时，"消息发出去"就等于"对端收到了"，
// 而这条功能最贵的失败恰恰在两者之间（令牌没被消费、hello 没到、ready 没写出去就断链）。
// 回环用例把"两端真的用同一份协议说话"变成断言。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "fs_test_support.hpp"
#include "byte_pattern.hpp"
#include "file_io.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/file_transfer.hpp"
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
using nycdesk::session::FileTask;
using nycdesk::session::ReadFileTaskJournal;
using nycdesk::session::WriteFileTaskJournal;
using nycdesk_test::RecordingChannel;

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

bool WaitFor(const std::function<bool()>& predicate, std::uint32_t timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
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

  CHECK(session.Resume(offer.transfer_id));
  // 接收端在暂停期间照常发信用（它不知道发送端停了），继续之后必须能接着发。
  accept.resume_from = 128u * 1024u;
  accept.window_bytes = 128u * 1024u;
  nycdesk::json::Value accept_root2;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileAccept(accept), &accept_root2)));
  session.OnMessage(nycdesk::protocol::EncodeFileAccept(accept), accept_root2);
  session.Pump();
  CHECK(MessagesOfKind(channel, FileMessageKind::Chunk).size() > 0);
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
  nycdesk::protocol::FileOffer offer{};
  offer.transfer_id = "resume-1";
  offer.direction = "client_to_host";
  offer.name = "resume.bin";
  offer.size = bytes.size();
  std::vector<std::uint8_t> digest(32, 0);
  offer.sha256 = digest;
  offer.resume_from = 0;
  nycdesk::json::Value root;
  CHECK(IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeFileOffer(offer), &root)));
  session.OnMessage(nycdesk::protocol::EncodeFileOffer(offer), root);

  // 先写 1000 字节进 .part（模拟上一次断链留下的进度）。
  const fs::path part = dir.root / "resume.bin.part";
  nycdesk_test::WriteBytes(part, std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + 1000));

  // 再发一次同样的 offer（续传路径）：接收端必须从 .part 的实际长度开始。
  channel.messages.clear();
  session.OnMessage(nycdesk::protocol::EncodeFileOffer(offer), root);
  const std::vector<std::string> accepts = MessagesOfKind(channel, FileMessageKind::Accept);
  CHECK_EQ(accepts.size(), static_cast<std::size_t>(1));
  if (!accepts.empty()) {
    nycdesk::protocol::FileAccept accept{};
    CHECK(nycdesk::protocol::DecodeFileAccept(accepts[0], &accept));
    CHECK_EQ(accept.resume_from, static_cast<std::uint64_t>(1000));
  }
}

TEST(file_channel_journal_round_trip) {
  nycdesk::test::ScratchDirectory dir("file-channel-journal");
  CHECK(dir.ok);
  const std::string path = (dir.root / "tasks.json").u8string();
  std::vector<FileTask> tasks;
  FileTask task;
  task.transfer_id = "abc";
  task.direction = FileDirection::HostToClient;
  task.name = "x.bin";
  task.total = 100;
  task.transferred = 40;
  task.state = FileTaskState::Paused;
  task.sending = true;
  tasks.push_back(task);
  CHECK(WriteFileTaskJournal(path, tasks));
  const std::vector<FileTask> read = ReadFileTaskJournal(path);
  CHECK_EQ(read.size(), static_cast<std::size_t>(1));
  if (!read.empty()) {
    CHECK_EQ(read[0].transfer_id, std::string("abc"));
    CHECK_EQ(read[0].transferred, static_cast<std::uint64_t>(40));
    CHECK_EQ(static_cast<int>(read[0].state), static_cast<int>(FileTaskState::Paused));
    CHECK(read[0].sending);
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

  FileChannelServerConfig server_config;
  server_config.bind_addr = "127.0.0.1";
  server_config.port = 0;  // 内核分配：测试不猜端口、不和别的进程抢
  server_config.tls_identity = nullptr;  // 明文：回环用例不验 TLS（TLS 由 session_tls 的用例钉住）
  server_config.max_tasks = 4;
  FileChannelServer server;
  CHECK(IsOk(server.Open(server_config)));
  CHECK(server.port() != 0);

  FileReceivePolicy host_policy;
  host_policy.enabled = true;
  host_policy.directory = host_recv.u8string();
  const std::string token = server.BeginSession(host_policy, nullptr);
  CHECK_EQ(token.size(), static_cast<std::size_t>(64));

  FileChannelClientConfig client_config;
  client_config.host = "127.0.0.1";
  client_config.port = server.port();
  client_config.tls.enabled = false;
  client_config.token = token;
  client_config.policy.enabled = true;
  client_config.policy.directory = client_recv.u8string();
  FileChannelClient client;
  CHECK(IsOk(client.Start(client_config)));
  CHECK(WaitFor([&]() { return client.connected(); }, 5000));
  CHECK(client.connected());

  // 手机 → 电脑（client_to_host）
  CHECK(IsOk(client.Offer(upload_path.u8string())));
  const fs::path uploaded = host_recv / "upload.bin";
  CHECK(WaitFor([&]() { return fs::exists(uploaded); }, 10000));
  CHECK_EQ(nycdesk_test::ReadBytes(uploaded), upload);

  // 电脑 → 手机（host_to_client）：宿主侧由会话线程投递请求
  CHECK(server.RequestSend(download_path.u8string(), 0));
  const fs::path downloaded = client_recv / "download.bin";
  CHECK(WaitFor([&]() { return fs::exists(downloaded); }, 10000));
  CHECK_EQ(nycdesk_test::ReadBytes(downloaded), download);

  // 任务表在两端都留下了记录（界面据此显示"已完成"）。
  CHECK(WaitFor([&]() {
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
  FileChannelServerConfig server_config;
  server_config.bind_addr = "127.0.0.1";
  server_config.port = 0;
  server_config.tls_identity = nullptr;
  FileChannelServer server;
  CHECK(IsOk(server.Open(server_config)));
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = dir.utf8();
  CHECK(!server.BeginSession(policy, nullptr).empty());

  FileChannelClientConfig client_config;
  client_config.host = "127.0.0.1";
  client_config.port = server.port();
  client_config.tls.enabled = false;
  client_config.token = std::string(64, 'a');  // 伪造令牌
  client_config.connect_timeout_ms = 3000;
  FileChannelClient client;
  CHECK(IsOk(client.Start(client_config)));
  // 必须**明确失败**（拿到 ready.ok=false），而不是连上之后什么都不发生。
  CHECK(WaitFor([&]() { return client.failed(); }, 5000));
  CHECK(!client.connected());
  CHECK(!client.error().empty());
  client.Stop();
  server.EndSession();
  server.Close();
}
