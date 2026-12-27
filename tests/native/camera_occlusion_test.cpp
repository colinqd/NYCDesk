// 摄像头遮挡检测（NYCD-446）：像素判据 + 硬件信号（mock）+ 合成源豁免。
//
// 夹具直接按 NYCD-445 实测的遮挡帧构造：BGRA 640×480，R=G=B，75% 像素 15、25% 像素 0
// → luma 均值 11.25、标准差 6.495、min 0 / max 15（与 445 的 RGB32 探针一致）。
// 正常暗场景用「均值 15、标准差 10」构造：它必须**不**触发（误报防线）。
// 硬件信号用 NoteHardware(available, occluded) 模拟：available=false 就是 Win10 1809
// 没有 WinRT/MF 遮挡 API 的那条路，像素回退必须照常工作；available=true 时以硬件为准，
// 像素结果不参与（暗房间不能误报）。硬件状态变化连续 2 次轮询一致才生效（去抖）。

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "frame_buffer_shape.hpp"
#include "mini_test.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/camera_occlusion.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"

namespace {

using nycdesk::PixelFmt;
using nycdesk::media::CameraOcclusionConfig;
using nycdesk::media::CameraOcclusionStats;
using nycdesk::media::CameraOcclusionTracker;
using nycdesk::media::FrameBuffer;
using nycdesk::media::MeasureCameraOcclusion;

// 构造一帧 BGRA：按 (x + y) % 4 决定亮/暗，得到可控的均值与标准差。
//   dark_value / bright_value 是 R=G=B 的灰度；bright_every=4 表示每 4 个像素 1 个亮。
FrameBuffer MakeFrame(std::vector<std::uint8_t>* storage, std::uint16_t width,
                      std::uint16_t height, std::uint8_t dark_value, std::uint8_t bright_value,
                      int bright_every) {
  storage->assign(static_cast<std::size_t>(width) * height * 4u, 0);
  int index = 0;
  for (std::uint16_t y = 0; y < height; ++y) {
    for (std::uint16_t x = 0; x < width; ++x) {
      const bool bright = (index % bright_every) == 0;
      const std::uint8_t value = bright ? bright_value : dark_value;
      std::uint8_t* pixel = storage->data() + (static_cast<std::size_t>(y) * width + x) * 4u;
      pixel[0] = value;  // B
      pixel[1] = value;  // G
      pixel[2] = value;  // R
      pixel[3] = 255;    // A
      ++index;
    }
  }
  return nycdesk::test::MakeBgraFrame(*storage, width, height);
}

// NYCD-445 实测遮挡帧：75% 像素 15、25% 像素 0 → mean=11.25, sd=6.495。
FrameBuffer MakeOccludedFrame(std::vector<std::uint8_t>* storage) {
  return MakeFrame(storage, 640, 480, 15, 0, 4);
}

// 正常暗场景：一半 5、一半 25 → mean=15, sd=10（> 阈值 8，不许报遮挡）。
FrameBuffer MakeDarkSceneFrame(std::vector<std::uint8_t>* storage) {
  return MakeFrame(storage, 640, 480, 5, 25, 2);
}

// 正常室内：一半 40、一半 160 → mean=100, sd=60。
FrameBuffer MakeIndoorFrame(std::vector<std::uint8_t>* storage) {
  return MakeFrame(storage, 640, 480, 40, 160, 2);
}

}  // namespace

TEST(camera_occlusion_pixel_fixture_matches_445_stats) {
  std::vector<std::uint8_t> storage;
  const FrameBuffer frame = MakeOccludedFrame(&storage);
  const CameraOcclusionStats stats = MeasureCameraOcclusion(frame, CameraOcclusionConfig{});
  CHECK(std::fabs(stats.luma_mean - 11.25f) < 0.1f);
  CHECK(std::fabs(stats.luma_stddev - 6.495f) < 0.1f);
  CHECK(stats.uniform_black);
}

TEST(camera_occlusion_pixel_rejects_normal_dark_scene) {
  std::vector<std::uint8_t> storage;
  const FrameBuffer dark = MakeDarkSceneFrame(&storage);
  const CameraOcclusionStats stats = MeasureCameraOcclusion(dark, CameraOcclusionConfig{});
  CHECK(std::fabs(stats.luma_mean - 15.0f) < 0.1f);
  CHECK(stats.luma_stddev > 8.0f);
  CHECK(!stats.uniform_black);  // 暗房间 sd 高：不是遮挡
}

TEST(camera_occlusion_pixel_rejects_bright_uniform_frame) {
  std::vector<std::uint8_t> storage;
  // 全白：均值高、方差 0 —— 只杀「近黑且均匀」，不能把亮而平的画面当遮挡。
  const FrameBuffer white = MakeFrame(&storage, 640, 480, 200, 200, 1);
  const CameraOcclusionStats stats = MeasureCameraOcclusion(white, CameraOcclusionConfig{});
  CHECK(stats.luma_stddev < 0.1f);
  CHECK(!stats.uniform_black);
}

TEST(camera_occlusion_pixel_rejects_indoor_frame) {
  std::vector<std::uint8_t> storage;
  const FrameBuffer indoor = MakeIndoorFrame(&storage);
  const CameraOcclusionStats stats = MeasureCameraOcclusion(indoor, CameraOcclusionConfig{});
  CHECK(!stats.uniform_black);
}

TEST(camera_occlusion_requires_consecutive_frames) {
  std::vector<std::uint8_t> storage;
  const FrameBuffer occluded = MakeOccludedFrame(&storage);
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  for (int i = 0; i < 7; ++i) {
    CHECK(!tracker.NoteFrame(occluded));
    CHECK(!tracker.occluded());
  }
  CHECK(tracker.NoteFrame(occluded));  // 第 8 帧才触发
  CHECK(tracker.occluded());

  // 一帧正常画面立刻解除（遮挡解除自动消失）。
  std::vector<std::uint8_t> indoor_storage;
  const FrameBuffer indoor = MakeIndoorFrame(&indoor_storage);
  CHECK(!tracker.NoteFrame(indoor));
  CHECK(!tracker.occluded());
}

TEST(camera_occlusion_hardware_signal_mock) {
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  // 首次可用且遮挡：初始状态立即生效，不需要等像素帧。
  tracker.NoteHardware(true, true);
  CHECK(tracker.hardware_available());
  CHECK(tracker.hardware_occluded());
  CHECK(tracker.occluded());

  // 硬件解除需要连续 2 次轮询一致（去抖）。
  tracker.NoteHardware(true, false);
  CHECK(tracker.occluded());  // 第 1 次仍保持遮挡
  tracker.NoteHardware(true, false);
  CHECK(!tracker.occluded());  // 第 2 次才解除

  // 硬件可用时以硬件为准：暗房间/黑帧的像素判据不参与，不能误报。
  std::vector<std::uint8_t> storage;
  const FrameBuffer occluded = MakeOccludedFrame(&storage);
  for (int i = 0; i < 8; ++i) {
    tracker.NoteFrame(occluded);
  }
  CHECK(tracker.pixel_occluded());
  CHECK(!tracker.occluded());  // 硬件说未遮挡 → 不报
}

TEST(camera_occlusion_hardware_signal_debounce) {
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  tracker.NoteHardware(true, false);
  CHECK(!tracker.occluded());
  // 快速推拉：每次轮询都翻转，不应改变稳定状态。
  for (int i = 0; i < 6; ++i) {
    tracker.NoteHardware(true, true);
    CHECK(!tracker.occluded());
    tracker.NoteHardware(true, false);
    CHECK(!tracker.occluded());
  }
  // 连续 2 次 true 才生效。
  tracker.NoteHardware(true, true);
  CHECK(!tracker.occluded());
  tracker.NoteHardware(true, true);
  CHECK(tracker.occluded());
  // 连续 2 次 false 才解除。
  tracker.NoteHardware(true, false);
  CHECK(tracker.occluded());
  tracker.NoteHardware(true, false);
  CHECK(!tracker.occluded());
}

TEST(camera_occlusion_falls_back_to_pixels_without_hardware_signal) {
  // Win10 1809：没有 WinRT/MF 遮挡 API（available=false）。像素回退必须照常工作。
  std::vector<std::uint8_t> storage;
  const FrameBuffer occluded = MakeOccludedFrame(&storage);
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  tracker.NoteHardware(false, true);  // 不可用：即使 occluded 位为 true 也必须忽略
  CHECK(!tracker.hardware_available());
  CHECK(!tracker.occluded());
  for (int i = 0; i < 8; ++i) {
    tracker.NoteFrame(occluded);
  }
  CHECK(tracker.occluded());
  CHECK(tracker.pixel_occluded());
}

TEST(camera_occlusion_synthetic_source_never_reports) {
  std::vector<std::uint8_t> storage;
  const FrameBuffer occluded = MakeOccludedFrame(&storage);
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  tracker.SetSynthetic(true);
  tracker.NoteHardware(true, true);
  for (int i = 0; i < 16; ++i) {
    tracker.NoteFrame(occluded);
  }
  CHECK(!tracker.occluded());  // 合成源（测试）不报

  tracker.SetSynthetic(false);
  tracker.NoteHardware(true, true);
  CHECK(tracker.occluded());
}

TEST(camera_occlusion_invalid_frame_does_not_trigger) {
  CameraOcclusionTracker tracker(CameraOcclusionConfig{});
  FrameBuffer empty{};
  for (int i = 0; i < 16; ++i) {
    CHECK(!tracker.NoteFrame(empty));
  }
  CHECK(!tracker.occluded());
}

TEST(camera_occlusion_state_roundtrips_through_protocol) {
  nycdesk::protocol::CameraState state{};
  state.state = nycdesk::protocol::CameraStreamState::Streaming;
  state.camera_id = "cam-1";
  state.width = 640;
  state.height = 480;
  state.fps = 15;
  state.kbps = 800;
  state.occluded = true;
  const std::string wire = nycdesk::protocol::EncodeCameraState(state);
  nycdesk::protocol::CameraState decoded{};
  CHECK(nycdesk::protocol::DecodeCameraState(wire, &decoded));
  CHECK(decoded.occluded);

  // 老被控端不带 occluded：按未遮挡解释，且判别器仍认得这条消息。
  nycdesk::json::Value root;
  const std::string old_wire =
      "{\"state\":\"Streaming\",\"camera_id\":\"cam-1\",\"width\":640,\"height\":480,"
      "\"fps\":15,\"kbps\":800}";
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(old_wire, &root)));
  CHECK(nycdesk::protocol::IsCameraStateJson(root));
  nycdesk::protocol::CameraState old_state{};
  CHECK(nycdesk::protocol::DecodeCameraState(old_wire, &old_state));
  CHECK(!old_state.occluded);
}
