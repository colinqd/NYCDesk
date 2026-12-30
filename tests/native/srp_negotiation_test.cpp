// SRP 等待期的"对端到底要不要配对"判别（2026-11-30 P0 的传输层用例，R-12 收紧）。
//
// 事故形态有两层：
//   1. 被控端 GUI 启动永远带 --require-code，而主控端的信令路径从不设 srp_code ——
//      每次连接都是"宿主等 10 秒 → srp_failed code=SRP_TIMEOUT"；
//   2. 修 (1) 时立的判据是"握手期间先收到业务帧 = 对端没开 --require-code，放行"，
//      而它在**手里有码**时是一条降级通道：无 pin 的会话身份只剩 SRP，中间人抢先回一帧
//      任意 JSON 就能让本端跳过认证（R-12）。
//
// 现在的判据（与 Android 主控端同一口径）：
//   * 有码 + 先收到业务帧 → AuthDowngrade（失败码 AUTH_FAILED、名字 SRP_DOWNGRADE）+ 断链，
//     且此后一条消息都不许再发；
//   * 有码 + 一声不响 → 仍然是 Timeout（"没等到"与"来的是别的东西"必须分开）；
//   * 没码 → 根本不进握手（SrpRequired），那是"旧宿主不要求配对"那条路仍然可用的结构性保证；
//     端到端那一半由 echo_probe_test 的 `echo_probe_guard_client_emits_no_session_input`
//     覆盖：真 RunClient + 只讲业务话的假被控端，零 srp_code，跑完 Ok。
//
// 为什么用脚本化的 Channel 替身而不是内存 socket 对：这条判据的输入只是"PollMessage 先
// 吐出了什么"，socket 参数（半包/心跳/背压）与它无关；而 socket 对会把真时钟推进、
// 心跳、连接状态一起搅进来，红灯时说不清是被测逻辑还是夹具没走通。传输层本身由
// channel_test.cpp 覆盖，这里只钉决策。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <iostream>

#include "mini_test.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::Status;
using nycdesk::transport::Channel;
using nycdesk::transport::ChannelConfig;
using nycdesk::transport::ChannelState;
using nycdesk::transport::ChannelStats;
using nycdesk::session::RunClientHandshake;
using nycdesk::session::SrpFailureCode;
using nycdesk::session::SrpOutcome;
using nycdesk::session::SrpOutcomeName;
using nycdesk::session::SrpRequired;
using nycdesk::log::EventSink;

// 按脚本投递消息的通道替身：SendMessage 一律成功（客户端第一拍是 hello），
// PollMessage 依次吐出预置的消息，吐完就 NotFound。它同时记"发过几条"与"关没关"——
// R-12 的判据一半是"断开"，只看返回值证明不了那条。
class ScriptedChannel final : public Channel {
 public:
  explicit ScriptedChannel(std::vector<std::string> script) {
    for (const std::string& text : script) {
      script_.emplace_back(text.begin(), text.end());
    }
  }

  Status SendMessage(ByteSpan) override {
    ++sent_;
    return Status::Ok;
  }

  Status SendSensitiveMessage(ByteSpan) override {
    ++sent_;
    return Status::Ok;
  }

  Status PollMessage(std::vector<std::uint8_t>* out) override {
    if (next_ >= script_.size()) {
      return Status::NotFound;
    }
    *out = script_[next_++];
    return Status::Ok;
  }

  Status Tick(std::uint64_t) override { return Status::Ok; }
  ChannelState state() const override { return closed_ ? ChannelState::Closed : ChannelState::Open; }
  ChannelStats stats() const override { return ChannelStats{}; }
  void Close() override { closed_ = true; }

  std::uint32_t sent() const { return sent_; }
  bool closed() const { return closed_; }

 private:
  std::vector<std::vector<std::uint8_t>> script_;
  std::size_t next_{0};
  std::uint32_t sent_{0};
  bool closed_{false};
};

// 一条 session.stats 的 body（对端"已经在说业务话"的最真实样本）。
constexpr const char* kBusinessBody = R"({"fps":30,"bitrate_kbps":8000})";
// 一条**结构齐全**的挑战：放在业务帧之后，证明顺序不会被"后来者"救回来。
constexpr const char* kChallengeBody =
    R"({"method":"pake","salt":"AAAA","iterations":0,"server_B":"AAAA"})";

}  // namespace

TEST(srp_client_refuses_downgrade_when_host_speaks_business_first) {
  // 先 stats、再 challenge：两帧都在脚本里，客户端必须在第一帧就判掉，不能等挑战来了再算。
  ScriptedChannel channel({kBusinessBody, kChallengeBody});
  nycdesk::SteadyClock clock;

  const auto started = std::chrono::steady_clock::now();
  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 3'000);
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - started)
                              .count();

  CHECK(outcome == SrpOutcome::AuthDowngrade);
  // 必须**立刻**判出来：以前这里要空等到预算耗尽，那正是 P0 的用户感受。
  CHECK(elapsed_ms < 1'000);
  // 好东西存在：hello 确实发出去了。没有这一条，"一条业务消息都没再发"会被
  // "整条握手一条都没发"同样满足（CREW：证明坏东西不在之前先证明好东西在）。
  CHECK_EQ(channel.sent(), static_cast<std::uint32_t>(1));
}

TEST(srp_downgrade_failure_closes_the_link_and_stays_an_auth_failure) {
  // 断链在**调用方那条收尾**里（client_runner 与 CLI 都走 FailHandshake）：RunClientHandshake
  // 与其他失败一样只回报原因，不替调用方决定链路命运。这里钉住收尾本身——
  // 关链、且按"认证失败"返回，不许退化成 Timeout（安全错误不许被分类洗掉，NYCD-40）。
  ScriptedChannel channel({});
  EventSink sink(std::cout);
  const Status status =
      nycdesk::session::FailHandshake(channel, SrpOutcome::AuthDowngrade, "client", "tls", sink);
  CHECK(channel.closed());
  CHECK(status == Status::Internal);
}

TEST(srp_client_still_times_out_when_host_says_nothing) {
  ScriptedChannel channel({});
  nycdesk::SteadyClock clock;

  // 沉默不等于"不需要配对"：这条要是变成 AuthDowngrade（或 Ok），一次可疑链路就会被放行成
  // 未认证会话（安全问题，不是体验问题）。
  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 150);
  CHECK(outcome == SrpOutcome::Timeout);
}

TEST(srp_client_keeps_waiting_through_unrelated_messages_after_challenge) {
  // 收到挑战之后再来无关消息不能被当成降级：那时候配对已经在进行中，
  // 半路放弃等于把一次进行中的认证判成"对端不需要认证"。
  ScriptedChannel channel({kChallengeBody});
  nycdesk::SteadyClock clock;

  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 500);
  CHECK(outcome != SrpOutcome::AuthDowngrade);
}

TEST(srp_outcome_names_and_codes_carry_the_downgrade_marker) {
  // 三端同一个标记：Android 主控端的 reason 里也写着 SRP_DOWNGRADE。
  CHECK(std::string(SrpOutcomeName(SrpOutcome::AuthDowngrade)) == "SRP_DOWNGRADE");
  // 用户与脚本看到的是"认证没通过"，不是"不需要认证"（R-12 之前这里是 "OK"）。
  CHECK(std::string(SrpFailureCode(SrpOutcome::AuthDowngrade)) == "AUTH_FAILED");
}

TEST(srp_required_only_when_a_code_is_present) {
  // 没码 = 不握手：这才是"旧宿主不要求配对"那条路仍然可用的那条边
  // （端到端由 echo_probe_guard 覆盖）。把它写成函数而不是三处各写一次 `!empty()`，
  // 是为了将来有人只在一处加例外时，另外两处不会继续保持沉默。
  CHECK(!SrpRequired(""));
  CHECK(SrpRequired("123456"));
  CHECK(SrpRequired("AB23CD45"));
}
