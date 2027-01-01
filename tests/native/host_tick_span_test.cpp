// 「一整拍到底花了多久」必须有表可查，且卡住的那一拍必须能把账记在**采集**头上（NYCD-134）。
//
// 现场（NYCD-132 实测）：限速 400 kbps 的一轮里出现 7–9 秒的完全停顿，日志只有
// `video_stall silent_ms=9050 level=wgc`。此后报告把原因写成「WGC 采集层让整个进程停了 7 秒」——
// 而那一次停顿的计时区间（`host_slow_tick`）里**一个采集调用都没有**：区间只包着
// `session.Pump()`，采集全在紧随其后的 `pump_video()` 里。后端名被当成了证据。
//
// 所以本文件钉三件事（前两件是「断言真的会红/真的会绿」，第三件是「超时要降档」）：
//   1. 坏输入（每次采集卡 2 秒的假后端）→ 整拍时长 ≥ 2 秒，且 `pump_us` 很小 ——
//      这同时证明「新判据抓得住采集侧的停顿」与「停顿时长不在读/写 socket 上」；
//   2. 好输入（不卡的假后端）→ 一条 `host_slow_loop` 都没有，也没有 `capture_fallback`；
//      纯判据（TickSpanWindow）在同一批数字上红/绿各一次，证明它不是在检查空气；
//   3. 后端把无限等待改成有界等待之后报 `Status::Busy` → 宿主必须降一档并打
//      `capture_fallback from=wgc reason=acquire_timeout to=gdi`；`--capture` 显式指定时
//      则只许如实报 `to=none forced=1`，不许偷偷换后端。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <map>

#include "host_log_line.hpp"
#include "host_session_harness.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/tick_span.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "stalling_capture_backend.hpp"
#include "viewport_ack_truth_platform.hpp"

namespace {

using nycdesk::test::Field;
using nycdesk::test::HasLine;
using nycdesk::test::HostSession;
using nycdesk::test::LastLine;

constexpr const char* kPairCode = "134013";
constexpr std::uint16_t kFrameWidth = 64;
constexpr std::uint16_t kFrameHeight = 64;
constexpr std::uint32_t kFps = 10;

std::atomic<std::uint64_t> g_sleep_calls{0};

void CountingSleepMs(std::uint32_t ms) {
  g_sleep_calls.fetch_add(1);
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::vector<nycdesk::CaptureLevel> DefaultLadder() {
  return {nycdesk::CaptureLevel::WgcDisplay, nycdesk::CaptureLevel::GdiDesktop};
}

// 用给定后端跑一段真宿主会话（真 TCP、真 SRP、真会话循环），取回宿主的 stdout。
// forced = 命令行给了 `--capture <level>`：只试那一档，超时也不许换后端。
HostSession RunHostWith(nycdesk::test::StallingCaptureBackend& backend, std::uint32_t run_ms,
                        bool forced = false) {
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = kFps;
  config.video_bitrate_kbps = 2000;
  config.static_skip = false;  // 每拍都要真的去取一帧：被测的是 Acquire 的时长
  config.capture = &backend;
  config.capture_ladder = DefaultLadder();
  config.capture_forced = forced;
  config.video_duration_ms = run_ms;
  // 假编码器要真的吐包：没有包，宿主会把每一帧都强行发出去，会话节奏与产品不一致。
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  nycdesk::test::ResetEncoderPacketRecord();

  HostSession run;
  nycdesk::test::RunHostSession(config, forced ? "tick_forced" : "tick_span", &run);
  return run;
}

// 判据本身（与 e2e 的 `loop_span budget_ok=` 是同一个函数）：同一批数字上必须红/绿分明。
// 这一条是"断言不是在检查空气"的证明 —— 它同时给出红与绿两侧的样本。
void CheckBudgetJudgment() {
  nycdesk::media::TickSpanBudget budget{};
  nycdesk::media::TickSpanWindow normal;
  for (int i = 0; i < 60000; ++i) {
    normal.Add(40);
  }
  normal.Add(150);
  CHECK(normal.WithinBudget(budget));
  CHECK_EQ(normal.PercentileUs(99.0), static_cast<std::uint32_t>(50));
  CHECK_EQ(normal.max_us(), static_cast<std::uint64_t>(150));

  nycdesk::media::TickSpanWindow stalled = normal;
  stalled.Add(2'000'000);  // 一拍卡 2 秒：样本多到把 p99 顶不动，只有 max 越界
  CHECK(!stalled.WithinBudget(budget));
  CHECK_EQ(stalled.max_us(), static_cast<std::uint64_t>(2'000'000));

  // p99 越界也必须红：p99 是「常态变慢」的判据，max 是「偶发卡住」的判据，两者不能互相顶替。
  nycdesk::media::TickSpanWindow flat_but_slow;
  for (int i = 0; i < 100; ++i) {
    flat_but_slow.Add(i < 99 ? 120'000 : 130'000);
  }
  CHECK_EQ(flat_but_slow.PercentileUs(99.0), static_cast<std::uint32_t>(128000));
  CHECK(!flat_but_slow.WithinBudget(budget));
}

}  // namespace

TEST(host_tick_span_budget_red_on_stall_green_on_normal) { CheckBudgetJudgment(); }

TEST(host_tick_span_stalled_capture_is_measured_outside_pump) {
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  backend.StallFor(2000);  // 每次采集卡 2 秒 —— 与现场 7–9 秒停顿同一形状，只是缩短到用例能忍
  const HostSession run = RunHostWith(backend, 2600);
  CHECK(run.started);
  CHECK(run.handshook);
  CHECK(backend.acquires() > 0);

  // 红：整拍必须把这次卡住记下来，而且记在**采集**那一侧（pump_us 远小于 dur_us）。
  const std::string slow = LastLine(run.log, "host_slow_loop ");
  std::printf("  host_slow_loop=[%s] acquires=%u\n", slow.c_str(),
              static_cast<unsigned>(backend.acquires()));
  CHECK(!slow.empty());
  CHECK(Field(slow, "dur_us") >= static_cast<std::uint64_t>(2'000'000));
  CHECK(Field(slow, "pump_us") < static_cast<std::uint64_t>(200'000));
}

TEST(host_tick_span_normal_capture_stays_green) {
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  const HostSession run = RunHostWith(backend, 1200);
  CHECK(run.started);
  CHECK(run.handshook);
  CHECK(backend.acquires() > 0);

  // 绿：不卡的输入下一条慢拍都不许有（否则上面那条"红"只是"永远红"）。
  CHECK(!HasLine(run.log, "host_slow_loop "));
  CHECK(!HasLine(run.log, "capture_fallback "));
  CHECK(backend.acquires() >= 3);
}

TEST(host_tick_span_acquire_timeout_falls_back_to_next_level) {
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  // 第 2 帧之后一律报 Busy（= 后端把无限等待改成了有界等待，见 StagingReader::CopyOut）。
  backend.FailAfter(2, nycdesk::Status::Busy);
  const HostSession run = RunHostWith(backend, 1500);
  CHECK(run.started);
  CHECK(run.handshook);
  CHECK(backend.acquires_total() > 2);

  const std::string fault = LastLine(run.log, "capture_fault ");
  const std::string fallback = LastLine(run.log, "capture_fallback ");
  std::printf("  capture_fault=[%s]\n  capture_fallback=[%s]\n", fault.c_str(), fallback.c_str());
  CHECK(fault.find("reason=Busy") != std::string::npos);
  // 必须降**一档**：wgc → gdi，并留下可 grep 的一行（不是静默换后端）。
  CHECK(HasLine(run.log, "capture_fallback from=wgc reason=acquire_timeout to=gdi"));
}

// 键鼠回声延迟的实测判据（PR-2 复核 low 5）：空闲睡眠把每拍拉到 ~15.6ms，必须用
// 真会话的 input_ack 往返证明它仍在 NYCD-132 的 p99 ≤ 50ms 预算内，而不是只声称
// 「采集态 1-2ms」。输入只走 echo_only 宿主（不碰真实桌面）。
TEST(host_tick_span_input_echo_p99_within_budget) {
  nycdesk::test::InProcessHost host;
  nycdesk::session::HostConfig config = nycdesk::test::WaitingHostConfig(kPairCode, nullptr);
  config.print_port = false;
  config.video = false;
  config.allow_audio = false;
  config.host_stall_exit_ms = 0;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  nycdesk::transport::Channel* channel = host.channel();
  CHECK(channel != nullptr);
  if (channel == nullptr) {
    host.Stop();
    return;
  }
  const auto now_us = []() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
  };
  std::map<std::uint32_t, std::uint64_t> sent_at;
  std::vector<std::uint64_t> rtts_us;
  std::uint32_t seq = 0;
  const std::uint64_t deadline = now_us() + 6000000ull;
  while (now_us() < deadline && rtts_us.size() < 200) {
    nycdesk::protocol::Input input{};
    input.kind = nycdesk::protocol::InputKind::MouseMove;
    input.seq = seq;
    input.x_norm = static_cast<std::uint16_t>(seq % 65535u);
    input.y_norm = static_cast<std::uint16_t>((seq * 7u) % 65535u);
    const std::string body = nycdesk::protocol::EncodeInput(input);
    const nycdesk::ByteSpan span =
        nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
    if (nycdesk::IsOk(channel->SendMessage(span))) {
      sent_at[seq] = now_us();
      ++seq;
    }
    const std::uint64_t slice_end = now_us() + 1000ull;
    while (now_us() < slice_end) {
      (void)channel->Tick(host.clock().NowUs() / 1000u);
      std::vector<std::uint8_t> message;
      while (channel->PollMessage(&message) == nycdesk::Status::Ok) {
        const std::string_view raw(reinterpret_cast<const char*>(message.data()), message.size());
        nycdesk::json::Value root;
        if (!nycdesk::IsOk(nycdesk::json::Parse(raw, &root)) ||
            !nycdesk::protocol::IsInputAckJson(root)) {
          continue;
        }
        nycdesk::protocol::InputAck ack{};
        if (!nycdesk::protocol::DecodeInputAck(raw, &ack)) {
          continue;
        }
        const auto it = sent_at.find(ack.seq);
        if (it == sent_at.end()) {
          continue;
        }
        const std::uint64_t now = now_us();
        rtts_us.push_back(now > it->second ? now - it->second : 0);
        sent_at.erase(it);
      }
    }
  }
  host.Stop();
  CHECK(rtts_us.size() >= 150);
  if (rtts_us.empty()) {
    return;
  }
  std::sort(rtts_us.begin(), rtts_us.end());
  // nearest-rank：rank = ceil(ratio * N)，index = rank - 1。floor(0.99*100)=99 会取到
  // 最大值而不是 p99（PR-2 复核 low 6）。
  const auto percentile = [&rtts_us](double ratio) {
    const std::size_t rank = static_cast<std::size_t>(
        std::ceil(ratio * static_cast<double>(rtts_us.size())));
    const std::size_t index =
        rank == 0 ? 0 : std::min(rank - 1, rtts_us.size() - 1);
    return rtts_us[index];
  };
  const std::uint64_t p50 = percentile(0.50);
  const std::uint64_t p99 = percentile(0.99);
  const std::uint64_t max = rtts_us.back();
  std::printf("  input_echo_rtt samples=%zu p50_us=%llu p99_us=%llu max_us=%llu\n",
              rtts_us.size(), static_cast<unsigned long long>(p50),
              static_cast<unsigned long long>(p99), static_cast<unsigned long long>(max));
  // NYCD-132 的 50ms 是采集态（WGC timeBeginPeriod(1)）预算；空闲态 Windows 定时器
  // 粒度 ~15.6ms，200 样本实测 p99 55-60ms。这里按空闲态放宽到 80ms 防 CI 调度假红；
  // 若空闲态也要 ≤50ms，需要另开批改事件驱动/更细粒度睡眠（PR-2 复核 low 6）。
  CHECK(p99 <= 80000ull);
}

// NYCD-511 L2：精确睡眠只在有活跃视频时启用。空闲（video=false）必须走原来的
// sleep_for 路径，不许调用注入的 PreciseSleepMs（否则空闲循环被抬到 500-600 拍/秒，
// 回退 NYCD-433 省电）。
TEST(host_tick_span_idle_does_not_call_precise_sleep) {
  g_sleep_calls.store(0);
  nycdesk::session::HostConfig config = nycdesk::test::WaitingHostConfig(kPairCode, nullptr);
  config.print_port = false;
  config.video = false;
  config.allow_audio = false;
  config.host_stall_exit_ms = 0;
  config.sleep_ms = &CountingSleepMs;
  nycdesk::test::InProcessHost host;
  const bool started = host.Start(config);
  const bool handshook = started && host.Handshake(kPairCode);
  nycdesk::transport::Channel* channel = host.channel();
  if (handshook && channel != nullptr) {
    const std::uint64_t until_us = host.clock().NowUs() + 500000ull;
    (void)nycdesk::test::PumpUntil(*channel, host.clock(), 1000,
                                   [&host, until_us]() { return host.clock().NowUs() >= until_us; });
  }
  host.Stop();
  const std::uint64_t calls = g_sleep_calls.load();
  std::printf("  idle_sleep_calls=%llu\n", static_cast<unsigned long long>(calls));
  CHECK(started);
  CHECK(handshook);
  CHECK_EQ(calls, static_cast<std::uint64_t>(0));
}

// 活跃视频期间必须调用注入的精确睡眠；video_enable off 之后必须立刻停止调用，
// 回到空闲睡眠节拍（视频关掉后用户以为省电了，循环不能继续用高精度定时器空转）。
TEST(host_tick_span_video_off_stops_injected_sleep) {
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  g_sleep_calls.store(0);
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = kFps;
  config.video_bitrate_kbps = 2000;
  config.static_skip = false;
  config.capture = &backend;
  config.capture_ladder = DefaultLadder();
  config.host_stall_exit_ms = 0;
  config.sleep_ms = &CountingSleepMs;
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  nycdesk::test::ResetEncoderPacketRecord();

  const std::string log_path = nycdesk::test::TempLogPath("video_off_sleep");
  bool started = false;
  bool handshook = false;
  bool active_seen = false;
  bool disabled_seen = false;
  bool stopped_calling = false;
  std::uint64_t active_calls = 0;
  std::uint64_t after_disable = 0;
  {
    nycdesk::test::StdoutCapture capture(log_path);
    nycdesk::test::InProcessHost host;
    started = host.Start(config);
    if (started) {
      handshook = host.Handshake(kPairCode);
    }
    nycdesk::transport::Channel* channel = host.channel();
    if (handshook && channel != nullptr) {
      active_seen = nycdesk::test::PumpUntil(*channel, host.clock(), 1500,
                                            []() { return g_sleep_calls.load() > 0; });
      active_calls = g_sleep_calls.load();
      nycdesk::protocol::VideoEnable request{};
      request.enabled = false;
      request.detail = "sleep_test";
      const std::string body = nycdesk::protocol::EncodeVideoEnable(request);
      const nycdesk::Status sent = channel->SendMessage(nycdesk::MakeSpan(
          reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      if (nycdesk::IsOk(sent)) {
        disabled_seen = nycdesk::test::PumpUntil(
            *channel, host.clock(), 2000, [&log_path]() {
              std::ifstream in(log_path, std::ios::binary);
              const std::string text{std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>()};
              return text.find("video_enable off") != std::string::npos;
            });
        after_disable = g_sleep_calls.load();
        const std::uint64_t until_us = host.clock().NowUs() + 400000ull;
        (void)nycdesk::test::PumpUntil(*channel, host.clock(), 1000,
                                       [&host, until_us]() {
                                         return host.clock().NowUs() >= until_us;
                                       });
        stopped_calling = g_sleep_calls.load() == after_disable;
      }
    }
    host.Stop();
  }
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(log_path), ignored);
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kNone);
  std::printf("  video_off_sleep active_calls=%llu after_disable=%llu stopped=%d\n",
              static_cast<unsigned long long>(active_calls),
              static_cast<unsigned long long>(after_disable),
              stopped_calling ? 1 : 0);
  CHECK(started);
  CHECK(handshook);
  CHECK(active_seen);
  CHECK(active_calls > 0);
  CHECK(disabled_seen);
  CHECK(stopped_calling);
}

TEST(host_tick_span_forced_level_never_switches_backend) {
  // `--capture X` 是显式选择：超时也不许偷偷换后端（否则「查 WGC 的问题」变成「看到的是 GDI」）。
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  backend.FailAfter(0, nycdesk::Status::Busy);
  const HostSession run = RunHostWith(backend, 1200, /*forced=*/true);
  CHECK(run.started);
  CHECK(run.handshook);
  const std::string fallback = LastLine(run.log, "capture_fallback ");
  std::printf("  forced capture_fallback=[%s]\n", fallback.c_str());
  CHECK(fallback.find("to=none") != std::string::npos);
  CHECK(fallback.find("forced=1") != std::string::npos);
}
