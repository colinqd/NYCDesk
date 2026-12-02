// 信令存活监护（LinkSupervisor）单测。
//
// 这一层的判据就是这次 P0 的分界线：心跳失败**不许**变成"永久停止"。
// 所以用例全部用假时钟推进（Step(now_ms)），一秒都不睡 —— 时间相关的护栏一旦
// 依赖真实等待，它就是 flaky 的，而 flaky 的护栏等于没有（fault_backoff_test 同一条纪律）。
//
// 反向验证：把 Step() 里的重连分支改回 `Stop()`（即旧行为「一次失败就停」），
// 下面 signaling_link_*_reconnect* / *_never_stops* 全红。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/signaling/link_supervisor.hpp"

namespace {

using nycdesk::Status;
using nycdesk::signaling::DefaultJitter;
using nycdesk::signaling::Link;
using nycdesk::signaling::LinkSnapshot;
using nycdesk::signaling::LinkState;
using nycdesk::signaling::LinkSupervisor;
using nycdesk::signaling::Observer;
using nycdesk::signaling::SupervisorConfig;

class FakeLink final : public Link {
 public:
  Status Connect() override {
    ++connects;
    calls.push_back("connect");
    return connect_result;
  }
  Status Register() override {
    ++registers;
    calls.push_back("register");
    return register_result;
  }
  Status Heartbeat() override {
    ++heartbeats;
    calls.push_back("heartbeat");
    return heartbeat_result;
  }
  void Drop() override {
    ++drops;
    calls.push_back("drop");
  }
  std::string LastErrorCode() const override { return last_error_code; }

  Status connect_result{Status::Ok};
  Status register_result{Status::Ok};
  Status heartbeat_result{Status::Ok};
  std::string last_error_code;
  int connects{0};
  int registers{0};
  int heartbeats{0};
  int drops{0};
  std::vector<std::string> calls;
};

class Recorder final : public Observer {
 public:
  void OnLinkState(const LinkSnapshot& snapshot) override { observed.push_back(snapshot); }
  std::vector<LinkSnapshot> observed;
};

// 抖动关掉（jitter_percent = 0）才能断言精确的等待毫秒数。
SupervisorConfig DeterministicConfig() {
  SupervisorConfig config;
  config.heartbeat_ms = 3000;
  config.backoff_first_ms = 1000;
  config.backoff_max_ms = 30000;
  config.jitter_percent = 0;
  return config;
}

// 从「已在线」走到「第一次心跳失败」，返回 supervisor（此时已进入重连）。
struct Rig {
  FakeLink link;
  Recorder recorder;
  LinkSupervisor supervisor{&link, DeterministicConfig()};

  Rig() {
    supervisor.SetObserver(&recorder);
    supervisor.MarkOnline(0);
  }

  // 心跳到点，失败一次 → 进入重连，返回排定的等待。
  std::uint32_t FailHeartbeat(std::uint64_t now_ms) {
    link.heartbeat_result = Status::IoError;
    return supervisor.Step(now_ms);
  }
};

}  // namespace

// 在线时按 heartbeat_ms 发一次心跳，不用重连、不碰连接。
TEST(signaling_link_pings_every_heartbeat) {
  Rig rig;
  CHECK_EQ(rig.supervisor.Step(0), static_cast<std::uint32_t>(3000));
  CHECK_EQ(rig.link.heartbeats, 0);
  // 剩余 1ms 不醒：下界是 kMinStepMs（避免调用方忙转），代价是心跳最多晚 10ms。
  CHECK_EQ(rig.supervisor.Step(2999), nycdesk::signaling::kMinStepMs);
  CHECK_EQ(rig.supervisor.Step(3000), static_cast<std::uint32_t>(3000));
  CHECK_EQ(rig.link.heartbeats, 1);
  CHECK_EQ(rig.link.connects, 0);
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Online);
}

// 一次心跳失败 → 进入重连（第 1 次，等 1s），到点后**先建连再注册**，然后回到在线。
// 这就是 P0 的核心：失败不再是终点。
TEST(signaling_link_reconnects_and_reregisters_after_one_failure) {
  Rig rig;
  CHECK_EQ(rig.FailHeartbeat(3000), static_cast<std::uint32_t>(1000));
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Reconnecting);
  CHECK_EQ(rig.supervisor.snapshot().attempts, static_cast<std::uint32_t>(1));
  CHECK_EQ(rig.link.drops, 1);  // 旧连接不可信，先拆干净

  CHECK_EQ(rig.supervisor.Step(4000), static_cast<std::uint32_t>(3000));
  CHECK_EQ(rig.link.connects, 1);
  CHECK_EQ(rig.link.registers, 1);
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Online);
  CHECK_EQ(rig.supervisor.snapshot().attempts, static_cast<std::uint32_t>(0));
}

// 顺序不能反：注册必须发生在新建的连接上（先 Drop 旧连接、再 Connect、再 Register）。
TEST(signaling_link_drops_then_connects_then_registers) {
  Rig rig;
  rig.FailHeartbeat(3000);  // heartbeat → drop（旧连接不可信）
  rig.supervisor.Step(4000);
  CHECK_EQ(rig.link.calls.size(), static_cast<std::size_t>(4));
  if (rig.link.calls.size() < 4) {
    return;  // 少一步就没有"顺序"可断言；上面的 CHECK_EQ 已经报过错，不要越界读
  }
  CHECK_EQ(rig.link.calls[0], std::string("heartbeat"));
  CHECK_EQ(rig.link.calls[1], std::string("drop"));
  CHECK_EQ(rig.link.calls[2], std::string("connect"));
  CHECK_EQ(rig.link.calls[3], std::string("register"));
}

// 退避序列 1s → 2s → 4s → 8s → 16s → 封顶 30s。
TEST(signaling_link_backoff_doubles_up_to_cap) {
  Rig rig;
  rig.link.connect_result = Status::IoError;
  CHECK_EQ(rig.FailHeartbeat(3000), static_cast<std::uint32_t>(1000));  // 第 1 次
  std::uint64_t now = 4000;
  const std::uint32_t expected[] = {2000, 4000, 8000, 16000, 30000, 30000};
  for (std::uint32_t want : expected) {
    const std::uint32_t waited = rig.supervisor.Step(now);
    CHECK_EQ(waited, want);
    now += waited;
  }
  CHECK_EQ(rig.supervisor.snapshot().attempts, static_cast<std::uint32_t>(7));
}

// 长时间断网（20 次失败）之后网络回来：仍然会恢复并重新注册，不需要重启进程。
TEST(signaling_link_recovers_after_long_outage) {
  Rig rig;
  rig.link.connect_result = Status::IoError;
  std::uint64_t now = 3000;
  std::uint32_t waited = rig.FailHeartbeat(now);
  for (int attempt = 0; attempt < 20; ++attempt) {
    now += waited;
    CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Reconnecting);
    if (attempt == 19) {
      rig.link.connect_result = Status::Ok;
    }
    waited = rig.supervisor.Step(now);
  }
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Online);
  CHECK_EQ(rig.link.registers, 1);
  CHECK_EQ(rig.supervisor.snapshot().attempts, static_cast<std::uint32_t>(0));
}

// 回归护栏：无论失败多少次，状态都不许变成 Stopped（旧实现就是停在这里）。
TEST(signaling_link_never_stops_on_repeated_failures) {
  Rig rig;
  rig.link.connect_result = Status::IoError;
  rig.link.register_result = Status::IoError;
  std::uint64_t now = 3000;
  std::uint32_t waited = rig.FailHeartbeat(now);
  for (int attempt = 0; attempt < 50; ++attempt) {
    now += waited;
    waited = rig.supervisor.Step(now);
    CHECK(rig.supervisor.snapshot().state == LinkState::Reconnecting);
  }
  CHECK(rig.supervisor.snapshot().attempts >= 50);
}

// 服务端业务错误码（例如同一码被另一台设备占用）必须原样带到快照里：
// 用户看到的是具体原因，而不是一句"正在重连"。
TEST(signaling_link_carries_server_error_code) {
  Rig rig;
  rig.FailHeartbeat(3000);
  rig.link.connect_result = Status::Ok;
  rig.link.register_result = Status::Internal;
  rig.link.last_error_code = "PAIR_CODE_TAKEN";
  rig.supervisor.Step(4000);
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Reconnecting);
  CHECK(rig.supervisor.snapshot().last_error_code == std::string("PAIR_CODE_TAKEN"));
  CHECK_EQ(rig.supervisor.snapshot().last_status, Status::Internal);
}

// 注册失败时那条刚建好的连接要拆掉：留着它，下一次 Connect 会在一条状态未知的
// 连接上再握一次手（半开 socket 是这类故障最常见的样子）。
TEST(signaling_link_register_failure_drops_new_connection) {
  Rig rig;
  rig.FailHeartbeat(3000);
  const int drops_before = rig.link.drops;
  rig.link.register_result = Status::Timeout;
  rig.supervisor.Step(4000);
  CHECK_EQ(rig.link.drops, drops_before + 1);
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Reconnecting);
}

// 身份类错误（pin 不符）不许被洗掉：它重试不会变好，但界面/日志必须看到具体原因。
TEST(signaling_link_reports_pin_mismatch_verbatim) {
  Rig rig;
  rig.link.heartbeat_result = Status::PinMismatch;
  rig.supervisor.Step(3000);
  CHECK(rig.supervisor.snapshot().last_status == Status::PinMismatch);
  CHECK(rig.recorder.observed.size() >= 2);  // online → reconnecting
  CHECK(rig.recorder.observed.back().last_status == Status::PinMismatch);
}

// Stop() 之后不再做任何 IO（宿主退出路径上不许再拨号）。
TEST(signaling_link_stop_is_terminal) {
  Rig rig;
  rig.FailHeartbeat(3000);
  rig.supervisor.Stop();
  CHECK_EQ(rig.supervisor.snapshot().state, LinkState::Stopped);
  const int connects_before = rig.link.connects;
  const int beats_before = rig.link.heartbeats;
  for (std::uint64_t now = 4000; now < 200000; now += 1000) {
    const std::uint32_t waited = rig.supervisor.Step(now);
    CHECK(waited >= nycdesk::signaling::kMinStepMs);
  }
  CHECK_EQ(rig.link.connects, connects_before);
  CHECK_EQ(rig.link.heartbeats, beats_before);
}

// 病态配置（heartbeat_ms = 0）不许变成忙转：返回的等待恒 >= kMinStepMs。
TEST(signaling_link_never_returns_zero_wait) {
  FakeLink link;
  SupervisorConfig config;
  config.heartbeat_ms = 0;
  config.jitter_percent = 0;
  LinkSupervisor supervisor(&link, config);
  supervisor.MarkOnline(0);
  CHECK(supervisor.Step(0) >= nycdesk::signaling::kMinStepMs);
  link.heartbeat_result = Status::IoError;
  supervisor.Step(1000000);
  CHECK(supervisor.Step(1000000) >= nycdesk::signaling::kMinStepMs);
}

// 生产默认的抖动必须在 ±percent 带内，且永远 >= 1ms（0 会让心跳线程忙转）。
TEST(signaling_link_default_jitter_stays_in_band) {
  const std::uint32_t base = 4000;
  const std::uint32_t percent = 25;
  for (int sample = 0; sample < 500; ++sample) {
    const std::uint32_t value = DefaultJitter(base, percent);
    CHECK(value >= base - base * percent / 100);
    CHECK(value <= base + base * percent / 100);
    CHECK(value >= 1);
  }
  // percent = 0 = 关抖动（测试与确定性场景）。
  CHECK_EQ(DefaultJitter(base, 0), base);
}
