// 文件互传核心单测：分块边界、CRC、sha256、取消、断点续传、重名后缀、磁盘满。
//
// 全部在内存里闭环：一个 CollectSink 收"已编码消息"，测试把它解回协议结构再喂给对端
// 状态机。不起网络、不 sleep，所以它能钉住"窗口/续传/删除 .part"这些纯逻辑。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "fs_test_support.hpp"
#include "byte_pattern.hpp"
#include "file_io.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/crc32c.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::protocol::FileMessageKind;
using nycdesk::session::FileReceivePolicy;
using nycdesk::session::FileReceiveResult;
using nycdesk::session::FileSendResult;
using nycdesk::session::FileTransferReceiver;
using nycdesk::session::FileTransferSender;
using nycdesk::session::PartFileSink;
using nycdesk::transport::MessageSink;
using nycdesk::transport::SendClass;

// 测试专用临时目录：名字带唯一后缀，析构时整棵树删掉（失败路径也一样）。
class TempDirectory {
 public:
  explicit TempDirectory(const char* tag) {
    static unsigned counter = 0;
    std::error_code error;
    path_ = fs::temp_directory_path(error) / "nycdesk-ft-tests" /
            (std::string(tag) + "-" + std::to_string(++counter) + "-" +
             std::to_string(static_cast<unsigned long long>(
                 std::chrono::steady_clock::now().time_since_epoch().count())));
    fs::create_directories(path_, error);
  }
  ~TempDirectory() {
    std::error_code error;
    fs::remove_all(path_, error);
  }
  TempDirectory(const TempDirectory&) = delete;
  TempDirectory& operator=(const TempDirectory&) = delete;

  const fs::path& path() const { return path_; }
  std::string string() const { return path_.u8string(); }

 private:
  fs::path path_;
};

class CollectSink final : public MessageSink {
 public:
  struct Item {
    SendClass cls;
    std::string body;
  };

  Status Send(SendClass cls, ByteSpan payload) override {
    items.push_back(Item{cls, std::string(reinterpret_cast<const char*>(payload.data),
                                          payload.size)});
    return Status::Ok;
  }

  // 夹具代表一条"快链路"：块大小不在这些用例的判据里（cancel/resume 只关心 offset 与
  // .part），而真实 sink 一定会报速率。不报速率的话发送端按最小块起步（1 KiB），
  // 「3 块 = 3x64 KB」这类断言就会变成 3 KiB —— 那是夹具假设变了，不是产品行为变了。
  std::uint64_t link_bytes_per_second() const override { return 256ull * 1024ull * 1024ull; }

  std::vector<Item> Take() {
    std::vector<Item> out = std::move(items);
    items.clear();
    return out;
  }

  std::vector<Item> items;
};

// 把一条消息解回协议结构并交给接收端。
void DeliverOneToReceiver(const CollectSink::Item& item, FileTransferReceiver& receiver) {
  nycdesk::json::Value root;
  if (!nycdesk::IsOk(nycdesk::json::Parse(item.body, &root))) {
    return;
  }
  switch (nycdesk::protocol::ClassifyFileMessage(root)) {
    case FileMessageKind::Offer: {
      nycdesk::protocol::FileOffer offer{};
      if (nycdesk::protocol::DecodeFileOffer(item.body, &offer)) {
        receiver.OnOffer(offer);
      }
      break;
    }
    case FileMessageKind::Chunk: {
      nycdesk::protocol::FileChunk chunk{};
      if (nycdesk::protocol::DecodeFileChunk(item.body, &chunk)) {
        receiver.OnChunk(chunk);
      }
      break;
    }
    case FileMessageKind::Done: {
      nycdesk::protocol::FileDone done{};
      if (nycdesk::protocol::DecodeFileDone(item.body, &done)) {
        receiver.OnDone(done);
      }
      break;
    }
    case FileMessageKind::Cancel: {
      nycdesk::protocol::FileCancel cancel{};
      if (nycdesk::protocol::DecodeFileCancel(item.body, &cancel)) {
        receiver.OnCancel(cancel);
      }
      break;
    }
    default:
      break;
  }
}

void DeliverToReceiver(std::vector<CollectSink::Item> items, FileTransferReceiver& receiver) {
  for (const CollectSink::Item& item : items) {
    DeliverOneToReceiver(item, receiver);
  }
}

void DeliverToSender(std::vector<CollectSink::Item> items, FileTransferSender& sender) {
  for (const CollectSink::Item& item : items) {
    nycdesk::json::Value root;
    if (!nycdesk::IsOk(nycdesk::json::Parse(item.body, &root))) {
      continue;
    }
    switch (nycdesk::protocol::ClassifyFileMessage(root)) {
      case FileMessageKind::Accept: {
        nycdesk::protocol::FileAccept accept{};
        if (nycdesk::protocol::DecodeFileAccept(item.body, &accept)) {
          sender.OnAccept(accept);
        }
        break;
      }
      case FileMessageKind::Reject: {
        nycdesk::protocol::FileReject reject{};
        if (nycdesk::protocol::DecodeFileReject(item.body, &reject)) {
          sender.OnReject(reject);
        }
        break;
      }
      case FileMessageKind::Cancel: {
        nycdesk::protocol::FileCancel cancel{};
        if (nycdesk::protocol::DecodeFileCancel(item.body, &cancel)) {
          sender.OnCancel(cancel);
        }
        break;
      }
      default:
        break;
    }
  }
}

struct TransferOutcome {
  FileSendResult send;
  FileReceiveResult receive;
  bool send_done{false};
  bool receive_done{false};
  std::uint64_t chunks_before_stop{0};
};

// 一次内存内的完整传输。stop_after_chunks >= 0 时在收到这么多块后**直接丢掉两端对象**
// （等价于发送进程被杀），用于断点续传用例。
TransferOutcome RunTransfer(const std::string& source, const std::string& directory,
                            std::unique_ptr<PartFileSink> sink, int stop_after_chunks) {
  FakeClock clock;
  CollectSink to_receiver;
  CollectSink to_sender;
  TransferOutcome outcome;
  {
    FileTransferSender sender(to_receiver, clock);
    FileReceivePolicy policy;
    policy.enabled = true;
    policy.directory = directory;
    FileTransferReceiver receiver(to_sender, clock, policy, std::move(sink));
    sender.set_result_handler([&outcome](const FileSendResult& result) {
      outcome.send = result;
      outcome.send_done = true;
    });
    receiver.set_result_handler([&outcome](const FileReceiveResult& result) {
      outcome.receive = result;
      outcome.receive_done = true;
    });
    if (!nycdesk::IsOk(sender.Offer(source, nycdesk::session::FileDirection::ClientToHost))) {
      outcome.send.error = "offer_failed";
      outcome.send_done = true;
      return outcome;
    }
    for (int iteration = 0; iteration < 200000; ++iteration) {
      (void)sender.Pump();
      // 按条投递：stop_after_chunks 要能停在"收了几块但还没收完"的那一刻。
      for (const CollectSink::Item& item : to_receiver.Take()) {
        DeliverOneToReceiver(item, receiver);
        if (stop_after_chunks >= 0 &&
            receiver.stats().chunks >= static_cast<std::uint64_t>(stop_after_chunks)) {
          outcome.chunks_before_stop = receiver.stats().chunks;
          return outcome;  // 两个对象在这里析构：.part 留在磁盘上，正是"进程被杀"的形态
        }
      }
      DeliverToSender(to_sender.Take(), sender);
      if (outcome.send_done && outcome.receive_done) {
        break;
      }
    }
  }
  return outcome;
}

// 只在写失败时返回 IoError 的落盘后端：磁盘满必须真的发生，而不是"填满真磁盘"。
class FailingSink final : public PartFileSink {
 public:
  explicit FailingSink(std::uint64_t fail_after) : fail_after_(fail_after) {}

  Status Open(const std::string& path, std::uint64_t* size) override {
    path_ = path;
    out_.open(fs::u8path(path), std::ios::binary | std::ios::out | std::ios::trunc);
    if (!out_.is_open()) {
      return Status::IoError;
    }
    if (size != nullptr) {
      *size = 0;
    }
    return Status::Ok;
  }

  Status Write(ByteSpan data) override {
    if (written_ >= fail_after_) {
      return Status::IoError;
    }
    if (!out_.is_open() || nycdesk::IsEmpty(data)) {
      return Status::IoError;
    }
    out_.write(reinterpret_cast<const char*>(data.data),
               static_cast<std::streamsize>(data.size));
    out_.flush();
    if (!out_) {
      return Status::IoError;
    }
    written_ += data.size;
    return Status::Ok;
  }

  void Close() override {
    if (out_.is_open()) {
      out_.flush();
      out_.close();
    }
  }

  void Remove(const std::string& path) override {
    Close();
    std::error_code error;
    fs::remove(fs::u8path(path), error);
  }

 private:
  std::uint64_t fail_after_;
  std::uint64_t written_{0};
  std::string path_;
  std::ofstream out_;
};

}  // namespace

TEST(crc32c_known_vectors) {
  // RFC 3720 附录 B.4 的检查值：CRC32C("123456789") = 0xE3069283。
  const std::string text = "123456789";
  const std::uint32_t value =
      nycdesk::Crc32c(MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  CHECK_EQ(value, static_cast<std::uint32_t>(0xE3069283u));
  CHECK_EQ(nycdesk::Crc32c(ByteSpan{}), static_cast<std::uint32_t>(0));
  const std::vector<std::uint8_t> zeros(1024, 0);
  CHECK_NE(nycdesk::Crc32c(MakeSpan(zeros.data(), zeros.size())), static_cast<std::uint32_t>(0));
}

TEST(file_transfer_unsafe_names_rejected) {
  CHECK(!nycdesk::session::IsSafeFileName(""));
  CHECK(!nycdesk::session::IsSafeFileName(".."));
  CHECK(!nycdesk::session::IsSafeFileName("../evil.exe"));
  CHECK(!nycdesk::session::IsSafeFileName("C:\\Windows\\evil.dll"));
  CHECK(!nycdesk::session::IsSafeFileName("a/b.txt"));
  CHECK(!nycdesk::session::IsSafeFileName("CON"));
  CHECK(!nycdesk::session::IsSafeFileName("con.txt"));
  CHECK(!nycdesk::session::IsSafeFileName("LPT9.log"));
  CHECK(!nycdesk::session::IsSafeFileName("trailing."));
  CHECK(!nycdesk::session::IsSafeFileName(std::string("nul\x01.bin", 8)));
  CHECK(nycdesk::session::IsSafeFileName("normal name (1).pdf"));
  CHECK(nycdesk::session::IsSafeFileName("中文文件名.txt"));
}

TEST(file_transfer_chunk_boundaries) {
  const std::size_t sizes[] = {0, 1, nycdesk::session::kFileChunkBytes,
                               nycdesk::session::kFileChunkBytes + 1};
  for (const std::size_t size : sizes) {
    TempDirectory temp("boundary");
    const fs::path source = temp.path() / "source.bin";
    const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(size, 0x21);
    nycdesk_test::WriteBytes(source, bytes);
    const std::string directory = temp.string() + "/recv";
    const TransferOutcome outcome =
        RunTransfer(source.u8string(), directory, nullptr, -1);
    CHECK(outcome.receive_done);
    CHECK(outcome.receive.ok);
    CHECK_EQ(outcome.receive.size, static_cast<std::uint64_t>(size));
    CHECK_EQ(nycdesk_test::ReadBytes(outcome.receive.path), bytes);
    CHECK_EQ(outcome.receive.resume_from, static_cast<std::uint64_t>(0));
  }
}

TEST(file_transfer_roundtrip_10mb) {
  TempDirectory temp("roundtrip");
  const fs::path source = temp.path() / "big.bin";
  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(10u * 1024u * 1024u + 7u, 0x5A);
  nycdesk_test::WriteBytes(source, bytes);
  const TransferOutcome outcome =
      RunTransfer(source.u8string(), temp.string() + "/recv", nullptr, -1);
  CHECK(outcome.receive_done);
  CHECK(outcome.receive.ok);
  CHECK_EQ(outcome.receive.size, static_cast<std::uint64_t>(bytes.size()));
  CHECK_EQ(nycdesk_test::ReadBytes(outcome.receive.path), bytes);
}

TEST(file_transfer_duplicate_name_suffix) {
  TempDirectory temp("duplicate");
  const fs::path source = temp.path() / "report.txt";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(1000, 0x11));
  const std::string directory = temp.string() + "/recv";
  const TransferOutcome first = RunTransfer(source.u8string(), directory, nullptr, -1);
  CHECK(first.receive.ok);
  const TransferOutcome second = RunTransfer(source.u8string(), directory, nullptr, -1);
  CHECK(second.receive.ok);
  CHECK(first.receive.path != second.receive.path);
  CHECK(second.receive.path.find("report (1).txt") != std::string::npos);
  CHECK(fs::exists(fs::u8path(first.receive.path)));
  CHECK(fs::exists(fs::u8path(second.receive.path)));
}

TEST(file_transfer_crc_mismatch_aborts_and_removes_part) {
  TempDirectory temp("crc");
  const std::string directory = temp.string() + "/recv";
  FakeClock clock;
  CollectSink to_receiver;
  CollectSink to_sender;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  FileReceiveResult result;
  bool done = false;
  receiver.set_result_handler([&](const FileReceiveResult& value) {
    result = value;
    done = true;
  });

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(100, 0x33);
  nycdesk::crypto::Sha256Hasher hasher;
  hasher.Update(MakeSpan(bytes.data(), bytes.size()));
  const auto digest = hasher.Finish();
  nycdesk::protocol::FileOffer offer{};
  offer.transfer_id = "crc-test";
  offer.direction = "client_to_host";
  offer.name = "crc.bin";
  offer.size = bytes.size();
  offer.sha256.assign(digest.begin(), digest.end());
  receiver.OnOffer(offer);
  CHECK(receiver.active());

  nycdesk::protocol::FileChunk chunk{};
  chunk.transfer_id = offer.transfer_id;
  chunk.offset = 0;
  chunk.data = bytes;
  chunk.crc32c = nycdesk::Crc32c(MakeSpan(bytes.data(), bytes.size())) + 1u;
  receiver.OnChunk(chunk);
  CHECK(done);
  CHECK(!result.ok);
  CHECK(result.error.find("crc32c mismatch") != std::string::npos);
  CHECK_EQ(receiver.stats().crc_errors, static_cast<std::uint64_t>(1));
  CHECK(!fs::exists(fs::u8path(directory + "/crc.bin.part")));
  // 接收端必须回一条 file_cancel（发送端据此停手，而不是继续往黑洞里发）。
  CHECK_EQ(to_sender.Take().size(), static_cast<std::size_t>(2));  // accept + cancel
}

TEST(file_transfer_sha256_mismatch_fails_done) {
  TempDirectory temp("sha");
  const std::string directory = temp.string() + "/recv";
  FakeClock clock;
  CollectSink to_sender;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  FileReceiveResult result;
  bool done = false;
  receiver.set_result_handler([&](const FileReceiveResult& value) {
    result = value;
    done = true;
  });

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(1000, 0x44);
  std::vector<std::uint8_t> wrong(32, 0xAB);
  nycdesk::protocol::FileOffer offer{};
  offer.transfer_id = "sha-test";
  offer.direction = "host_to_client";
  offer.name = "sha.bin";
  offer.size = bytes.size();
  offer.sha256 = wrong;
  receiver.OnOffer(offer);
  to_sender.Take();  // 先清掉 offer 触发的 file_accept

  nycdesk::protocol::FileChunk chunk{};
  chunk.transfer_id = offer.transfer_id;
  chunk.offset = 0;
  chunk.data = bytes;
  chunk.crc32c = nycdesk::Crc32c(MakeSpan(bytes.data(), bytes.size()));
  receiver.OnChunk(chunk);

  nycdesk::protocol::FileDone finish{};
  finish.transfer_id = offer.transfer_id;
  finish.size = bytes.size();
  finish.sha256 = wrong;
  finish.ok = true;
  receiver.OnDone(finish);
  CHECK(done);
  CHECK(!result.ok);
  CHECK_EQ(result.transfer_id, std::string("sha-test"));
  CHECK(result.error.find("sha256 mismatch") != std::string::npos);
  CHECK_EQ(receiver.stats().sha_errors, static_cast<std::uint64_t>(1));
  CHECK(!fs::exists(fs::u8path(directory + "/sha.bin.part")));
  CHECK(!fs::exists(fs::u8path(directory + "/sha.bin")));
  // 校验失败也必须立刻回执发送端：不回执会让它在 AwaitVerify 上空等 60s 超时。
  const std::vector<CollectSink::Item> replies = to_sender.Take();
  CHECK_EQ(replies.size(), static_cast<std::size_t>(1));
  nycdesk::protocol::FileCancel cancel{};
  CHECK(!replies.empty() && nycdesk::protocol::DecodeFileCancel(replies[0].body, &cancel));
  CHECK_EQ(cancel.transfer_id, std::string("sha-test"));
  CHECK(cancel.reason.find("sha256 mismatch") != std::string::npos);
}

TEST(file_transfer_local_cancel_notifies_sender) {
  TempDirectory temp("local-cancel");
  const fs::path source = temp.path() / "local-cancel.bin";
  nycdesk_test::WriteBytes(
      source, nycdesk_test::BytePattern(nycdesk::session::kFileWindowBytes +
                                            nycdesk::session::kFileChunkBytes * 2u,
                                        0x51));
  const std::string directory = temp.string() + "/recv";
  FakeClock clock;
  CollectSink to_receiver;
  CollectSink to_sender;
  FileTransferSender sender(to_receiver, clock);
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  bool send_done = false;
  bool receive_done = false;
  FileSendResult send_result;
  FileReceiveResult receive_result;
  sender.set_result_handler([&](const FileSendResult& value) {
    send_result = value;
    send_done = true;
  });
  receiver.set_result_handler([&](const FileReceiveResult& value) {
    receive_result = value;
    receive_done = true;
  });
  CHECK(nycdesk::IsOk(
      sender.Offer(source.u8string(), nycdesk::session::FileDirection::ClientToHost)));
  DeliverToReceiver(to_receiver.Take(), receiver);
  DeliverToSender(to_sender.Take(), sender);
  CHECK(nycdesk::IsOk(sender.Pump()));
  DeliverToReceiver(to_receiver.Take(), receiver);
  CHECK(receiver.stats().chunks > 0);
  const std::string part = directory + "/local-cancel.bin.part";
  CHECK(fs::exists(fs::u8path(part)));
  to_sender.Take();

  receiver.CancelLocal("user cancelled");
  CHECK(receive_done);
  CHECK(!receive_result.ok);
  CHECK(receive_result.error.find("cancelled:user cancelled") != std::string::npos);
  CHECK(!fs::exists(fs::u8path(part)));

  const std::vector<CollectSink::Item> replies = to_sender.Take();
  nycdesk::protocol::FileCancel cancel{};
  bool saw_cancel = false;
  for (const CollectSink::Item& item : replies) {
    if (nycdesk::protocol::DecodeFileCancel(item.body, &cancel) &&
        cancel.reason == "user cancelled") {
      saw_cancel = true;
    }
  }
  CHECK(saw_cancel);
  DeliverToSender(replies, sender);
  CHECK(send_done);
  CHECK(!send_result.ok);
  CHECK(send_result.error.find("peer_cancel:user cancelled") != std::string::npos);
  CHECK(!sender.active());
}

TEST(file_transfer_stream_timeout_abandons_credit_wait) {
  TempDirectory temp("stream-timeout");
  const fs::path source = temp.path() / "timeout.bin";
  nycdesk_test::WriteBytes(source,
                           nycdesk_test::BytePattern(nycdesk::session::kFileChunkBytes * 4u, 0x61));
  FakeClock clock(1000000);
  CollectSink to_receiver;
  FileTransferSender sender(to_receiver, clock);
  bool send_done = false;
  FileSendResult send_result;
  sender.set_result_handler([&](const FileSendResult& value) {
    send_result = value;
    send_done = true;
  });
  CHECK(nycdesk::IsOk(
      sender.Offer(source.u8string(), nycdesk::session::FileDirection::ClientToHost)));
  const std::vector<CollectSink::Item> offers = to_receiver.Take();
  CHECK_EQ(offers.size(), static_cast<std::size_t>(1));
  nycdesk::protocol::FileOffer offer{};
  CHECK(!offers.empty() && nycdesk::protocol::DecodeFileOffer(offers[0].body, &offer));
  nycdesk::protocol::FileAccept accept{};
  accept.transfer_id = offer.transfer_id;
  accept.resume_from = 0;
  accept.window_bytes = static_cast<std::uint32_t>(nycdesk::session::kFileChunkBytes);
  sender.OnAccept(accept);
  CHECK(nycdesk::IsOk(sender.Pump()));
  CHECK(sender.active());
  CHECK(!send_done);
  to_receiver.Take();

  clock.AdvanceMs(nycdesk::session::kFileStreamTimeoutMs - 1000u);
  CHECK(nycdesk::IsOk(sender.Pump()));
  CHECK(!send_done);
  clock.AdvanceMs(2000u);
  CHECK(nycdesk::IsOk(sender.Pump()));
  CHECK(send_done);
  CHECK(!send_result.ok);
  CHECK(send_result.error.find("stream timeout") != std::string::npos);
  CHECK(!sender.active());
  const std::vector<CollectSink::Item> tail = to_receiver.Take();
  bool saw_cancel = false;
  for (const CollectSink::Item& item : tail) {
    nycdesk::protocol::FileCancel cancel{};
    if (nycdesk::protocol::DecodeFileCancel(item.body, &cancel) &&
        cancel.reason == "stream timeout") {
      saw_cancel = true;
    }
  }
  CHECK(saw_cancel);
}

TEST(file_transfer_cancel_removes_part) {
  TempDirectory temp("cancel");
  const fs::path source = temp.path() / "cancel.bin";
  // 一次 Pump 会把「信用窗口内」的块全部发完（窗口 4 MB），所以源文件必须大于窗口，
  // 否则取消发生在传输已经结束之后 —— 那条断言就变成在测「取消已完成的任务」。
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(nycdesk::session::kFileWindowBytes +
                                nycdesk::session::kFileChunkBytes * 3u,
                            0x55));
  const std::string directory = temp.string() + "/recv";
  FakeClock clock;
  CollectSink to_receiver;
  CollectSink to_sender;
  FileTransferSender sender(to_receiver, clock);
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  bool send_done = false;
  bool receive_done = false;
  FileReceiveResult receive_result;
  sender.set_result_handler([&](const FileSendResult&) { send_done = true; });
  receiver.set_result_handler([&](const FileReceiveResult& value) {
    receive_result = value;
    receive_done = true;
  });
  CHECK(nycdesk::IsOk(sender.Offer(source.u8string(), nycdesk::session::FileDirection::ClientToHost)));

  // offer 先过去、信用再回来，然后才是真正发块。顺序就是线上顺序。
  DeliverToReceiver(to_receiver.Take(), receiver);
  DeliverToSender(to_sender.Take(), sender);
  CHECK(nycdesk::IsOk(sender.Pump()));
  DeliverToReceiver(to_receiver.Take(), receiver);
  CHECK(receiver.stats().chunks > 0);
  CHECK(fs::exists(fs::u8path(directory + "/cancel.bin.part")));
  sender.Cancel("user_cancelled");
  CHECK(send_done);
  DeliverToReceiver(to_receiver.Take(), receiver);
  CHECK(receive_done);
  CHECK(!receive_result.ok);
  CHECK(receive_result.error.find("peer_cancel") != std::string::npos);
  CHECK(!fs::exists(fs::u8path(directory + "/cancel.bin.part")));
}

TEST(file_transfer_resume_after_restart) {
  TempDirectory temp("resume");
  const fs::path source = temp.path() / "resume.bin";
  const std::vector<std::uint8_t> bytes =
      nycdesk_test::BytePattern(nycdesk::session::kFileChunkBytes * 5u + 123u, 0x66);
  nycdesk_test::WriteBytes(source, bytes);
  const std::string directory = temp.string() + "/recv";

  // 第一次：收 3 块后两端对象全部析构 = 发送进程被杀。.part 留在磁盘上。
  const TransferOutcome first = RunTransfer(source.u8string(), directory, nullptr, 3);
  CHECK_EQ(first.chunks_before_stop, static_cast<std::uint64_t>(3));
  std::error_code size_error;
  const std::uintmax_t part_size_bytes = fs::file_size(fs::u8path(directory + "/resume.bin.part"), size_error);
  CHECK(!size_error);
  CHECK(fs::exists(fs::u8path(directory + "/resume.bin.part")));
  const std::uint64_t part_size = static_cast<std::uint64_t>(part_size_bytes);
  CHECK_EQ(part_size, static_cast<std::uint64_t>(nycdesk::session::kFileChunkBytes * 3u));

  // 第二次：新的接收端（同一目录）必须在 file_accept 里把 resume_from 前移到 .part 大小。
  const TransferOutcome second = RunTransfer(source.u8string(), directory, nullptr, -1);
  CHECK(second.receive.ok);
  CHECK(second.send.ok);
  CHECK_EQ(second.receive.resume_from, part_size);
  CHECK_EQ(nycdesk_test::ReadBytes(second.receive.path), bytes);
  CHECK(second.receive.path.find("resume.bin") != std::string::npos);
}

TEST(file_transfer_disk_full_aborts) {
  TempDirectory temp("diskfull");
  const fs::path source = temp.path() / "full.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(nycdesk::session::kFileChunkBytes * 4u, 0x77));
  const std::string directory = temp.string() + "/recv";
  const TransferOutcome outcome = RunTransfer(
      source.u8string(), directory, std::unique_ptr<PartFileSink>(new FailingSink(0)), -1);
  CHECK(outcome.receive_done);
  CHECK(!outcome.receive.ok);
  CHECK(outcome.receive.error.find("write failed") != std::string::npos);
  CHECK(!fs::exists(fs::u8path(directory + "/full.bin")));
  CHECK(!fs::exists(fs::u8path(directory + "/full.bin.part")));
}

TEST(file_transfer_rejects_when_disabled) {
  TempDirectory temp("disabled");
  const fs::path source = temp.path() / "blocked.bin";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(100, 0x88));
  const std::string directory = temp.string() + "/recv";
  FakeClock clock;
  CollectSink to_receiver;
  CollectSink to_sender;
  FileTransferSender sender(to_receiver, clock);
  FileReceivePolicy policy;  // enabled = false（宿主默认）
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  bool receive_done = false;
  FileReceiveResult result;
  receiver.set_result_handler([&](const FileReceiveResult& value) {
    result = value;
    receive_done = true;
  });
  CHECK(nycdesk::IsOk(sender.Offer(source.u8string(), nycdesk::session::FileDirection::ClientToHost)));
  sender.Pump();
  DeliverToReceiver(to_receiver.Take(), receiver);
  CHECK(receive_done);
  CHECK(!result.ok);
  CHECK(result.error.find("Denied") != std::string::npos);
  // 必须回一条 file_reject reason=Denied，而不是静默忽略。
  const std::vector<CollectSink::Item> replies = to_sender.Take();
  CHECK_EQ(replies.size(), static_cast<std::size_t>(1));
  nycdesk::json::Value root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(replies[0].body, &root)));
  nycdesk::protocol::FileReject reject{};
  CHECK(nycdesk::protocol::DecodeFileReject(replies[0].body, &reject));
  CHECK_EQ(std::string(nycdesk::protocol::FileRejectReasonName(reject.reason)), std::string("Denied"));
}

// ---------------------------------------------------------------------------
// 续传文件打不开时的失败原因（NYCD-86）
// ---------------------------------------------------------------------------
//
// 三处旧代码把「打开 .part 失败」折叠成了别的东西：sink 的 Open 一律 IoError、
// OnOffer 一律以 NoSpace（"空间不足"）拒绝。用户于是去清磁盘，而真正的问题是
// 权限或「文件正被占用」。这两条用例钉住**原因**与**进度不许丢**：
//   * .part 打不开时，已有字节必须原地不动（否则下一次续传从头开始）；
//   * 拒绝原因必须能区分「没权限」（不可重试）与「被占用」（可重试）。

namespace {

// 造一个「已有 10 字节 .part」的下载目录，返回 part 路径。
std::string MakeResumablePart(const std::string& directory) {
  std::error_code error;
  fs::create_directories(fs::u8path(directory), error);
  const std::string part_path = directory + "/report.txt.part";
  nycdesk_test::WriteBytes(fs::u8path(part_path), nycdesk_test::BytePattern(10, 0x5A));
  return part_path;
}

}  // namespace

TEST(file_transfer_part_open_denied_keeps_resume_progress) {
  TempDirectory temp("part-denied");
  const std::string directory = temp.string() + "/recv";
  const std::string part_path = MakeResumablePart(directory);
  const std::vector<std::uint8_t> resume = nycdesk_test::ReadBytes(part_path);
  CHECK_EQ(resume.size(), static_cast<std::size_t>(10));
  const fs::path source = temp.path() / "report.txt";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(4096, 0x22));

  TransferOutcome outcome;
  {
    // Windows 上是只读属性（写入被拒），POSIX 上是 0444（open(O_RDWR) 拿 EACCES）。
    const nycdesk::test::ScopedPermissions locked(fs::u8path(part_path), fs::perms::owner_read);
    CHECK(locked.ok());
    outcome = RunTransfer(source.u8string(), directory, nullptr, -1);
  }

  CHECK(outcome.receive_done);
  CHECK(!outcome.receive.ok);
  // 原因要说「访问被拒」，不能说「空间不足」——两者的用户动作完全相反。
  CHECK(outcome.receive.error.find("AccessDenied") != std::string::npos);
  CHECK(outcome.receive.error.find("NoSpace") == std::string::npos);
  // 进度没被截断：一条打开失败的路径绝不允许改写已有内容。
  CHECK_EQ(nycdesk_test::ReadBytes(part_path), resume);
}

#if defined(_WIN32)
TEST(file_transfer_part_open_busy_reports_retryable) {
  TempDirectory temp("part-busy");
  const std::string directory = temp.string() + "/recv";
  const std::string part_path = MakeResumablePart(directory);
  const fs::path source = temp.path() / "report.txt";
  nycdesk_test::WriteBytes(source, nycdesk_test::BytePattern(4096, 0x22));

  TransferOutcome outcome;
  {
    // 独占句柄 = 「别的进程正在写这个名字」，内核拒绝一切别的打开。
    const nycdesk::test::ExclusiveFileLock lock(fs::u8path(part_path));
    CHECK(lock.ok());
    outcome = RunTransfer(source.u8string(), directory, nullptr, -1);
  }

  CHECK(outcome.receive_done);
  CHECK(!outcome.receive.ok);
  // 被占用是**可重试**的，必须与「没权限」分开：wire 上只有 Busy 这一档表示可重试。
  CHECK(outcome.receive.error.find("Busy") != std::string::npos);
  CHECK(outcome.receive.error.find("NoSpace") == std::string::npos);
  CHECK_EQ(nycdesk_test::ReadBytes(part_path).size(), static_cast<std::size_t>(10));
}
#endif

// ---------------------------------------------------------------------------
// 落点与「不覆盖」：上传必须落在用户选的那个远端目录（schema_rev 30，NYCD-234）
// ---------------------------------------------------------------------------
//
// 这两条用例的由来：`file_browse_test` 只验了 `ResolveUploadTarget` 的**路径校验**，
// 没有一条用例把 `target_dir` 走完 `Complete()`，于是「校验通过」被当成了「落点正确」。
// 实测（改前）：`Complete()` 把 `.part` 改名到 `policy_.directory`（默认下载目录），
// 用户选了 A 目录，文件出现在 B —— 比失败更贵，因为界面上写着 A。

namespace {

std::vector<std::uint8_t> TextBytes(const std::string& text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

// 把一份内存内容按线上顺序（offer → chunk → done）直接喂给接收端。
// 单块即可：落点用例判的是"最终文件在哪"，分块由其它用例覆盖。
FileReceiveResult UploadTo(FileTransferReceiver& receiver, const std::string& name,
                           const std::vector<std::uint8_t>& bytes,
                           const std::string& target_dir) {
  nycdesk::crypto::Sha256Hasher hasher;
  hasher.Update(MakeSpan(bytes.data(), bytes.size()));
  const auto digest = hasher.Finish();
  FileReceiveResult result;
  receiver.set_result_handler([&result](const FileReceiveResult& value) { result = value; });
  nycdesk::protocol::FileOffer offer{};
  offer.transfer_id = "upload-" + name;
  offer.direction = "client_to_host";
  offer.name = name;
  offer.size = bytes.size();
  offer.sha256.assign(digest.begin(), digest.end());
  offer.target_dir = target_dir;
  receiver.OnOffer(offer);
  if (!receiver.active()) {
    return result;  // 被拒：result 由 Reject 填好
  }
  nycdesk::protocol::FileChunk chunk{};
  chunk.transfer_id = offer.transfer_id;
  chunk.offset = 0;
  chunk.data = bytes;
  chunk.crc32c = nycdesk::Crc32c(MakeSpan(bytes.data(), bytes.size()));
  receiver.OnChunk(chunk);
  nycdesk::protocol::FileDone finish{};
  finish.transfer_id = offer.transfer_id;
  finish.size = bytes.size();
  finish.sha256.assign(digest.begin(), digest.end());
  finish.ok = true;
  receiver.OnDone(finish);
  return result;
}

}  // namespace

TEST(file_transfer_upload_lands_in_target_dir) {
  TempDirectory temp("upload-target");
  const std::string default_dir = temp.string() + "/recv";
  const std::string target_dir = temp.string() + "/project/sub";
  std::error_code error;
  fs::create_directories(fs::u8path(default_dir), error);
  CHECK(!error);
  fs::create_directories(fs::u8path(target_dir), error);
  CHECK(!error);

  FakeClock clock;
  CollectSink to_sender;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = default_dir;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);
  // 与宿主同形：target_dir 是"相对浏览根的名字"，由解析器翻成绝对路径。
  receiver.set_target_resolver([&target_dir](const std::string& request, std::string* absolute,
                                             nycdesk::protocol::FileRejectReason*,
                                             std::string*) {
    if (request != "project/sub") {
      return false;
    }
    *absolute = target_dir;
    return true;
  });

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(1000, 0x6B);
  const FileReceiveResult result = UploadTo(receiver, "notes.txt", bytes, "project/sub");
  CHECK(result.ok);
  // 落点必须是用户选的那个目录。默认下载目录一个字节也不该出现 —— 包括 .part。
  // 用 equivalent 而不是逐字符比对：两个平台拼出的分隔符不同，判据是"同一个文件"。
  std::error_code same_error;
  CHECK(fs::equivalent(fs::u8path(result.path), fs::u8path(target_dir) / "notes.txt",
                       same_error));
  CHECK(!same_error);
  CHECK_EQ(nycdesk_test::ReadBytes(result.path), bytes);
  CHECK(!fs::exists(fs::u8path(default_dir + "/notes.txt")));
  CHECK(!fs::exists(fs::u8path(default_dir + "/notes.txt.part")));
}

// 「远端同名文件在名字未知时不得被覆盖」的接收端判据。
//
// 旧实现（NYCD-86 之前）用 `ResolveUniquePath` 问"这个名字空着吗"、再用 `fs::rename`
// 落盘；而 `fs::exists` 在两条 STL 上对任何失败都不报错、改名又是**静默替换**，于是
// "查不出来"被当成"名字空着"，用户自己的同名文件被收到的字节换掉。这条用例钉住的是
// 那个不变式：**受端自己的文件在整条接收路径上只读**。
TEST(file_transfer_received_file_never_overwrites_existing) {
  TempDirectory temp("no-overwrite");
  const std::string directory = temp.string() + "/recv";
  std::error_code error;
  fs::create_directories(fs::u8path(directory), error);
  CHECK(!error);
  const std::string user_path = directory + "/report.txt";
  CHECK(nycdesk::test::WriteRawFile(fs::u8path(user_path), "user's own file"));

  FakeClock clock;
  CollectSink to_sender;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);

  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(4096, 0x7C);
  const FileReceiveResult result = UploadTo(receiver, "report.txt", bytes, "");
  CHECK(result.ok);
  CHECK_EQ(nycdesk_test::ReadBytes(user_path), TextBytes("user's own file"));
  // 「同一个文件」用 equivalent 判，不逐字符比：两个平台拼出的分隔符不同，
  // 而这条断言要拦的是"收到的字节占了这个名字"，不是字符串相等。
  std::error_code same_error;
  CHECK(!fs::equivalent(fs::u8path(result.path), fs::u8path(user_path), same_error));
  CHECK(!same_error);
  CHECK(result.path.find("report (1).txt") != std::string::npos);
  CHECK_EQ(nycdesk_test::ReadBytes(result.path), bytes);
}

// 建目录失败必须带上"是哪个目录、因为什么"：权限 / 空间 / 路径不可用对应的用户动作
// 完全不同，一句"不支持"会让用户去换目录而不是去开权限（与 .part 的 NoSpace 是同一条纪律）。
TEST(file_transfer_unwritable_receive_dir_reports_the_cause) {
  TempDirectory temp("mkdir-fail");
  // 目录位置上放一个普通文件：建目录必然失败，且原因必须指到那个路径。
  const std::string blocker = temp.string() + "/blocked";
  CHECK(nycdesk::test::WriteRawFile(fs::u8path(blocker), "not a directory"));
  const std::string directory = blocker + "/recv";

  FakeClock clock;
  CollectSink to_sender;
  FileReceivePolicy policy;
  policy.enabled = true;
  policy.directory = directory;
  FileTransferReceiver receiver(to_sender, clock, policy, nullptr);

  const FileReceiveResult result = UploadTo(receiver, "x.bin", nycdesk_test::BytePattern(64, 0x11), "");
  CHECK(!result.ok);
  CHECK(result.error.find("cannot create") != std::string::npos);
  CHECK(result.error.find(directory) != std::string::npos);
  CHECK(result.error.find("NoSpace") == std::string::npos);
}

// 发送端的 target_dir / name_override 必须真的进 file_offer：接收端的落点与重命名都只认
// offer 里的字段，发送端漏填时接收端会「校验通过但落到默认目录」。
TEST(file_transfer_sender_offer_carries_target_dir_and_name) {
  TempDirectory temp("offer-target");
  const std::string source = temp.string() + "/notes.txt";
  CHECK(nycdesk::test::WriteRawFile(fs::u8path(source), "hello target_dir"));
  FakeClock clock;
  CollectSink sink;
  FileTransferSender sender(sink, clock);
  CHECK(nycdesk::IsOk(
      sender.Offer(source, nycdesk::session::FileDirection::ClientToHost, 0, "project/sub",
                   "notes (1).txt")));
  const std::vector<CollectSink::Item> items = sink.Take();
  CHECK_EQ(items.size(), static_cast<std::size_t>(1));
  nycdesk::protocol::FileOffer offer{};
  CHECK(nycdesk::protocol::DecodeFileOffer(items.front().body, &offer));
  CHECK_EQ(offer.target_dir, std::string("project/sub"));
  CHECK_EQ(offer.name, std::string("notes (1).txt"));
  // 非法 name_override（带路径成分）在发 offer 之前就拒绝，不把攻击尝试送上 wire。
  FileTransferSender second(sink, clock);
  CHECK(second.Offer(source, nycdesk::session::FileDirection::ClientToHost, 0, "",
                     "../evil.txt") == Status::InvalidArgument);
  CHECK(sink.Take().empty());
}

// 会话内文件族只有一个发送器（桥在 Attach 时建一次）：一次传输结束后必须能 Reset 回
// Idle，否则同一会话里的第二次发送会以 InvalidArgument 失败（目录逐文件上传会撞上）。
TEST(file_transfer_sender_reset_allows_next_offer) {
  TempDirectory temp("sender-reset");
  const std::string source = temp.string() + "/again.txt";
  CHECK(nycdesk::test::WriteRawFile(fs::u8path(source), "again"));
  FakeClock clock;
  CollectSink sink;
  FileTransferSender sender(sink, clock);
  CHECK(nycdesk::IsOk(sender.Offer(source, nycdesk::session::FileDirection::ClientToHost)));
  sender.Cancel("test");
  CHECK(!sender.active());
  CHECK(sender.Offer(source, nycdesk::session::FileDirection::ClientToHost) ==
        Status::InvalidArgument);
  sender.Reset();
  CHECK(nycdesk::IsOk(sender.Offer(source, nycdesk::session::FileDirection::ClientToHost)));
}
