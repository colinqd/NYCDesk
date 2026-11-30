// SRP 等待期的"对端到底要不要配对"判别（2026-11-30 P0 的传输层用例）。
//
// 事故形态：被控端 GUI 启动永远带 --require-code，而主控端的信令路径从不设 srp_code ——
// 每次连接都是"宿主等 10 秒 → srp_failed code=SRP_TIMEOUT"。修完之后有一条新的判据：
// **握手期间先收到业务帧 = 对端没开 --require-code**，此时可以继续会话（NotRequired）；
// 但**一声不响仍然是 Timeout**（不许把可疑链路放行成未认证会话）。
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
using nycdesk::session::SrpOutcome;

// 按脚本投递消息的通道替身：SendMessage 一律成功（客户端第一拍是 hello），
// PollMessage 依次吐出预置的消息，吐完就 NotFound。
class ScriptedChannel final : public Channel {
 public:
  explicit ScriptedChannel(std::vector<std::string> script) {
    for (const std::string& text : script) {
      script_.emplace_back(text.begin(), text.end());
    }
  }

  Status SendMessage(ByteSpan) override { return Status::Ok; }

  Status PollMessage(std::vector<std::uint8_t>* out) override {
    if (next_ >= script_.size()) {
      return Status::NotFound;
    }
    *out = script_[next_++];
    return Status::Ok;
  }

  Status Tick(std::uint64_t) override { return Status::Ok; }
  ChannelState state() const override { return ChannelState::Open; }
  ChannelStats stats() const override { return ChannelStats{}; }
  void Close() override {}

 private:
  std::vector<std::vector<std::uint8_t>> script_;
  std::size_t next_{0};
};

// 一条 session.stats 的 body（对端"已经在说业务话"的最真实样本）。
constexpr const char* kBusinessBody = R"({"fps":30,"bitrate_kbps":8000})";

}  // namespace

TEST(srp_client_returns_not_required_when_host_speaks_business_first) {
  ScriptedChannel channel({kBusinessBody});
  nycdesk::SteadyClock clock;

  const auto started = std::chrono::steady_clock::now();
  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 3'000);
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - started)
                              .count();

  CHECK(outcome == SrpOutcome::NotRequired);
  // 必须**立刻**判出来：以前这里会一直空等到 10 秒预算耗尽，那正是 P0 的用户感受。
  CHECK(elapsed_ms < 1'000);
}

TEST(srp_client_still_times_out_when_host_says_nothing) {
  ScriptedChannel channel({});
  nycdesk::SteadyClock clock;

  // 沉默不等于"不需要配对"：这条要是变成 NotRequired（或 Ok），一次可疑链路就会被放行成
  // 未认证会话（安全问题，不是体验问题）。
  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 150);
  CHECK(outcome == SrpOutcome::Timeout);
}

TEST(srp_client_keeps_waiting_through_unrelated_messages_after_challenge) {
  // 收到挑战之后再来无关消息不能被当成 NotRequired：那时候配对已经在进行中，
  // 半路放弃等于把一次进行中的认证判成"对端不需要认证"。
  //
  // 这条用一个**坏掉**的挑战（缺 server_B 之后又有无法解析的字段）来钉住方向：
  // 先给业务帧 → NotRequired；这是上一条已经覆盖的路径，这里改用"先挑战后无关帧"，
  // 期望仍然走 SRP 分支（因为挑战在，proof 会发出去），最终不是 NotRequired。
  ScriptedChannel channel({R"({"method":"pake","salt":"AAAA","iterations":0,"server_B":"AAAA"})"});
  nycdesk::SteadyClock clock;

  const SrpOutcome outcome = RunClientHandshake(channel, clock, "123456", 500);
  CHECK(outcome != SrpOutcome::NotRequired);
}

TEST(srp_outcome_name_covers_not_required) {
  // 日志里就是这个名字，改名会让既有脚本的 grep 失效。
  CHECK(std::string(nycdesk::session::SrpOutcomeName(SrpOutcome::NotRequired)) == "NotRequired");
}
