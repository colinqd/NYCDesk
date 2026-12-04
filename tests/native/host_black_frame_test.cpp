// 全黑帧不许被当成「静止」，健康指标也不许继续报绿（NYCD-133）。
//
// 现场（NYCD-130 实测，Linux/WSLg）：捕获后端交出**合法但全空**的帧（`mean=0 colors=1`），
// 宿主却报 `capture_degraded=0`（健康），并把这帧当「静止画面」跳过
// （`video_static enter` + `video_tx frames=3 bytes=6232`），主控端收到的首帧就是全黑。
//
// 为什么这不是 WSL 特例：会话层的两条判据各自都"没做错事" ——
//   * 静止判定只问「这一帧与上一次发出去的一样不一样」，而全黑帧**当然**一样；
//   * `capture_degraded` 只由「捕获级别降级 / 捕获硬错误 / 编码器建不起来」产生，
//     它从来没有看过**帧的内容**。
// 两条各说各话，于是「一片漆黑」与「一屏静止文档」在宿主日志里长得一模一样。
// 显示器关掉、锁屏隐私屏、GPU 捕获半途失败，都会走进同一个坑。
//
// 本文件就是那只"不依赖 WSL"的复现：注入一个总是交出全黑帧的捕获后端（
// tests/support/uniform_capture_backend.hpp），跑**真的** RunHost（真 TCP、真 SRP、
// 真会话循环、真静止判定），然后只读宿主自己的输出。
//
// 三条用例各自钉一件事：
//   1. 全黑 → 必须降级（`capture_black degraded=1` + `host_state capture_degraded=1`），
//      且**不许**进静止（没有 `video_static enter`，`skipped=` 保持 0）；
//   2. 全黑之后画面回来 → 必须如实说"回来了"，静止判定继续正常工作（不能修成"永不动"）；
//   3. 一直有内容 → 一个字都不许提全黑（证明这条判据不是"永远报黑"）。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"
#include "uniform_capture_backend.hpp"
#include "viewport_ack_truth_platform.hpp"

namespace {

constexpr const char* kPairCode = "133013";
constexpr std::uint16_t kFrameWidth = 64;
constexpr std::uint16_t kFrameHeight = 64;
constexpr std::uint32_t kFps = 20;

struct Run {
  bool started{false};
  bool handshook{false};
  std::uint32_t acquires{0};
  std::string log;
};

// 跑一段真宿主会话：捕获后端按 [black_frames] 先交全黑帧、之后交有内容的棋盘。
// 期间不断 Tick 客户端通道 —— 不推进就让宿主在 ~9s 后自己判死，那时用例看到的"结束"是
// 链路超时，不是它真正在等的那个事件。
Run RunHostFrames(std::uint32_t black_frames, std::uint32_t run_ms) {
  Run run;
  nycdesk::test::UniformCaptureBackend backend(kFrameWidth, kFrameHeight, black_frames);
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = kFps;
  config.video_bitrate_kbps = 2000;
  // 产品默认：静止跳帧开着。被测的正是这条路上「全黑被当成静止」。
  config.static_skip = true;
  config.capture = &backend;
  config.video_duration_ms = run_ms;
  // 假编码器要真的吐包：没有包，`video_tx frames=` 永远是 0，`video_tx_frames == 0`
  // 会一直把帧强行发出去 —— 那样"全黑帧被跳过了"这件事根本不会发生。
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  nycdesk::test::ResetEncoderPacketRecord();

  {
    nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("black"));
    if (capture.active()) {
      nycdesk::test::InProcessHost host;
      run.started = host.Start(config);
      if (run.started && host.channel() != nullptr) {
        run.handshook = host.Handshake(kPairCode);
        // 宿主按 video_duration_ms 自己收工；这一段只负责让会话活着。
        (void)nycdesk::test::PumpUntil(*host.channel(), host.clock(), run_ms + 600, nullptr);
      }
      host.Stop();
    }
    run.log = capture.Read();
  }
  run.acquires = backend.acquires();
  return run;
}

bool Has(const std::string& log, const char* needle) {
  return log.find(needle) != std::string::npos;
}

// 所有以 [prefix] 开头的行里最后一行（同一行格式会打印多次：启动行 + 降级时补报）。
std::string LastLine(const std::string& log, const char* prefix) {
  std::string found;
  std::size_t pos = 0;
  while ((pos = log.find(prefix, pos)) != std::string::npos) {
    const std::size_t end = log.find('\n', pos);
    found = log.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    pos = end == std::string::npos ? log.size() : end + 1;
  }
  return found;
}

// 从一行 `k=v` 里取值（找不到就返回 fallback，断言会把它当成失败）。
std::uint64_t Field(const std::string& line, const char* key, std::uint64_t fallback = 0) {
  const std::string needle = std::string(key) + "=";
  const std::size_t at = line.find(needle);
  if (at == std::string::npos) {
    return fallback;
  }
  return std::strtoull(line.c_str() + at + needle.size(), nullptr, 10);
}

// 会话起没起来：这两条是**前提**，不成立时后面的断言全部无意义（会以"没东西输出"假绿）。
bool SessionWasReal(const Run& run) {
  return run.started && run.handshook && run.acquires > 0;
}

void PrintEvidence(const Run& run) {
  std::printf("  acquires=%u host_state=[%s]\n", static_cast<unsigned>(run.acquires),
              LastLine(run.log, "host_state ").c_str());
  std::printf("  capture_black=[%s]\n", LastLine(run.log, "capture_black frames=").c_str());
  std::printf("  video_tx=[%s]\n", LastLine(run.log, "video_tx ").c_str());
}

}  // namespace

TEST(host_black_frame_all_black_degrades_and_is_not_static) {
  constexpr std::uint32_t kRunMs = 1000;
  const Run run = RunHostFrames(/*black_frames=*/0xFFFFFFFFu, kRunMs);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  // 1) 健康指标必须说话：降级是一次事件，带阈值与累计帧数，能被脚本 grep。
  const std::string degraded = LastLine(run.log, "capture_black degraded=1");
  CHECK(!degraded.empty());
  CHECK_EQ(Field(degraded, "streak"), static_cast<std::uint64_t>(8));  // LadderPolicy 阈值
  CHECK(Field(degraded, "black_frames") >= static_cast<std::uint64_t>(8));

  // 2) 而且它必须写进**脚本读的那一行**：host_state 是 capture_degraded 的唯一出口。
  //    启动行此时是 0（改前/改后都一样：那一刻还没有帧），所以这里取最后一行 ——
  //    "取第一行"正是改前假健康的读法。
  const std::string host_state = LastLine(run.log, "host_state ");
  CHECK_EQ(Field(host_state, "capture_degraded"), static_cast<std::uint64_t>(1));

  // 3) 全黑帧**不得**计入静止：不行 enter、静态跳帧计数保持 0。
  CHECK(!Has(run.log, "video_static enter"));
  CHECK_EQ(Field(LastLine(run.log, "video_tx "), "skipped"), static_cast<std::uint64_t>(0));
  // 4) 但它也不是"什么都没发生"：跳过多少帧有自己的一行账。
  CHECK(Field(LastLine(run.log, "capture_black frames="), "skipped") > 0);
  CHECK_EQ(Field(LastLine(run.log, "capture_black frames="), "degradations"),
           static_cast<std::uint64_t>(1));
}

TEST(host_black_frame_recovers_when_content_returns) {
  // 12 帧全黑（> 阈值 8）之后换成有内容的棋盘：降级必须发生，而且必须能自己解除。
  constexpr std::uint32_t kRunMs = 1500;
  const Run run = RunHostFrames(/*black_frames=*/12, kRunMs);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  CHECK(Has(run.log, "capture_black degraded=1"));
  const std::string left = LastLine(run.log, "capture_black leave");
  CHECK(!left.empty());
  CHECK_EQ(Field(left, "streak"), static_cast<std::uint64_t>(12));

  // 好东西必须存在：画面回来之后**内容静止**仍然要被判成静止（修法不能把静止检测弄死）。
  const std::size_t leave_at = run.log.find("capture_black leave");
  const std::size_t static_at = run.log.find("video_static enter");
  CHECK(static_at != std::string::npos);
  CHECK(leave_at != std::string::npos && static_at != std::string::npos && leave_at < static_at);
  // 有内容的帧真的发出去了（"跳过"不是"什么都不发"的另一条路）。
  CHECK(Field(LastLine(run.log, "video_tx "), "frames") >= static_cast<std::uint64_t>(4));
}

TEST(host_black_frame_content_is_never_reported_black) {
  // 对照：一直有内容。这条用例是"上面两条不是永远红"的证据 —— 判据不许一直报黑。
  constexpr std::uint32_t kRunMs = 1000;
  const Run run = RunHostFrames(/*black_frames=*/0, kRunMs);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  CHECK(!Has(run.log, "capture_black enter"));
  CHECK(!Has(run.log, "capture_black degraded=1"));
  const std::string host_state = LastLine(run.log, "host_state ");
  CHECK_EQ(Field(host_state, "capture_degraded"), static_cast<std::uint64_t>(0));
  // 而且静止跳帧必须照常工作：一屏不变的内容进静止、跳过帧（这正是不该被修掉的行为）。
  CHECK(Has(run.log, "video_static enter"));
  CHECK(Field(LastLine(run.log, "video_tx "), "skipped") > 0);
  CHECK_EQ(Field(LastLine(run.log, "capture_black frames="), "frames"),
           static_cast<std::uint64_t>(0));
}
