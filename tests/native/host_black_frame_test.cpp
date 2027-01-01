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
#include <utility>
#include <vector>

#include "host_log_line.hpp"
#include "host_session_harness.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "uniform_capture_backend.hpp"
#include "viewport_ack_truth_platform.hpp"

namespace {

constexpr const char* kPairCode = "133013";
constexpr std::uint16_t kFrameWidth = 64;
constexpr std::uint16_t kFrameHeight = 64;
constexpr std::uint32_t kFps = 20;

// 会话本身的结局（started / handshook / log）由 support 给；这里只多挂一个这条用例
// 要断言的事实：宿主到底拉了多少帧（"没降级"必须配"真的在取帧"，见 Acquire 的注释）。
struct Run : nycdesk::test::HostSession {
  std::uint32_t acquires{0};
};

// 跑一段真宿主会话：捕获后端按 [black_frames] 先交 [kind] 帧、之后交有内容的棋盘。
// [ladder] 非空时按它注入级别表 —— 连黑降级的「阶梯往下走」要靠它才有一档可降。
Run RunHostFrames(std::uint32_t black_frames, std::uint32_t run_ms,
                  nycdesk::test::UniformFrameKind kind = nycdesk::test::UniformFrameKind::kBlack,
                  std::vector<nycdesk::CaptureLevel> ladder = {}, std::uint32_t max_width = 0) {
  nycdesk::test::UniformCaptureBackend backend(kFrameWidth, kFrameHeight, black_frames, kind);
  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.video = true;
  config.video_fps = kFps;
  config.video_bitrate_kbps = 2000;
  // 产品默认：静止跳帧开着。被测的正是这条路上「全黑被当成静止」。
  config.static_skip = true;
  config.capture = &backend;
  config.capture_ladder = std::move(ladder);
  // 降规格（NYCD-150）：给了 max_width 就真的挂上缩放后端 —— 那条路上"判黑看源帧、
  // 发出去的是缩放器的另一块内存"，两者可以一黑一亮。
  config.scale.max_width = max_width;
  config.frame_scaler = (max_width != 0) ? nycdesk::test::RecordingFrameScaler() : nullptr;
  config.video_duration_ms = run_ms;
  // 假编码器要真的吐包：没有包，`video_tx frames=` 永远是 0，`video_tx_frames == 0`
  // 会一直把帧强行发出去 —— 那样"全黑帧被跳过了"这件事根本不会发生。
  nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
  nycdesk::test::ResetEncoderPacketRecord();

  Run run;
  nycdesk::test::RunHostSession(config, "black", &run);
  run.acquires = backend.acquires();
  return run;
}

using nycdesk::test::Field;
using nycdesk::test::HasLine;
using nycdesk::test::LastLine;

// 会话起没起来：这两条是**前提**，不成立时后面的断言全部无意义（会以"没东西输出"假绿）。
bool SessionWasReal(const Run& run) {
  return run.started && run.handshook && run.acquires > 0;
}

void PrintEvidence(const Run& run) {
  for (std::size_t at = run.log.find("capture_fallback"); at != std::string::npos;
       at = run.log.find("capture_fallback", at + 1)) {
    std::printf("  fallback=[%s]\n", LastLine(run.log.substr(at), "capture_fallback ").c_str());
  }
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
  CHECK(!HasLine(run.log, "video_static enter"));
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

  CHECK(HasLine(run.log, "capture_black degraded=1"));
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

  CHECK(!HasLine(run.log, "capture_black enter"));
  CHECK(!HasLine(run.log, "capture_black degraded=1"));
  const std::string host_state = LastLine(run.log, "host_state ");
  CHECK_EQ(Field(host_state, "capture_degraded"), static_cast<std::uint64_t>(0));
  // 而且静止跳帧必须照常工作：一屏不变的内容进静止、跳过帧（这正是不该被修掉的行为）。
  CHECK(HasLine(run.log, "video_static enter"));
  CHECK(Field(LastLine(run.log, "video_tx "), "skipped") > 0);
  CHECK_EQ(Field(LastLine(run.log, "capture_black frames="), "frames"),
           static_cast<std::uint64_t>(0));
}

// ---------------------------------------------------------------------------
// NYCD-148：另外两种「远端没有画面」必须进同一本账，而且连黑要**真的**换捕获后端
// ---------------------------------------------------------------------------

// 「暗到看不清」：非黑占比 4.7%（过 2% 判据 → UniformBlack 判不出来），整屏平均 luma ≈0.9。
// 现场的同形是 `capture_black frames=0` 与 `video_static skipped=1368` 并存 —— 对端看到的是
// 一片黑，三层指标全是 0。
TEST(host_black_frame_dark_capture_is_counted_not_static) {
  constexpr std::uint32_t kRunMs = 1200;
  const Run run = RunHostFrames(/*black_frames=*/0xFFFFFFFFu, kRunMs,
                                nycdesk::test::UniformFrameKind::kDark);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  const std::string enter = LastLine(run.log, "capture_black enter");
  CHECK(!enter.empty());  // 改前：这一行根本不存在（verdict=Content）
  // 判据必须说清「是哪种黑」：verdict 仍是 Content（占比判据放它过去），**均值**才是本次
  // 的判据 —— 这两个字段同现，读日志的人才知道下一次该改哪一侧。
  CHECK(enter.find("verdict=Content") != std::string::npos);
  CHECK(Field(enter, "luma_mean") <= 12);  // kUnreadableLumaMean
  CHECK(Field(enter, "non_black") <= 2);   // 占比读数（整数截断）仍在判据附近，不是 50%
  // 而且它必须写进脚本读的那一行。
  CHECK_EQ(Field(LastLine(run.log, "host_state "), "capture_degraded"), static_cast<std::uint64_t>(1));
  // 暗帧不许被当成「一屏静止的桌面」。
  CHECK(!HasLine(run.log, "video_static enter"));
}

// 缓冲不合法（NoData）：绝不能送进编码器（那一下是按 stride×height 读整帧），
// 但也绝不能静默 —— 改前它既不计数也不降级，与「健康」无法区分。
TEST(host_black_frame_short_buffer_is_counted_and_not_encoded) {
  constexpr std::uint32_t kRunMs = 1200;
  const Run run = RunHostFrames(/*black_frames=*/0xFFFFFFFFu, kRunMs,
                                nycdesk::test::UniformFrameKind::kShortBuffer);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  const std::string unusable = LastLine(run.log, "capture_unusable frames=");
  CHECK(!unusable.empty());
  CHECK(unusable.find("verdict=NoData") != std::string::npos);
  CHECK(LastLine(run.log, "capture_black enter").find("verdict=NoData") != std::string::npos);
  CHECK_EQ(Field(LastLine(run.log, "host_state "), "capture_degraded"), static_cast<std::uint64_t>(1));
  // 「没送进编码器」必须配「真的没送」：提交计数在整段会话里保持 0。
  CHECK_EQ(Field(LastLine(run.log, "video_tx "), "submitted"), static_cast<std::uint64_t>(0));
}

// 连黑到阈值必须**换档**（改前只报 capture_degraded=1，捕获后端一动不动）。
TEST(host_black_frame_degrades_steps_down_the_ladder) {
  constexpr std::uint32_t kRunMs = 1500;
  std::vector<nycdesk::CaptureLevel> ladder = {nycdesk::CaptureLevel::WgcDisplay,
                                                       nycdesk::CaptureLevel::GdiDesktop};
  const Run run = RunHostFrames(/*black_frames=*/0xFFFFFFFFu, kRunMs,
                                nycdesk::test::UniformFrameKind::kBlack, std::move(ladder));
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  const std::string fallback = LastLine(run.log, "capture_fallback ");
  CHECK(!fallback.empty());
  CHECK(fallback.find("reason=black_frames") != std::string::npos);
  CHECK(fallback.find("to=gdi") != std::string::npos);
}

// ---------------------------------------------------------------------------
// NYCD-150：判黑必须也落在**真正送进编码器的那块 buffer** 上
// ---------------------------------------------------------------------------
//
// 现场（2026-12-05）：手机端全黑，而宿主 `capture_black frames=0`、`capture_degraded=0`、
// `video_static` 一切照常 —— 三层指标全绿。机制：判黑看的是**源帧**，而 CPU 缩放会把要发
// 出去的 pixels 换成另一块内存（`scaled_frame`）。缩放器交出一块尺寸正确、内容全 0 的缓冲
// （未初始化的目标 buffer / HALFTONE 目标 DC 没配好 / GPU 读回失败后填零）时，源帧有内容，
// 于是判据与被判对象不是同一块内存，而对端拿到的是纯黑。
//
// 本用例注入的正是这种缩放器：源 = 有内容的棋盘，缩放输出 = 全 0。三条断言：
//   1. 必须进账（`capture_scale_black`，且 `src_luma` 高、`sent_luma` 低 —— 两者同现才说明
//      是"源好、送出去的坏"，不是"本来就黑"）；
//   2. 必须写进脚本读的那一行（`host_state capture_degraded=1`）；
//   3. 必须自愈：停用缩放这一跳（`video_scale disabled=1`），并且之后的帧**真的**发出去了。
//
// 第 3 条的配重是"好东西存在"：如果修法只是把帧丢掉，`video_tx frames=` 会停在 0 ——
// 那不是修好，是把画面彻底停了。
TEST(host_black_frame_scaler_output_is_judged_before_encode) {
  constexpr std::uint32_t kRunMs = 1500;
  nycdesk::test::SetRecordingScalerEmitsBlack(true);
  const Run run = RunHostFrames(/*black_frames=*/0, kRunMs,
                                nycdesk::test::UniformFrameKind::kContent, {}, /*max_width=*/32);
  nycdesk::test::SetRecordingScalerEmitsBlack(false);
  PrintEvidence(run);
  for (std::size_t at = run.log.find("capture_scale_black"); at != std::string::npos;
       at = run.log.find("capture_scale_black", at + 1)) {
    std::printf("  scale_black=[%s]\n", LastLine(run.log.substr(at), "capture_scale_black ").c_str());
  }
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }

  const std::string line = LastLine(run.log, "capture_scale_black frames=");
  CHECK(!line.empty());  // 改前：这一行根本不存在（判的是源帧，源帧有内容）
  // 源亮、送出黑 —— 两个数同现才说明判据落在了"另一块内存"上。
  CHECK(Field(line, "src_luma") > 30);
  CHECK(Field(line, "sent_luma") <= 12);  // kUnreadableLumaMean
  CHECK(line.find("sent=32x32") != std::string::npos);
  // 健康指标必须说话（脚本读的那一行）。
  CHECK_EQ(Field(LastLine(run.log, "host_state "), "capture_degraded"), static_cast<std::uint64_t>(1));
  // 自愈：停用缩放这一跳，并且之后的整帧**真的**发出去了。
  CHECK(HasLine(run.log, "video_scale disabled=1"));
  CHECK(Field(LastLine(run.log, "video_tx "), "frames") >= static_cast<std::uint64_t>(1));
}

// 源帧本身就是全黑时，缩放器没有把画面变黑（NYCD-506）：GDI 实测桌面瞬黑 0.5s 触发
// capture_scale_black 并永久停用缩放（编码器退回 1920×1080，自适应宽度上限失效）。
// 判据：缩放确实在跑（video_scale 行），源黑照旧进 capture_black 账，但不得归罪缩放器。
TEST(host_black_frame_black_source_does_not_disable_scaler) {
  constexpr std::uint32_t kRunMs = 1200;
  nycdesk::test::SetRecordingScalerResamples(true);
  const Run run = RunHostFrames(/*black_frames=*/0xFFFFFFFFu, kRunMs,
                                nycdesk::test::UniformFrameKind::kBlack, {}, /*max_width=*/32);
  nycdesk::test::SetRecordingScalerResamples(false);
  PrintEvidence(run);
  CHECK(SessionWasReal(run));
  if (!SessionWasReal(run)) {
    return;
  }
  CHECK(HasLine(run.log, "video_scale src=64x64"));
  CHECK(Field(LastLine(run.log, "capture_black frames="), "frames") > 0);
  CHECK(!HasLine(run.log, "capture_scale_black"));
  CHECK(!HasLine(run.log, "video_scale disabled=1"));
}
