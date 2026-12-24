// 信令客户端（signaling::Client）的泵与错误路径（NYCD-350 F-16①）。
//
// 为什么必须单独钉住：信令连接是「一条 TLS 连接上同时跑 RPC 与服务器推送」的唯一入口，
// 泵线程是唯一读者。泵分发错一条消息的表现不是崩溃，而是「中继授权永远等不到」或
// 「服务器报错被当成超时」—— 两者在日志里都长得像网络慢。这里用内存假 socket 驱动
// 真 Client 的泵/分发/RoundTrip/RequestRelay，不碰网络、不等真实超时。
//
// 反向验证：把 RequestRelay 的 Busy 改回 InvalidArgument、删掉 Dispatch 的 relay/punch
// 分支、或删掉 SignalingError 的唤醒，下面各有一条用例变红。

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "poll_until.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/signaling/signaling_client.hpp"

namespace nycdesk {
namespace signaling {

// 与 signaling_client.hpp 的 friend 声明配对：只装 socket，不绕过任何业务逻辑。
struct SignalingClientTestAccess {
  static void AdoptSocket(Client* client, std::unique_ptr<transport::Socket> socket) {
    std::lock_guard<std::mutex> guard(client->mu_);
    client->socket_ = std::move(socket);
  }
};

}  // namespace signaling
}  // namespace nycdesk

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::protocol::MsgID;
using nycdesk::protocol::SignalingError;
using nycdesk::protocol::SignalingPingReply;
using nycdesk::protocol::SignalingPunchOffer;
using nycdesk::protocol::SignalingPunchReply;
using nycdesk::protocol::SignalingRelay;
using nycdesk::signaling::Client;
using nycdesk::signaling::SignalingClientTestAccess;
using nycdesk::test::FakeSocket;
using nycdesk::test::FakeSocketPair;

std::string Envelope(MsgID id, const std::string& body) {
  return "{\"id\":" + std::to_string(static_cast<unsigned>(id)) + ",\"body\":" + body + "}\n";
}

std::string EnvelopeWithSeq(MsgID id, std::uint64_t seq, const std::string& body) {
  return "{\"id\":" + std::to_string(static_cast<unsigned>(id)) + ",\"seq\":" +
         std::to_string(seq) + ",\"body\":" + body + "}\n";
}

bool SendLine(FakeSocket* peer, const std::string& line) {
  const std::string text = line + "\n";
  return IsOk(peer->Send(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(text.data()), text.size())));
}

// 从对端读一行客户端发出的请求。超时返回空串（调用方据此断言「确实发出去了」）。
std::string ReadLineFromPeer(FakeSocket* peer, std::uint32_t timeout_ms = 2000) {
  std::string buffer;
  nycdesk::test::WaitUntil(
      [&]() {
        char chunk[512];
        std::size_t got = 0;
        const Status status = peer->Recv(chunk, sizeof(chunk), &got);
        if (status == Status::Ok) {
          buffer.append(chunk, got);
          return buffer.find('\n') != std::string::npos;
        }
        return status != Status::Timeout;
      },
      timeout_ms);
  const std::size_t newline = buffer.find('\n');
  return newline == std::string::npos ? std::string() : buffer.substr(0, newline);
}

// 一条已装好假 socket 且泵已启动的 Client + 对端。
struct PumpFixture {
  FakeSocketPair pair;
  Client client;
  FakeSocket* peer{nullptr};

  PumpFixture() {
    std::unique_ptr<nycdesk::transport::Socket> local(pair.TakeA());
    peer = pair.TakeB();
    SignalingClientTestAccess::AdoptSocket(&client, std::move(local));
  }
  ~PumpFixture() {
    client.Close();
    delete peer;
  }
  bool Start() { return IsOk(client.StartPushPump()); }
};

}  // namespace

TEST(signaling_client_unconnected_waits_report_busy_not_invalid_argument) {
  Client client;
  CHECK_EQ(client.StartPushPump(), Status::IoError);
  SignalingRelay request{};
  request.session_id = "sess-unconnected";
  SignalingRelay grant{};
  SignalingPunchOffer offer{};
  SignalingPunchOffer punch_request{};
  punch_request.session_id = "sess-unconnected";
  SignalingPunchReply reply{};
  // 链路不在（没 Dial / 重连窗口）：等待口是 Busy（稍后重试），不是 InvalidArgument。
  CHECK_EQ(client.RequestRelay(request, &grant, 10), Status::Busy);
  CHECK_EQ(client.WaitRelayGrant(&grant, 10), Status::Busy);
  CHECK_EQ(client.WaitPunchOffer(&offer, 10), Status::Busy);
  // 需要写出去的 RPC 没有 socket：IoError。
  CHECK_EQ(client.SubmitPunch(punch_request, &reply, 10), Status::IoError);
  SignalingPingReply ping{};
  CHECK_EQ(client.Ping(7, &ping), Status::IoError);
  // 空输出指针是调用方参数错，与链路状态无关。
  CHECK_EQ(client.RequestRelay(request, nullptr, 10), Status::InvalidArgument);
  CHECK_EQ(client.WaitRelayGrant(nullptr, 10), Status::InvalidArgument);
  CHECK_EQ(client.WaitPunchOffer(nullptr, 10), Status::InvalidArgument);
  CHECK_EQ(client.SubmitPunch(punch_request, nullptr, 10), Status::InvalidArgument);
  CHECK_EQ(client.Ping(7, nullptr), Status::InvalidArgument);
}

TEST(signaling_client_pump_dispatches_relay_grant_and_punch_offer) {
  PumpFixture fixture;
  CHECK(fixture.Start());

  SignalingRelay pushed{};
  pushed.session_id = "sess-42";
  pushed.addr = "203.0.113.9";
  pushed.port = 7812;
  pushed.token = "ticket-1";
  pushed.expires_at_ms = 1700000000000ull;
  CHECK(SendLine(fixture.peer,
                 Envelope(MsgID::SignalingRelay, nycdesk::protocol::EncodeSignalingRelay(pushed))));

  SignalingRelay got{};
  CHECK_EQ(fixture.client.WaitRelayGrant(&got, 2000), Status::Ok);
  CHECK_EQ(got.session_id, pushed.session_id);
  CHECK_EQ(got.addr, pushed.addr);
  CHECK_EQ(got.port, pushed.port);
  CHECK_EQ(got.token, pushed.token);
  CHECK_EQ(got.expires_at_ms, pushed.expires_at_ms);
  // 队列空了：再等一小会儿必须超时，而不是把同一条授权发两次。
  CHECK_EQ(fixture.client.WaitRelayGrant(&got, 30), Status::Timeout);

  SignalingPunchOffer offer{};
  offer.session_id = "sess-42";
  offer.endpoint.observed_addr = "198.51.100.7";
  offer.endpoint.observed_port = 40000;
  offer.endpoint.local_addr = "192.168.1.20";
  offer.endpoint.local_port = 40000;
  offer.endpoint.supports = true;
  offer.endpoint.ticket = 99;
  CHECK(SendLine(fixture.peer, Envelope(MsgID::SignalingPunchOffer,
                                        nycdesk::protocol::EncodeSignalingPunchOffer(offer))));

  SignalingPunchOffer got_offer{};
  CHECK_EQ(fixture.client.WaitPunchOffer(&got_offer, 2000), Status::Ok);
  CHECK_EQ(got_offer.session_id, offer.session_id);
  CHECK_EQ(got_offer.endpoint.observed_addr, offer.endpoint.observed_addr);
  CHECK_EQ(got_offer.endpoint.observed_port, offer.endpoint.observed_port);
  CHECK_EQ(got_offer.endpoint.ticket, offer.endpoint.ticket);
  CHECK_EQ(fixture.client.WaitPunchOffer(&got_offer, 30), Status::Timeout);
}

TEST(signaling_client_pump_round_trip_correlates_reply_and_error) {
  PumpFixture fixture;
  CHECK(fixture.Start());

  // 1) 正常 RPC：Ping 经泵等回复，回复按 id 关联回等待方。
  SignalingPingReply reply{};
  Status ping_status = Status::Internal;
  std::thread ping_thread([&]() { ping_status = fixture.client.Ping(0x1234, &reply); });
  const std::string request = ReadLineFromPeer(fixture.peer);
  CHECK(request.find("\"id\":106") != std::string::npos);
  SignalingPingReply server_reply{};
  server_reply.nonce = 0x1234;
  server_reply.sent_at_ms = 111;
  server_reply.server_at_ms = 222;
  CHECK(SendLine(fixture.peer, Envelope(MsgID::SignalingPingReply,
                                        nycdesk::protocol::EncodeSignalingPingReply(server_reply))));
  ping_thread.join();
  CHECK_EQ(ping_status, Status::Ok);
  CHECK_EQ(reply.nonce, std::uint64_t{0x1234});
  CHECK_EQ(reply.server_at_ms, std::uint64_t{222});

  // 2) 服务器报错：SignalingError 必须唤醒等待方并落进 last_error()，不是等到超时。
  SignalingPingReply error_reply{};
  Status error_status = Status::Ok;
  std::thread error_thread([&]() { error_status = fixture.client.Ping(0x5678, &error_reply); });
  const std::string second = ReadLineFromPeer(fixture.peer);
  CHECK(second.find("\"id\":106") != std::string::npos);
  SignalingError error{};
  error.code = "RATE_LIMITED";
  error.message = "slow down";
  error.retry_after_ms = 500;
  CHECK(SendLine(fixture.peer,
                 Envelope(MsgID::SignalingError, nycdesk::protocol::EncodeSignalingError(error))));
  error_thread.join();
  CHECK_EQ(error_status, Status::Internal);
  CHECK_EQ(fixture.client.last_error().code, std::string("RATE_LIMITED"));
  CHECK_EQ(fixture.client.last_error().message, std::string("slow down"));

  // 3) 泵断链（对端关闭）：等待口立刻以 IoError 收场，不是拖到超时。
  fixture.peer->Close();
  SignalingPingReply broken_reply{};
  CHECK_EQ(fixture.client.Ping(0x9abc, &broken_reply), Status::IoError);
  SignalingRelay grant{};
  CHECK_EQ(fixture.client.WaitRelayGrant(&grant, 2000), Status::IoError);
}

TEST(signaling_client_request_relay_sends_request_and_waits_for_push) {
  PumpFixture fixture;
  CHECK(fixture.Start());

  SignalingRelay request{};
  request.session_id = "sess-relay";
  SignalingRelay grant{};
  Status relay_status = Status::Internal;
  std::thread relay_thread(
      [&]() { relay_status = fixture.client.RequestRelay(request, &grant, 2000); });
  const std::string line = ReadLineFromPeer(fixture.peer);
  CHECK(line.find("\"id\":105") != std::string::npos);
  CHECK(line.find("sess-relay") != std::string::npos);
  SignalingRelay pushed{};
  pushed.session_id = "sess-relay";
  pushed.addr = "203.0.113.10";
  pushed.port = 7812;
  pushed.token = "relay-ticket";
  pushed.expires_at_ms = 1700000001234ull;
  CHECK(SendLine(fixture.peer,
                 Envelope(MsgID::SignalingRelay, nycdesk::protocol::EncodeSignalingRelay(pushed))));
  relay_thread.join();
  CHECK_EQ(relay_status, Status::Ok);
  CHECK_EQ(grant.token, pushed.token);
  CHECK_EQ(grant.addr, pushed.addr);

  // 服务器不推授权：RequestRelay 必须按自己的预算超时，而不是无限等。
  SignalingRelay timeout_grant{};
  Status timeout_status = Status::Ok;
  std::thread timeout_thread(
      [&]() { timeout_status = fixture.client.RequestRelay(request, &timeout_grant, 60); });
  const std::string second = ReadLineFromPeer(fixture.peer);
  CHECK(second.find("\"id\":105") != std::string::npos);
  timeout_thread.join();
  CHECK_EQ(timeout_status, Status::Timeout);
}

// NYCD-350 F-02：服务端拒绝中继申请时回的是 SignalingError（RELAY_REQUIRED 等），
// 不是 105 推送。RequestRelay 必须被它立刻唤醒并返回 Internal（错误码在 last_error()），
// 而不是空等满 relay_wait_ms（默认 6 秒）才回落直连；入口还要清掉上一次 RPC 的残留错误。
TEST(signaling_client_request_relay_fails_fast_on_server_error) {
  PumpFixture fixture;
  CHECK(fixture.Start());

  // 先制造一条陈旧错误：上一次 RPC 的 server error 留在 last_error_。
  SignalingPingReply stale_reply{};
  Status stale_status = Status::Ok;
  std::thread stale_thread([&]() { stale_status = fixture.client.Ping(1, &stale_reply); });
  const std::string stale_request = ReadLineFromPeer(fixture.peer);
  CHECK(stale_request.find("\"id\":106") != std::string::npos);
  SignalingError stale{};
  stale.code = "OLD_ERROR";
  stale.message = "from an earlier rpc";
  CHECK(SendLine(fixture.peer,
                 Envelope(MsgID::SignalingError, nycdesk::protocol::EncodeSignalingError(stale))));
  stale_thread.join();
  CHECK_EQ(stale_status, Status::Internal);
  CHECK_EQ(fixture.client.last_error().code, std::string("OLD_ERROR"));

  SignalingRelay request{};
  request.session_id = "sess-relay-denied";
  SignalingRelay grant{};
  Status relay_status = Status::Ok;
  const auto begin = std::chrono::steady_clock::now();
  std::thread relay_thread(
      [&]() { relay_status = fixture.client.RequestRelay(request, &grant, 2000); });
  const std::string line = ReadLineFromPeer(fixture.peer);
  CHECK(line.find("\"id\":105") != std::string::npos);
  SignalingError denied{};
  denied.code = "RELAY_REQUIRED";
  denied.message = "relay not configured";
  CHECK(SendLine(fixture.peer,
                 Envelope(MsgID::SignalingError, nycdesk::protocol::EncodeSignalingError(denied))));
  relay_thread.join();
  const auto waited = std::chrono::steady_clock::now() - begin;
  CHECK_EQ(relay_status, Status::Internal);
  CHECK_EQ(fixture.client.last_error().code, std::string("RELAY_REQUIRED"));
  CHECK(waited < std::chrono::milliseconds(1000));  // 旧实现等满 2000ms 并返回 Timeout

  // 入口清 last_error_：超时且服务器没回错误时，不能留着上一次的 RELAY_REQUIRED。
  SignalingRelay timeout_grant{};
  Status timeout_status = Status::Ok;
  std::thread timeout_thread(
      [&]() { timeout_status = fixture.client.RequestRelay(request, &timeout_grant, 60); });
  const std::string second = ReadLineFromPeer(fixture.peer);
  CHECK(second.find("\"id\":105") != std::string::npos);
  timeout_thread.join();
  CHECK_EQ(timeout_status, Status::Timeout);
  CHECK(fixture.client.last_error().code.empty());
}

// NYCD-350 F-14：前一次同 id 请求超时后，迟到的回复不能当成下一次请求的回复。
// 客户端在 envelope 里带单调 seq，服务端回显；序号对不上就丢弃继续等。
TEST(signaling_client_pump_round_trip_drops_late_reply_with_old_seq) {
  PumpFixture fixture;
  CHECK(fixture.Start());

  SignalingPunchOffer request{};
  request.session_id = "sess-late";
  SignalingPunchReply first_reply{};
  // 第一次请求超时：请求发出去了，回复迟到。
  CHECK_EQ(fixture.client.SubmitPunch(request, &first_reply, 60), Status::Timeout);
  const std::string first_line = ReadLineFromPeer(fixture.peer);
  CHECK(first_line.find("\"id\":113") != std::string::npos);
  CHECK(first_line.find("\"seq\":1") != std::string::npos);

  // 第二次同 id 请求：先收到第一次的迟到回复（seq=1），再收到本次回复（seq=2）。
  SignalingPunchReply second_reply{};
  Status second_status = Status::Internal;
  std::thread second_thread(
      [&]() { second_status = fixture.client.SubmitPunch(request, &second_reply, 2000); });
  const std::string second_line = ReadLineFromPeer(fixture.peer);
  CHECK(second_line.find("\"id\":113") != std::string::npos);
  CHECK(second_line.find("\"seq\":2") != std::string::npos);

  SignalingPunchReply stale{};
  stale.session_id = "stale";
  stale.matched = true;
  CHECK(SendLine(fixture.peer, EnvelopeWithSeq(MsgID::SignalingPunchReply, 1,
                                               nycdesk::protocol::EncodeSignalingPunchReply(stale))));
  SignalingPunchReply fresh{};
  fresh.session_id = "fresh";
  fresh.matched = true;
  CHECK(SendLine(fixture.peer, EnvelopeWithSeq(MsgID::SignalingPunchReply, 2,
                                               nycdesk::protocol::EncodeSignalingPunchReply(fresh))));
  second_thread.join();
  CHECK_EQ(second_status, Status::Ok);
  CHECK_EQ(second_reply.session_id, std::string("fresh"));

  // 向后兼容：老服务端不回显 seq（缺省 0）时退回按 id 匹配，回复仍被接受。
  SignalingPunchReply legacy_reply{};
  Status legacy_status = Status::Internal;
  std::thread legacy_thread(
      [&]() { legacy_status = fixture.client.SubmitPunch(request, &legacy_reply, 2000); });
  const std::string legacy_line = ReadLineFromPeer(fixture.peer);
  CHECK(legacy_line.find("\"id\":113") != std::string::npos);
  SignalingPunchReply legacy{};
  legacy.session_id = "legacy";
  legacy.matched = true;
  CHECK(SendLine(fixture.peer, Envelope(MsgID::SignalingPunchReply,
                                        nycdesk::protocol::EncodeSignalingPunchReply(legacy))));
  legacy_thread.join();
  CHECK_EQ(legacy_status, Status::Ok);
  CHECK_EQ(legacy_reply.session_id, std::string("legacy"));

  // 迟到的错误回复同样按 seq 丢弃：前一次超时请求的 SignalingError 不能命中新请求。
  SignalingPunchReply timed_out_reply{};
  CHECK_EQ(fixture.client.SubmitPunch(request, &timed_out_reply, 60), Status::Timeout);
  const std::string timed_out_line = ReadLineFromPeer(fixture.peer);
  CHECK(timed_out_line.find("\"seq\":4") != std::string::npos);

  SignalingPunchReply after_error_reply{};
  Status after_error_status = Status::Internal;
  std::thread after_error_thread(
      [&]() { after_error_status = fixture.client.SubmitPunch(request, &after_error_reply, 2000); });
  const std::string after_error_line = ReadLineFromPeer(fixture.peer);
  CHECK(after_error_line.find("\"seq\":5") != std::string::npos);
  SignalingError late_error{};
  late_error.code = "RATE_LIMITED";
  late_error.message = "late error from timed out request";
  CHECK(SendLine(fixture.peer, EnvelopeWithSeq(MsgID::SignalingError, 4,
                                               nycdesk::protocol::EncodeSignalingError(late_error))));
  SignalingPunchReply after_error{};
  after_error.session_id = "after-error";
  after_error.matched = true;
  CHECK(SendLine(fixture.peer, EnvelopeWithSeq(MsgID::SignalingPunchReply, 5,
                                               nycdesk::protocol::EncodeSignalingPunchReply(after_error))));
  after_error_thread.join();
  CHECK_EQ(after_error_status, Status::Ok);
  CHECK_EQ(after_error_reply.session_id, std::string("after-error"));
}
