// 桌面端录像（NYCD-499）接线测试：摄像头状态谓词 + 真回环会话（RunClient + 对端
// 直接发 H.264 媒体包 / camera_state）把解码前旁路的压缩帧写成 MP4。
//
// 为什么需要这条 e2e：muxer/recorder 单测只证明各自组件；client_runner 的旁路位置、
// stream 0/1 分派、摄像头重复 Streaming 不误停、Stopped 收尾都只有真会话才走得到。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "encoder_stub.hpp"
#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "mp4_fixture.hpp"
#include "poll_until.hpp"
#include "session_probe.hpp"

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/h264_recorder.hpp"
#include "nycdesk/media/mp4_muxer.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/receive_budget.hpp"
#include "nycdesk/session/recording_control.hpp"
#include "nycdesk/transport/channel.hpp"

namespace {

using nycdesk::Status;
using nycdesk::SteadyClock;
using nycdesk::media::H264Recorder;
using nycdesk::media::Mp4Muxer;
using nycdesk::media::RecordingState;
using nycdesk::session::CameraStreamStopsRecording;
using nycdesk::session::RecordingControl;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::WaitUntil;
using namespace nycdesk_test::mp4;

constexpr std::uint64_t kEpochMs = 1'700'000'000'000ull;

bool WaitRecorderState(H264Recorder& recorder, RecordingState wanted,
                       std::uint32_t timeout_ms = 3000) {
  return WaitUntil([&recorder, wanted]() { return recorder.Snapshot().state == wanted; },
                   timeout_ms);
}

void PumpPeer(nycdesk::transport::Channel* channel, SteadyClock& clock) {
  (void)channel->Tick(clock.NowUs() / 1000u);
}

bool SendVideoFrame(nycdesk::transport::Channel* channel, SteadyClock& clock,
                    std::uint8_t stream_id, std::uint32_t frame_id, std::uint32_t timestamp_ms,
                    bool keyframe, const std::vector<std::uint8_t>& au) {
  nycdesk::media::EncodedPacket packet{};
  packet.data = au.data();
  packet.size = au.size();
  packet.keyframe = keyframe;
  packet.frame_id = frame_id;
  packet.pts_us = static_cast<std::uint64_t>(timestamp_ms) * 1000ull;
  const Status sent =
      nycdesk::media::SendEncodedFrame(*channel, packet, frame_id, timestamp_ms, 0, stream_id);
  PumpPeer(channel, clock);
  return nycdesk::IsOk(sent);
}

bool SendCameraState(nycdesk::transport::Channel* channel, SteadyClock& clock,
                     nycdesk::protocol::CameraStreamState state) {
  nycdesk::protocol::CameraState camera{};
  camera.state = state;
  camera.camera_id = "cam-1";
  camera.width = 320;
  camera.height = 240;
  camera.fps = 30;
  camera.kbps = 1000;
  const std::string body = nycdesk::protocol::EncodeCameraState(camera);
  const Status sent = channel->SendMessage(nycdesk::MakeSpan(
      reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  PumpPeer(channel, clock);
  return nycdesk::IsOk(sent);
}

// 从最终 MP4 里读出 stsz 样本数与 stss 同步样本数（独立于 VerifyFile 的盒子遍历）。
bool ReadSampleTables(const std::string& path, std::uint32_t* sample_count,
                      std::uint32_t* sync_count) {
  const std::vector<std::uint8_t> file = ReadWhole(std::filesystem::u8path(path));
  const std::vector<Box> top = ReadBoxes(file, 0, file.size());
  const Box* moov = FindBox(top, "moov");
  if (moov == nullptr) {
    return false;
  }
  const std::vector<Box> moov_children = ChildBoxes(file, *moov);
  const Box* trak = FindBox(moov_children, "trak");
  if (trak == nullptr) {
    return false;
  }
  const std::vector<Box> trak_children = ChildBoxes(file, *trak);
  const Box* mdia = FindBox(trak_children, "mdia");
  if (mdia == nullptr) {
    return false;
  }
  const std::vector<Box> mdia_children = ChildBoxes(file, *mdia);
  const Box* minf = FindBox(mdia_children, "minf");
  if (minf == nullptr) {
    return false;
  }
  const std::vector<Box> minf_children = ChildBoxes(file, *minf);
  const Box* stbl = FindBox(minf_children, "stbl");
  if (stbl == nullptr) {
    return false;
  }
  const std::vector<Box> stbl_children = ChildBoxes(file, *stbl);
  const Box* stsz = FindBox(stbl_children, "stsz");
  const Box* stss = FindBox(stbl_children, "stss");
  if (stsz == nullptr || stss == nullptr) {
    return false;
  }
  *sample_count = Be32(file.data() + stsz->offset + stsz->header + 8);
  *sync_count = Be32(file.data() + stss->offset + stss->header + 4);
  return true;
}

}  // namespace

TEST(client_recording_camera_state_predicate) {
  using nycdesk::protocol::CameraStreamState;
  // 重复 Streaming（宿主遮挡变化/背压自适应会发）不能当成离开流。
  CHECK(!CameraStreamStopsRecording(false, CameraStreamState::Starting));
  CHECK(!CameraStreamStopsRecording(false, CameraStreamState::Streaming));
  CHECK(!CameraStreamStopsRecording(true, CameraStreamState::Streaming));
  // Starting 是「正在开」，从 Streaming 回到 Starting 才算离开。
  CHECK(CameraStreamStopsRecording(true, CameraStreamState::Starting));
  CHECK(CameraStreamStopsRecording(true, CameraStreamState::Stopped));
  CHECK(CameraStreamStopsRecording(true, CameraStreamState::Denied));
  CHECK(CameraStreamStopsRecording(true, CameraStreamState::Error));
  CHECK(CameraStreamStopsRecording(false, CameraStreamState::Stopped));
  CHECK(CameraStreamStopsRecording(false, CameraStreamState::Denied));
  CHECK(CameraStreamStopsRecording(false, CameraStreamState::Error));
}

TEST(client_recording_loopback_screen_writes_mp4) {
  ScratchDirectory scratch("nycd499-e2e-screen");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  nycdesk::transport::Socket* dialed = nullptr;
  nycdesk::transport::Socket* peer = nullptr;
  const bool paired = nycdesk::test::LoopbackSocketPair(&dialed, &peer);
  CHECK(paired);
  if (!paired || dialed == nullptr || peer == nullptr) {
    return;
  }

  nycdesk::test::SetStubDecoderAvailable(true);
  std::atomic<bool> cancel{false};
  std::atomic<bool> ready{false};
  auto control = std::make_shared<RecordingControl>();
  const std::shared_ptr<H264Recorder> screen = control->screen();
  const bool started =
      nycdesk::IsOk(screen->Start(scratch.utf8(), kEpochMs, nycdesk::MonotonicUs() / 1000u));
  CHECK(started);

  nycdesk::session::ClientConfig client = nycdesk::test::MakeLoopbackClientConfig(&dialed);
  client.receive_sec = nycdesk::session::kUnlimitedReceiveSec;
  client.cancel = &cancel;
  client.recording_control = control;
  client.on_session_ready = [&ready]() { ready.store(true); };

  SteadyClock peer_clock;
  std::unique_ptr<nycdesk::transport::Channel> peer_channel =
      nycdesk::transport::MakeConnectedChannel(
          std::unique_ptr<nycdesk::transport::Socket>(peer), nycdesk::transport::ChannelConfig{},
          peer_clock);

  Status ran = Status::Internal;
  std::thread runner([&]() { ran = nycdesk::session::RunClient(client); });

  const bool session_ready = WaitUntil([&ready]() { return ready.load(); }, 3000);
  bool recording_started = false;
  bool frames_done = false;
  nycdesk::media::RecordingSnapshot mid{};
  bool stop_ok = false;
  bool finalized = false;
  std::uint32_t sample_count = 0;
  std::uint32_t sync_count = 0;
  bool tables_ok = false;
  std::string saved_path;
  if (session_ready && started) {
    const std::vector<std::uint8_t> sps = Sps320();
    const std::vector<std::uint8_t> pps = Pps();
    const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x11);
    const std::vector<std::uint8_t> delta1 = MakeDeltaAu(0x22);
    const std::vector<std::uint8_t> delta2 = MakeDeltaAu(0x33);
    (void)SendVideoFrame(peer_channel.get(), peer_clock, 0, 0, 0, true, key);
    recording_started = WaitRecorderState(*screen, RecordingState::kRecording, 3000);
    if (recording_started) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      (void)SendVideoFrame(peer_channel.get(), peer_clock, 0, 1, 33, false, delta1);
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      (void)SendVideoFrame(peer_channel.get(), peer_clock, 0, 2, 66, false, delta2);
      frames_done = WaitUntil([&screen]() { return screen->Snapshot().frames == 3; }, 3000);
      mid = screen->Snapshot();
      stop_ok = nycdesk::IsOk(screen->Stop(nycdesk::MonotonicUs()));
      finalized = screen->WaitFinalized(3000);
      saved_path = screen->path();
      if (!saved_path.empty()) {
        tables_ok = ReadSampleTables(saved_path, &sample_count, &sync_count);
      }
    }
  }
  cancel.store(true);
  if (peer_channel != nullptr) {
    peer_channel->Close();
  }
  if (runner.joinable()) {
    runner.join();
  }
  nycdesk::test::SetStubDecoderAvailable(false);

  CHECK(session_ready);
  CHECK(started);
  CHECK(recording_started);
  CHECK(frames_done);
  CHECK_EQ(mid.state, RecordingState::kRecording);
  CHECK_EQ(mid.width, 320u);
  CHECK_EQ(mid.height, 240u);
  CHECK(mid.duration_ms >= 20u);
  CHECK(mid.duration_ms <= 2000u);
  CHECK(stop_ok);
  CHECK(finalized);
  CHECK_EQ(screen->Snapshot().state, RecordingState::kIdle);
  CHECK_EQ(screen->Snapshot().frames, 3u);
  CHECK(screen->Snapshot().duration_ms > 0u);
  CHECK(!saved_path.empty());
  CHECK(Mp4Muxer::VerifyFile(saved_path, nullptr));
  CHECK(tables_ok);
  CHECK_EQ(sample_count, 3u);
  CHECK_EQ(sync_count, 1u);
  CHECK(ran == Status::Ok);
}

TEST(client_recording_loopback_camera_duplicate_streaming_keeps_recording) {
  ScratchDirectory scratch("nycd499-e2e-camera");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  nycdesk::transport::Socket* dialed = nullptr;
  nycdesk::transport::Socket* peer = nullptr;
  const bool paired = nycdesk::test::LoopbackSocketPair(&dialed, &peer);
  CHECK(paired);
  if (!paired || dialed == nullptr || peer == nullptr) {
    return;
  }

  nycdesk::test::SetStubDecoderAvailable(true);
  std::atomic<bool> cancel{false};
  std::atomic<bool> ready{false};
  auto control = std::make_shared<RecordingControl>();
  const std::shared_ptr<H264Recorder> camera = control->camera();
  const bool started =
      nycdesk::IsOk(camera->Start(scratch.utf8(), kEpochMs + 1, nycdesk::MonotonicUs() / 1000u));
  CHECK(started);

  // request_camera 保持 false：摄像头没有解码器，旁路也必须能录（放在 stream 1 解码分支之前）。
  nycdesk::session::ClientConfig client = nycdesk::test::MakeLoopbackClientConfig(&dialed);
  client.receive_sec = nycdesk::session::kUnlimitedReceiveSec;
  client.cancel = &cancel;
  client.recording_control = control;
  client.on_session_ready = [&ready]() { ready.store(true); };

  SteadyClock peer_clock;
  std::unique_ptr<nycdesk::transport::Channel> peer_channel =
      nycdesk::transport::MakeConnectedChannel(
          std::unique_ptr<nycdesk::transport::Socket>(peer), nycdesk::transport::ChannelConfig{},
          peer_clock);

  Status ran = Status::Internal;
  std::thread runner([&]() { ran = nycdesk::session::RunClient(client); });

  const bool session_ready = WaitUntil([&ready]() { return ready.load(); }, 3000);
  bool streaming_sent = false;
  bool recording_started = false;
  bool duplicate_kept_recording = false;
  bool stopped_finalized = false;
  std::string stopped_message;
  std::string saved_path;
  std::uint32_t sample_count = 0;
  std::uint32_t sync_count = 0;
  bool tables_ok = false;
  if (session_ready && started) {
    using nycdesk::protocol::CameraStreamState;
    streaming_sent = SendCameraState(peer_channel.get(), peer_clock, CameraStreamState::Streaming);
    const std::vector<std::uint8_t> sps = Sps320();
    const std::vector<std::uint8_t> pps = Pps();
    const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x41);
    const std::vector<std::uint8_t> delta1 = MakeDeltaAu(0x42);
    const std::vector<std::uint8_t> delta2 = MakeDeltaAu(0x43);
    (void)SendVideoFrame(peer_channel.get(), peer_clock, 1, 0, 0, true, key);
    recording_started = WaitRecorderState(*camera, RecordingState::kRecording, 3000);
    if (recording_started) {
      (void)SendVideoFrame(peer_channel.get(), peer_clock, 1, 1, 33, false, delta1);
      (void)WaitUntil([&camera]() { return camera->Snapshot().frames == 2; }, 3000);
      // 宿主在遮挡变化/背压自适应时会重复发 state=Streaming：必须继续录。
      (void)SendCameraState(peer_channel.get(), peer_clock, CameraStreamState::Streaming);
      (void)SendVideoFrame(peer_channel.get(), peer_clock, 1, 2, 66, false, delta2);
      duplicate_kept_recording =
          WaitUntil([&camera]() { return camera->Snapshot().frames == 3; }, 3000) &&
          camera->Snapshot().state == RecordingState::kRecording;
      (void)SendCameraState(peer_channel.get(), peer_clock, CameraStreamState::Stopped);
      stopped_finalized = WaitRecorderState(*camera, RecordingState::kIdle, 3000);
      stopped_message = camera->message();
      saved_path = camera->path();
      if (!saved_path.empty()) {
        tables_ok = ReadSampleTables(saved_path, &sample_count, &sync_count);
      }
    }
  }
  cancel.store(true);
  if (peer_channel != nullptr) {
    peer_channel->Close();
  }
  if (runner.joinable()) {
    runner.join();
  }
  nycdesk::test::SetStubDecoderAvailable(false);

  CHECK(session_ready);
  CHECK(started);
  CHECK(streaming_sent);
  CHECK(recording_started);
  CHECK(duplicate_kept_recording);
  CHECK(stopped_finalized);
  CHECK(stopped_message.find("摄像头画面已停止") != std::string::npos);
  CHECK_EQ(camera->Snapshot().state, RecordingState::kIdle);
  CHECK_EQ(camera->Snapshot().frames, 3u);
  CHECK(!saved_path.empty());
  CHECK(Mp4Muxer::VerifyFile(saved_path, nullptr));
  CHECK(tables_ok);
  CHECK_EQ(sample_count, 3u);
  CHECK_EQ(sync_count, 1u);
  CHECK(ran == Status::Ok);
}
