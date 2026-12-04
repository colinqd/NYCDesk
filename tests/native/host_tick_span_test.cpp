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

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "host_log_line.hpp"
#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/tick_span.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "session_probe.hpp"
#include "stalling_capture_backend.hpp"
#include "stdout_capture.hpp"
#include "viewport_ack_truth_platform.hpp"

namespace {

using nycdesk::test::Field;
using nycdesk::test::HasLine;
using nycdesk::test::LastLine;

constexpr const char* kPairCode = "134013";
constexpr std::uint16_t kFrameWidth = 64;
constexpr std::uint16_t kFrameHeight = 64;
constexpr std::uint32_t kFps = 10;

struct Run {
  bool started{false};
  bool handshook{false};
  std::string log;
};

std::vector<nycdesk::CaptureLevel> DefaultLadder() {
  return {nycdesk::CaptureLevel::WgcDisplay, nycdesk::CaptureLevel::GdiDesktop};
}

// 用给定后端跑一段真宿主会话（真 TCP、真 SRP、真会话循环），取回宿主的 stdout。
// forced = 命令行给了 `--capture <level>`：只试那一档，超时也不许换后端。
Run RunHostWith(nycdesk::test::StallingCaptureBackend& backend, std::uint32_t run_ms,
                bool forced = false) {
  Run run;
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

  {
    nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath(forced ? "tick_forced" : "tick_span"));
    if (capture.active()) {
      nycdesk::test::InProcessHost host;
      run.started = host.Start(config);
      if (run.started && host.channel() != nullptr) {
        run.handshook = host.Handshake(kPairCode);
        (void)nycdesk::test::PumpUntil(*host.channel(), host.clock(), run_ms + 600, nullptr);
      }
      host.Stop();
    }
    run.log = capture.Read();
  }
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
  const Run run = RunHostWith(backend, 2600);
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
  const Run run = RunHostWith(backend, 1200);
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
  const Run run = RunHostWith(backend, 1500);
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

TEST(host_tick_span_forced_level_never_switches_backend) {
  // `--capture X` 是显式选择：超时也不许偷偷换后端（否则「查 WGC 的问题」变成「看到的是 GDI」）。
  nycdesk::test::StallingCaptureBackend backend(kFrameWidth, kFrameHeight);
  backend.FailAfter(0, nycdesk::Status::Busy);
  const Run run = RunHostWith(backend, 1200, /*forced=*/true);
  CHECK(run.started);
  CHECK(run.handshook);
  const std::string fallback = LastLine(run.log, "capture_fallback ");
  std::printf("  forced capture_fallback=[%s]\n", fallback.c_str());
  CHECK(fallback.find("to=none") != std::string::npos);
  CHECK(fallback.find("forced=1") != std::string::npos);
}
