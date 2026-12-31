// H.264 录像器单测：状态机（等待关键帧 → 录制 → 封装 → idle/failed）、关键帧节拍与超时、
// 队列溢出、写入失败、分辨率/参数集变化保留已录部分、摄像头流停止/会话结束收尾、
// 唯一命名与目录校验。默认写入端用真实 Mp4Muxer；需要确定性阻塞/报错的用例注入假写入端。

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "mp4_fixture.hpp"
#include "nycdesk/media/h264_recorder.hpp"
#include "nycdesk/media/mp4_muxer.hpp"
#include "poll_until.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::EnsureRecordingDirectory;
using nycdesk::media::H264Recorder;
using nycdesk::media::H264RecordingWriter;
using nycdesk::media::Mp4Muxer;
using nycdesk::media::RecordingKind;
using nycdesk::media::RecordingOptions;
using nycdesk::media::RecordingSnapshot;
using nycdesk::media::RecordingState;
using nycdesk::media::RecordingWriterFactory;
using nycdesk::test::PathExists;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::WaitUntil;
using namespace nycdesk_test::mp4;

constexpr std::uint64_t kEpochMs = 1'700'000'000'000ull;

bool WaitState(const H264Recorder& recorder, RecordingState wanted, std::uint32_t timeout_ms = 3000) {
  return WaitUntil([&recorder, wanted]() { return recorder.Snapshot().state == wanted; },
                   timeout_ms);
}

bool ContainsState(const std::vector<RecordingState>& states, RecordingState wanted) {
  for (const RecordingState value : states) {
    if (value == wanted) {
      return true;
    }
  }
  return false;
}

struct FakeWriterState {
  std::mutex mutex;
  std::condition_variable cv;
  bool block_writes{false};
  bool blocked{false};
  bool release{false};
  Status open_status{Status::Ok};
  Status write_status{Status::Ok};
  Status finish_status{Status::Ok};
  int open_calls{0};
  int write_calls{0};
  int finish_calls{0};
  int abort_calls{0};
  std::size_t last_sample_size{0};
  std::string opened_path;
  std::string final_path;
  std::uint64_t duration_ms{0};
};

class FakeWriter final : public H264RecordingWriter {
 public:
  explicit FakeWriter(std::shared_ptr<FakeWriterState> state) : state_(std::move(state)) {}

  Status Open(const std::string& final_path) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ++state_->open_calls;
    state_->opened_path = final_path;
    return state_->open_status;
  }

  Status WriteSample(const std::uint8_t* /*annexb*/, std::size_t size, std::uint64_t /*pts_us*/,
                     bool /*keyframe*/) override {
    std::unique_lock<std::mutex> lock(state_->mutex);
    ++state_->write_calls;
    if (state_->block_writes) {
      state_->blocked = true;
      state_->cv.notify_all();
      state_->cv.wait(lock, [this]() { return state_->release || !state_->block_writes; });
    }
    state_->last_sample_size = size;
    return state_->write_status;
  }

  Status Finish(std::uint64_t /*end_pts_us*/) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ++state_->finish_calls;
    if (nycdesk::IsOk(state_->finish_status)) {
      state_->final_path = state_->opened_path;
      state_->duration_ms = 123;
    }
    return state_->finish_status;
  }

  void Abort() override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ++state_->abort_calls;
  }

  const std::string& final_path() const override { return state_->final_path; }

  std::uint64_t duration_ms() const override { return state_->duration_ms; }

 private:
  std::shared_ptr<FakeWriterState> state_;
};

RecordingWriterFactory MakeFactory(const std::shared_ptr<FakeWriterState>& state) {
  return [state]() { return std::unique_ptr<H264RecordingWriter>(new FakeWriter(state)); };
}

}  // namespace

TEST(h264_recorder_records_and_saves_mp4) {
  ScratchDirectory scratch("nycd499-rec");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  std::mutex states_mutex;
  std::vector<RecordingState> states;
  recorder.SetStateCallback([&](RecordingState state) {
    std::lock_guard<std::mutex> lock(states_mutex);
    states.push_back(state);
  });

  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kWaitingKeyframe);
  CHECK(recorder.path().empty());
  CHECK(recorder.message().empty());
  // 等待关键帧期间只缓存参数集/忽略非关键帧：不建文件。
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x21);
  recorder.OfferFrame(delta.data(), delta.size(), false, 1'000'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kWaitingKeyframe);

  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x11);
  recorder.OfferFrame(key.data(), key.size(), true, 1'000'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kRecording);
  CHECK_EQ(recorder.Snapshot().width, 320u);
  CHECK_EQ(recorder.Snapshot().height, 240u);

  const std::vector<std::uint8_t> delta1 = MakeDeltaAu(0x22);
  const std::vector<std::uint8_t> delta2 = MakeDeltaAu(0x33);
  recorder.OfferFrame(delta1.data(), delta1.size(), false, 1'033'333);
  recorder.OfferFrame(delta2.data(), delta2.size(), false, 1'066'666);
  // 录制中 duration_ms 实时为首末样本差（不是恒 0；封装完成后才是 MP4 时长）。
  CHECK_EQ(recorder.Snapshot().duration_ms, 66u);
  CHECK(nycdesk::IsOk(recorder.Stop(1'100'000)));
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK_EQ(recorder.Snapshot().frames, 3u);
  CHECK_EQ(recorder.Snapshot().duration_ms, 100u);
  const std::uint64_t expected_bytes = key.size() + delta1.size() + delta2.size();
  CHECK_EQ(recorder.Snapshot().bytes, expected_bytes);
  CHECK(recorder.message().empty());

  const std::string path = recorder.path();
  CHECK(!path.empty());
  const std::filesystem::path expected =
      scratch.root / ("NYCDesk-screen-" + std::to_string(kEpochMs) + ".mp4");
  CHECK(std::filesystem::u8path(path) == expected);
  CHECK(PathExists(std::filesystem::u8path(path)));
  CHECK(!PathExists(std::filesystem::u8path(path + ".part")));
  CHECK(Mp4Muxer::VerifyFile(path, nullptr));

  std::lock_guard<std::mutex> lock(states_mutex);
  CHECK(ContainsState(states, RecordingState::kWaitingKeyframe));
  CHECK(ContainsState(states, RecordingState::kRecording));
  CHECK(ContainsState(states, RecordingState::kFinalizing));
  CHECK(ContainsState(states, RecordingState::kIdle));
  CHECK(states.size() >= 4u);
}

TEST(h264_recorder_keyframe_poll_retries_and_times_out) {
  ScratchDirectory scratch("nycd499-poll");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));

  bool send = false;
  CHECK(recorder.PollKeyframeRequest(1000, &send));
  CHECK(send);
  CHECK(recorder.PollKeyframeRequest(1300, &send));
  CHECK(!send);
  CHECK(recorder.PollKeyframeRequest(1500, &send));
  CHECK(send);
  CHECK(recorder.PollKeyframeRequest(1999, &send));
  CHECK(!send);
  CHECK(recorder.PollKeyframeRequest(2000, &send));
  CHECK(send);
  CHECK(recorder.PollKeyframeRequest(5999, &send));
  CHECK(send);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kWaitingKeyframe);
  CHECK(!recorder.PollKeyframeRequest(6000, &send));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kFailed);
  CHECK(recorder.message().find("未等到关键帧") != std::string::npos);
  CHECK(recorder.path().empty());
  // 失败后不再发请求。
  CHECK(!recorder.PollKeyframeRequest(7000, &send));
  CHECK(!send);
}

TEST(h264_recorder_stop_while_waiting_cancels_without_file) {
  ScratchDirectory scratch("nycd499-cancel");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x31);
  recorder.OfferFrame(delta.data(), delta.size(), false, 2'000'000);
  CHECK(nycdesk::IsOk(recorder.Stop(2'100'000)));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK(recorder.path().empty());
  CHECK(recorder.message().find("未收到关键帧") != std::string::npos);
  CHECK_EQ(recorder.Snapshot().frames, 0u);
  const std::filesystem::path expected =
      scratch.root / ("NYCDesk-screen-" + std::to_string(kEpochMs) + ".mp4");
  CHECK(!PathExists(expected));
  CHECK(!PathExists(std::filesystem::u8path(expected.u8string() + ".part")));
}

TEST(h264_recorder_queue_overflow_fails_and_aborts) {
  ScratchDirectory scratch("nycd499-overflow");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  auto state = std::make_shared<FakeWriterState>();
  state->block_writes = true;
  RecordingOptions options;
  options.queue_capacity = 4;
  H264Recorder recorder(RecordingKind::kScreen, options);
  recorder.SetWriterFactory(MakeFactory(state));
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));

  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x41);
  recorder.OfferFrame(key.data(), key.size(), true, 1'000'000);
  CHECK(WaitUntil([&]() {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->blocked;
  }, 3000));

  // 写线程卡在首个样本：队列容量 4，再投 5 帧必溢出。
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x42);
  for (int index = 0; index < 5; ++index) {
    recorder.OfferFrame(delta.data(), delta.size(), false, 1'033'000 + index * 33'000);
  }
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kFinalizing);
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->release = true;
  }
  state->cv.notify_all();
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kFailed);
  CHECK(recorder.message().find("写入速度跟不上帧率") != std::string::npos);
  CHECK(recorder.path().empty());
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    CHECK_EQ(state->abort_calls, 1);
  }
}

TEST(h264_recorder_write_failure_and_restart) {
  ScratchDirectory scratch("nycd499-writefail");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  auto state = std::make_shared<FakeWriterState>();
  state->write_status = Status::DiskFull;
  H264Recorder recorder(RecordingKind::kScreen);
  recorder.SetWriterFactory(MakeFactory(state));
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x51);
  recorder.OfferFrame(key.data(), key.size(), true, 1'000'000);
  CHECK(WaitState(recorder, RecordingState::kFailed, 3000));
  CHECK(recorder.message().find("磁盘空间不足") != std::string::npos);
  CHECK(recorder.path().empty());
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    CHECK_EQ(state->abort_calls, 1);
  }

  // 失败后可重新开始（新 epoch），成功时 path 来自写入端。
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->write_status = Status::Ok;
  }
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs + 5, 2000)));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kWaitingKeyframe);
  recorder.OfferFrame(key.data(), key.size(), true, 2'000'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kRecording);
  CHECK(nycdesk::IsOk(recorder.Stop(2'100'000)));
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK_EQ(recorder.Snapshot().duration_ms, 123u);
  CHECK(recorder.path().find("NYCDesk-screen-" + std::to_string(kEpochMs + 5) + ".mp4") !=
        std::string::npos);
  CHECK(recorder.message().empty());
}

TEST(h264_recorder_resolution_change_keeps_saved_part) {
  ScratchDirectory scratch("nycd499-res");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> sps320 = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key320 = MakeKeyframeAu(sps320, pps, 0x61);
  recorder.OfferFrame(key320.data(), key320.size(), true, 1'000'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kRecording);
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x62);
  recorder.OfferFrame(delta.data(), delta.size(), false, 1'033'000);

  const std::vector<std::uint8_t> sps640 = Sps640();
  const std::vector<std::uint8_t> key640 = MakeKeyframeAu(sps640, pps, 0x63);
  recorder.OfferFrame(key640.data(), key640.size(), true, 1'066'000);
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK_EQ(recorder.Snapshot().frames, 2u);
  CHECK(recorder.message().find("分辨率已变化") != std::string::npos);
  const std::string path = recorder.path();
  CHECK(!path.empty());
  CHECK(PathExists(std::filesystem::u8path(path)));
  CHECK(Mp4Muxer::VerifyFile(path, nullptr));
  CHECK_EQ(recorder.Snapshot().width, 320u);

  // 只换 PPS（参数集变化，分辨率不变）同样停止并保留已录部分。
  H264Recorder pps_recorder(RecordingKind::kScreen);
  CHECK(nycdesk::IsOk(pps_recorder.Start(scratch.utf8(), kEpochMs + 1, 1000)));
  pps_recorder.OfferFrame(key320.data(), key320.size(), true, 1'000'000);
  std::vector<std::uint8_t> other_pps = pps;
  other_pps.back() = static_cast<std::uint8_t>(other_pps.back() ^ 0x01);
  const std::vector<std::uint8_t> key_other_pps = MakeKeyframeAu(sps320, other_pps, 0x64);
  pps_recorder.OfferFrame(key_other_pps.data(), key_other_pps.size(), true, 1'033'000);
  CHECK(pps_recorder.WaitFinalized(3000));
  CHECK_EQ(pps_recorder.Snapshot().state, RecordingState::kIdle);
  CHECK(pps_recorder.message().find("分辨率已变化") != std::string::npos);
  CHECK(Mp4Muxer::VerifyFile(pps_recorder.path(), nullptr));
}

TEST(h264_recorder_camera_stream_stopped_and_session_shutdown) {
  ScratchDirectory scratch("nycd499-camera");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x71);
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x72);

  // 摄像头录制中停流：保留已录部分并停。
  {
    H264Recorder camera(RecordingKind::kCamera);
    CHECK(nycdesk::IsOk(camera.Start(scratch.utf8(), kEpochMs, 1000)));
    camera.OfferFrame(key.data(), key.size(), true, 1'000'000);
    camera.OfferFrame(delta.data(), delta.size(), false, 1'033'000);
    camera.OnStreamStopped(1'050'000);
    CHECK(camera.WaitFinalized(3000));
    CHECK_EQ(camera.Snapshot().state, RecordingState::kIdle);
    CHECK(camera.message().find("摄像头画面已停止") != std::string::npos);
    CHECK(camera.path().find("NYCDesk-camera-") != std::string::npos);
    CHECK(Mp4Muxer::VerifyFile(camera.path(), nullptr));
  }
  // 摄像头等待关键帧时停流：取消，不产生文件。
  {
    H264Recorder camera(RecordingKind::kCamera);
    CHECK(nycdesk::IsOk(camera.Start(scratch.utf8(), kEpochMs + 10, 1000)));
    camera.OnStreamStopped(1'050'000);
    CHECK_EQ(camera.Snapshot().state, RecordingState::kIdle);
    CHECK(camera.path().empty());
    CHECK(camera.message().find("摄像头画面已停止") != std::string::npos);
  }
  // 桌面录制器不吃 OnStreamStopped。
  {
    H264Recorder screen(RecordingKind::kScreen);
    CHECK(nycdesk::IsOk(screen.Start(scratch.utf8(), kEpochMs + 20, 1000)));
    screen.OfferFrame(key.data(), key.size(), true, 1'000'000);
    screen.OnStreamStopped(1'050'000);
    CHECK_EQ(screen.Snapshot().state, RecordingState::kRecording);
    screen.Shutdown(1'100'000, 3000);
    CHECK_EQ(screen.Snapshot().state, RecordingState::kIdle);
    CHECK(screen.message().find("会话已结束") != std::string::npos);
    CHECK(Mp4Muxer::VerifyFile(screen.path(), nullptr));
  }
  // 等待关键帧时会话结束：取消。
  {
    H264Recorder screen(RecordingKind::kScreen);
    CHECK(nycdesk::IsOk(screen.Start(scratch.utf8(), kEpochMs + 30, 1000)));
    screen.Shutdown(1'100'000, 3000);
    CHECK_EQ(screen.Snapshot().state, RecordingState::kIdle);
    CHECK(screen.path().empty());
    CHECK(screen.message().find("会话已结束") != std::string::npos);
  }
}

TEST(h264_recorder_cached_sps_pps_injected_into_idr_only_frame) {
  ScratchDirectory scratch("nycd499-cache");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();

  // 先来一帧带 SPS/PPS 的非关键帧：只缓存参数集，不开始录制。
  std::vector<std::uint8_t> sets_and_delta;
  AppendNal(&sets_and_delta, sps);
  AppendNal(&sets_and_delta, pps);
  AppendNal(&sets_and_delta, DeltaNal(0x81));
  recorder.OfferFrame(sets_and_delta.data(), sets_and_delta.size(), false, 1'000'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kWaitingKeyframe);

  // 再来一帧只有 IDR 的关键帧（无内联 SPS/PPS）：录制器把缓存的参数集补进首样本。
  std::vector<std::uint8_t> idr_only;
  AppendNal(&idr_only, IdrNal(0x82));
  recorder.OfferFrame(idr_only.data(), idr_only.size(), true, 1'033'000);
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kRecording);
  CHECK_EQ(recorder.Snapshot().width, 320u);
  CHECK_EQ(recorder.Snapshot().height, 240u);
  CHECK(nycdesk::IsOk(recorder.Stop(1'100'000)));
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK(Mp4Muxer::VerifyFile(recorder.path(), nullptr));
}

TEST(h264_recorder_shutdown_is_bounded_when_writer_blocks) {
  ScratchDirectory scratch("nycd499-shutdown");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  auto state = std::make_shared<FakeWriterState>();
  state->block_writes = true;
  H264Recorder recorder(RecordingKind::kScreen);
  recorder.SetWriterFactory(MakeFactory(state));
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x95);
  recorder.OfferFrame(key.data(), key.size(), true, 1'000'000);
  CHECK(WaitUntil([&]() {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->blocked;
  }, 3000));

  // 写盘卡住 1200ms：旧实现 WaitFinalized(200) 后仍无条件 join()，Shutdown 会等 ~1200ms；
  // 有界等待必须在 wait_ms 附近返回（超时 detach，写线程持共享 Core 自行收尾）。
  std::thread releaser([state]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    std::lock_guard<std::mutex> lock(state->mutex);
    state->release = true;
    state->cv.notify_all();
  });
  const auto began = std::chrono::steady_clock::now();
  recorder.Shutdown(1'050'000, 200);
  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            began)
          .count();
  releaser.join();
  CHECK(elapsed_ms < 900);
  // detach 后写线程恢复：它自己完成封装并回到 idle（recorder 仍持有共享 Core）。
  CHECK(WaitUntil([&recorder]() {
    return recorder.Snapshot().state == RecordingState::kIdle;
  }, 3000));
  CHECK(recorder.message().find("会话已结束") != std::string::npos);
  CHECK(!recorder.path().empty());
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    CHECK_EQ(state->finish_calls, 1);
  }
}

TEST(h264_recorder_destroy_after_detached_shutdown_does_not_wait) {
  ScratchDirectory scratch("nycd499-destroy");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  auto state = std::make_shared<FakeWriterState>();
  state->block_writes = true;
  std::unique_ptr<H264Recorder> recorder(new H264Recorder(RecordingKind::kScreen));
  recorder->SetWriterFactory(MakeFactory(state));
  CHECK(nycdesk::IsOk(recorder->Start(scratch.utf8(), kEpochMs, 1000)));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x96);
  recorder->OfferFrame(key.data(), key.size(), true, 1'000'000);
  CHECK(WaitUntil([&]() {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->blocked;
  }, 3000));

  // 第一次 Shutdown 超时 detach 后写线程仍阻塞；此时立即析构不得再等 5s
  // （旧实现析构里的 Shutdown(5000) 会再 wait_for 5s，双路卡盘时 destroy 可 ~20s）。
  recorder->Shutdown(1'050'000, 200);
  const auto began = std::chrono::steady_clock::now();
  recorder.reset();
  const auto destroy_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            began)
          .count();
  CHECK(destroy_ms < 1000);

  // 释放后 detach 的写线程照常收尾（Core 由写线程的 shared_ptr 保活）。
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->release = true;
  }
  state->cv.notify_all();
  CHECK(WaitUntil([&]() {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->finish_calls == 1;
  }, 3000));
}

TEST(h264_recorder_start_busy_and_unique_names) {
  ScratchDirectory scratch("nycd499-name");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  H264Recorder recorder(RecordingKind::kScreen);
  CHECK_EQ(recorder.Start("", kEpochMs, 1000), Status::InvalidArgument);
  const std::filesystem::path not_a_dir = scratch.root / "afile";
  CHECK(nycdesk::test::WriteRawFile(not_a_dir, "x"));
  CHECK_EQ(recorder.Start(not_a_dir.u8string(), kEpochMs, 1000), Status::InvalidArgument);

  // 目录不存在时自动创建（含多级）。
  const std::string nested = (scratch.root / "Videos" / "NYCDesk").u8string();
  CHECK(nycdesk::IsOk(EnsureRecordingDirectory(nested)));
  CHECK(PathExists(std::filesystem::u8path(nested)));

  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 1000)));
  CHECK_EQ(recorder.Start(scratch.utf8(), kEpochMs, 1100), Status::Busy);
  CHECK(nycdesk::IsOk(recorder.Stop(1200)));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);

  // 同名 .mp4 已存在：换 -2 后缀。
  const std::filesystem::path occupied =
      scratch.root / ("NYCDesk-screen-" + std::to_string(kEpochMs) + ".mp4");
  CHECK(nycdesk::test::WriteRawFile(occupied, "user-file"));
  CHECK(nycdesk::IsOk(recorder.Start(scratch.utf8(), kEpochMs, 2000)));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x91);
  recorder.OfferFrame(key.data(), key.size(), true, 3'000'000);
  CHECK(nycdesk::IsOk(recorder.Stop(3'050'000)));
  CHECK(recorder.WaitFinalized(3000));
  CHECK_EQ(recorder.Snapshot().state, RecordingState::kIdle);
  CHECK(std::filesystem::u8path(recorder.path()) ==
        (scratch.root / ("NYCDesk-screen-" + std::to_string(kEpochMs) + "-2.mp4")));
  CHECK(Mp4Muxer::VerifyFile(recorder.path(), nullptr));
  CHECK_EQ(nycdesk::test::ReadRawFile(occupied), std::string("user-file"));
}
