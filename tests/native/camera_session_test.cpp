// 摄像头会话状态机单测（schema_rev 21）。
//
// 这一份守的三件事，任何一件错了都会让「隐私」或「可诊断」失效：
//   1. 未授权时**绝不**碰后端（设备表都不枚举），且状态是 Denied + CAMERA_DENIED；
//   2. 无设备 / 被占用两条失败路径各自给出不同错误码（用户下一步动作不同）；
//   3. 起停迁移与降档顺序（帧率 → 分辨率）—— 降档顺序写反会让分辨率先掉一档，
//      而恢复时永远回不到原来的清晰度。

#include <cstdint>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/media/camera.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/camera_session.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::CameraBackend;
using nycdesk::media::CameraDeviceInfo;
using nycdesk::media::CameraFormatInfo;
using nycdesk::media::CameraRequest;
using nycdesk::media::CameraStartOutcome;
using nycdesk::media::FrameBuffer;
using nycdesk::protocol::CameraStart;
using nycdesk::protocol::CameraStreamState;
using nycdesk::session::CameraAdjustment;
using nycdesk::session::CameraSession;
using nycdesk::session::CameraSessionConfig;

// 可控的假后端：每个失败路径都能单独触发，并记录「有没有被碰过」。
class FakeCameraBackend final : public CameraBackend {
 public:
  Status Enumerate(std::vector<CameraDeviceInfo>* out) override {
    ++enumerate_calls;
    out->clear();
    if (devices.empty()) {
      return Status::Ok;
    }
    *out = devices;
    return Status::Ok;
  }

  Status Start(const CameraRequest& request, CameraFormatInfo* actual,
               CameraStartOutcome* outcome) override {
    ++start_calls;
    last_request = request;
    *outcome = start_outcome;
    if (start_outcome != CameraStartOutcome::Started) {
      return start_outcome == CameraStartOutcome::NoDevice ? Status::NotFound : Status::Internal;
    }
    running_ = true;
    *actual = CameraFormatInfo{request.width, request.height, request.fps};
    return Status::Ok;
  }

  Status Acquire(FrameBuffer* out) override {
    if (!running_) {
      return Status::NotFound;
    }
    out->data = buffer.data();
    out->size = buffer.size();
    out->capacity = buffer.size();
    out->width = width;
    out->height = height;
    out->stride = width * 4u;
    out->format = nycdesk::PixelFmt::BGRA8;
    return Status::Ok;
  }

  void Release(FrameBuffer* frame) override { frame->data = nullptr; }

  Status Stop() override {
    running_ = false;
    ++stop_calls;
    return Status::Ok;
  }

  bool running() const override { return running_; }

  std::vector<CameraDeviceInfo> devices;
  CameraStartOutcome start_outcome{CameraStartOutcome::Started};
  CameraRequest last_request{};
  int enumerate_calls{0};
  int start_calls{0};
  int stop_calls{0};
  bool running_{false};
  std::uint16_t width{640};
  std::uint16_t height{480};
  std::vector<std::uint8_t> buffer = std::vector<std::uint8_t>(640u * 480u * 4u, 0x40);
};

CameraDeviceInfo MakeDevice(const std::string& id, std::uint16_t width, std::uint16_t height,
                            std::uint16_t fps) {
  CameraDeviceInfo device;
  device.camera_id = id;
  device.name = id + "-name";
  device.formats = {CameraFormatInfo{width, height, fps}};
  return device;
}

CameraStart MakeStart(const std::string& id, std::uint16_t width, std::uint16_t height,
                      std::uint16_t fps, std::uint32_t kbps) {
  CameraStart request{};
  request.camera_id = id;
  request.width = width;
  request.height = height;
  request.fps = fps;
  request.kbps = kbps;
  return request;
}

TEST(camera_denied_by_default_never_touches_backend) {
  FakeCameraBackend backend;
  backend.devices.push_back(MakeDevice("cam-a", 640, 480, 30));
  CameraSession camera(CameraSessionConfig{false, &backend});

  std::vector<CameraDeviceInfo> devices;
  CHECK_EQ(camera.ListDevices(&devices), Status::Ok);
  CHECK(devices.empty());          // 未授权：空表（设备表本身是隐私）
  CHECK_EQ(backend.enumerate_calls, 0);  // 根本没碰后端

  const auto state = camera.Start(MakeStart("cam-a", 640, 480, 15, 800));
  CHECK_EQ(state.state, CameraStreamState::Denied);
  CHECK_EQ(state.error_code, std::string("CAMERA_DENIED"));
  CHECK_EQ(backend.start_calls, 0);  // 拒绝发生在进入设备之前
  CHECK_EQ(static_cast<int>(camera.state()), static_cast<int>(CameraStreamState::Denied));
}

TEST(camera_no_device_is_distinct_from_denied) {
  FakeCameraBackend backend;  // 没有任何设备
  CameraSession camera(CameraSessionConfig{true, &backend});
  const auto state = camera.Start(MakeStart("", 640, 480, 15, 800));
  CHECK_EQ(state.state, CameraStreamState::Error);
  CHECK_EQ(state.error_code, std::string("CAMERA_NO_DEVICE"));
  CHECK_EQ(backend.start_calls, 0);
}

TEST(camera_busy_maps_to_camera_busy) {
  FakeCameraBackend backend;
  backend.devices.push_back(MakeDevice("cam-a", 640, 480, 30));
  backend.start_outcome = CameraStartOutcome::Busy;
  CameraSession camera(CameraSessionConfig{true, &backend});
  const auto state = camera.Start(MakeStart("cam-a", 640, 480, 15, 800));
  CHECK_EQ(state.state, CameraStreamState::Error);
  CHECK_EQ(state.error_code, std::string("CAMERA_BUSY"));
}

TEST(camera_start_stop_state_machine) {
  FakeCameraBackend backend;
  backend.devices.push_back(MakeDevice("cam-a", 640, 480, 30));
  CameraSession camera(CameraSessionConfig{true, &backend});

  const auto streaming = camera.Start(MakeStart("cam-a", 640, 480, 15, 800));
  CHECK_EQ(streaming.state, CameraStreamState::Streaming);
  CHECK(streaming.error_code.empty());  // 成功态不许带错误码
  CHECK_EQ(streaming.width, static_cast<std::uint16_t>(640));
  CHECK_EQ(streaming.height, static_cast<std::uint16_t>(480));
  CHECK_EQ(streaming.fps, static_cast<std::uint16_t>(15));
  CHECK_EQ(streaming.kbps, static_cast<std::uint32_t>(800));
  CHECK(backend.running());
  CHECK(camera.streaming());

  // 同一台设备再起一次：幂等回 streaming，不重开设备。
  const int starts_before = backend.start_calls;
  const auto again = camera.Start(MakeStart("cam-a", 640, 480, 15, 800));
  CHECK_EQ(again.state, CameraStreamState::Streaming);
  CHECK_EQ(backend.start_calls, starts_before);

  const auto stopped = camera.Stop("test");
  CHECK_EQ(stopped.state, CameraStreamState::Stopped);
  CHECK(!backend.running());  // 设备必须立刻释放（独占资源）
  CHECK(!camera.streaming());

  // 幂等停止：再停一次仍是 stopped，且不重复 Stop 后端。
  const int stops_before = backend.stop_calls;
  const auto stopped_again = camera.Stop("again");
  CHECK_EQ(stopped_again.state, CameraStreamState::Stopped);
  CHECK_EQ(backend.stop_calls, stops_before);
}

TEST(camera_request_is_clamped_to_device_format) {
  FakeCameraBackend backend;
  backend.devices.push_back(MakeDevice("cam-a", 1280, 720, 30));
  CameraSession camera(CameraSessionConfig{true, &backend});
  const auto state = camera.Start(MakeStart("cam-a", 640, 480, 60, 99999));
  CHECK_EQ(state.state, CameraStreamState::Streaming);
  // 设备只有 1280x720：请求 640x480 不能凭空造出一个不存在的格式。
  CHECK_EQ(state.width, static_cast<std::uint16_t>(1280));
  CHECK_EQ(state.height, static_cast<std::uint16_t>(720));
  // 帧率夹到格式上限，码率夹到策略上限（4000）。
  CHECK_EQ(state.fps, static_cast<std::uint16_t>(30));
  CHECK_EQ(state.kbps, static_cast<std::uint32_t>(4000));
}

TEST(camera_unknown_id_is_no_device) {
  FakeCameraBackend backend;
  backend.devices.push_back(MakeDevice("cam-a", 640, 480, 30));
  CameraSession camera(CameraSessionConfig{true, &backend});
  const auto state = camera.Start(MakeStart("cam-zzz", 640, 480, 15, 800));
  CHECK_EQ(state.state, CameraStreamState::Error);
  CHECK_EQ(state.error_code, std::string("CAMERA_NO_DEVICE"));
}

TEST(camera_congestion_steps_fps_before_resolution) {
  FakeCameraBackend backend;
  CameraDeviceInfo device = MakeDevice("cam-a", 640, 480, 30);
  device.formats.push_back(CameraFormatInfo{320, 240, 30});  // 降档目标必须真实存在于设备格式表
  backend.devices.push_back(device);
  CameraSession camera(CameraSessionConfig{true, &backend});
  CHECK_EQ(camera.Start(MakeStart("cam-a", 640, 480, 15, 800)).state,
           CameraStreamState::Streaming);
  CHECK_EQ(camera.effective_fps(), static_cast<std::uint16_t>(15));

  // 第一档：帧率减半；分辨率不动。
  CHECK_EQ(camera.NoteCongestion(), CameraAdjustment::FpsChanged);
  CHECK_EQ(camera.effective_fps(), static_cast<std::uint16_t>(7));
  CHECK_EQ(camera.effective_width(), static_cast<std::uint16_t>(640));
  CHECK_EQ(camera.NoteCongestion(), CameraAdjustment::FpsChanged);
  CHECK_EQ(camera.effective_fps(), static_cast<std::uint16_t>(5));  // 下限

  // 帧率到底之后才降分辨率（一次）。
  CHECK_EQ(camera.NoteCongestion(), CameraAdjustment::ResolutionChanged);
  CHECK_EQ(camera.effective_width(), static_cast<std::uint16_t>(320));
  CHECK_EQ(camera.effective_height(), static_cast<std::uint16_t>(240));

  // 已经到地板：再拥塞也只回 None（不无限降）。
  CHECK_EQ(camera.NoteCongestion(), CameraAdjustment::None);

  // 恢复只升帧率、不升分辨率。
  CHECK_EQ(camera.NoteRecovered(), CameraAdjustment::FpsChanged);
  CHECK(camera.effective_fps() > 5);
  CHECK_EQ(camera.effective_width(), static_cast<std::uint16_t>(320));
}

TEST(camera_synthetic_backend_emits_changing_frames) {
  CameraBackend* raw = nullptr;
  CHECK_EQ(nycdesk::media::CreateSyntheticCameraBackend(&raw), Status::Ok);
  CHECK(raw != nullptr);
  std::unique_ptr<CameraBackend> backend(raw);
  std::vector<CameraDeviceInfo> devices;
  CHECK_EQ(backend->Enumerate(&devices), Status::Ok);
  CHECK_EQ(devices.size(), static_cast<std::size_t>(1));

  CameraFormatInfo actual{};
  CameraStartOutcome outcome = CameraStartOutcome::Failed;
  CameraRequest request{};
  request.camera_id = devices.front().camera_id;
  request.width = 320;
  request.height = 240;
  request.fps = 30;
  CHECK_EQ(backend->Start(request, &actual, &outcome), Status::Ok);
  CHECK_EQ(outcome, CameraStartOutcome::Started);
  CHECK_EQ(actual.width, static_cast<std::uint16_t>(320));

  FrameBuffer first{};
  CHECK_EQ(backend->Acquire(&first), Status::Ok);
  CHECK(first.data != nullptr);
  CHECK_EQ(first.width, static_cast<std::uint16_t>(320));
  CHECK_EQ(first.stride, static_cast<std::uint32_t>(320 * 4));
  std::vector<std::uint8_t> snapshot(first.data, first.data + first.size);

  // 帧率限制：同一时刻再取一次必须是 NotFound（不是错误）。
  FrameBuffer immediate{};
  CHECK_EQ(backend->Acquire(&immediate), Status::NotFound);

  // 等过一拍之后内容必须变化（静止检测会跳掉不变的帧，合成画面要"动"）。
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  FrameBuffer second{};
  CHECK_EQ(backend->Acquire(&second), Status::Ok);
  CHECK(second.data != nullptr);
  CHECK(snapshot != std::vector<std::uint8_t>(second.data, second.data + second.size));

  CHECK_EQ(backend->Stop(), Status::Ok);
  CHECK(!backend->running());
}

}  // namespace

// 判别键（线上形态）：camera_start 与 camera_stop 都带 camera_id，靠期望值区分。
// 这一条直接喂**手写 JSON**（与真实客户端发出的字节同形），不经过编码器 ——
// 编码器与解码器错在同一个假设上时，roundtrip 测试会一直绿（CREW.md 的硬教训）。
TEST(camera_dispatch_keys_on_wire_json) {
  nycdesk::json::Value root;
  const std::string start_json =
      "{\"camera_id\":\"\",\"width\":640,\"height\":480,\"fps\":15,\"kbps\":800}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(start_json, &root)));
  CHECK(nycdesk::protocol::IsCameraStartJson(root));
  CHECK(!nycdesk::protocol::IsCameraStopJson(root));

  nycdesk::protocol::CameraStart start{};
  CHECK(nycdesk::protocol::DecodeCameraStart(start_json, &start));
  CHECK_EQ(start.width, static_cast<std::uint16_t>(640));
  CHECK_EQ(start.fps, static_cast<std::uint16_t>(15));

  nycdesk::json::Value stop_root;
  const std::string stop_json = "{\"camera_id\":\"cam-1\",\"detail\":\"user\"}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(stop_json, &stop_root)));
  CHECK(nycdesk::protocol::IsCameraStopJson(stop_root));
  CHECK(!nycdesk::protocol::IsCameraStartJson(stop_root));

  nycdesk::json::Value state_root;
  const std::string state_json =
      "{\"state\":\"Denied\",\"camera_id\":\"cam-1\",\"error_code\":\"CAMERA_DENIED\"}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(state_json, &state_root)));
  CHECK(nycdesk::protocol::IsCameraStateJson(state_root));
  nycdesk::protocol::CameraState state{};
  CHECK(nycdesk::protocol::DecodeCameraState(state_json, &state));
  CHECK_EQ(state.state, CameraStreamState::Denied);

  // 真实的状态推送带 width/height/kbps（数值字段恒写出）：它不能被 start 判别器吃掉
  // （NYCD-350 F-03）。上面那条 Denied 没有尺寸，测不到这层重叠。
  nycdesk::json::Value streaming_root;
  const std::string streaming_json =
      "{\"state\":\"Streaming\",\"camera_id\":\"cam-1\",\"width\":1280,\"height\":720,"
      "\"fps\":30,\"kbps\":2000}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(streaming_json, &streaming_root)));
  CHECK(nycdesk::protocol::IsCameraStateJson(streaming_root));
  CHECK(!nycdesk::protocol::IsCameraStartJson(streaming_root));
  CHECK(!nycdesk::protocol::IsAudioStartJson(streaming_root));

  nycdesk::json::Value list_root;
  const std::string list_json = "{\"allowed\":true,\"cameras\":[]}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(list_json, &list_root)));
  CHECK(nycdesk::protocol::IsCameraListJson(list_root));
}

// 反向断言：摄像头判别键**不得**吃掉别的消息。session.start 是最容易被误吃的一条
// （它也带 profile/role，历史上 config/stats 都在这条消息上出过判别漂移）。
TEST(camera_discriminators_do_not_claim_session_start) {
  nycdesk::protocol::Start start{};
  start.session_id = "s-1";
  start.role = nycdesk::protocol::Role::Host;
  start.profile = nycdesk::protocol::ProfileId::Office;
  start.cursor_baked = true;
  const std::string json = nycdesk::protocol::EncodeStart(start);
  nycdesk::json::Value root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(json, &root)));
  CHECK(!nycdesk::protocol::IsCameraListJson(root));
  CHECK(!nycdesk::protocol::IsCameraStateJson(root));
  CHECK(!nycdesk::protocol::IsCameraStartJson(root));
  CHECK(!nycdesk::protocol::IsCameraStopJson(root));
}
