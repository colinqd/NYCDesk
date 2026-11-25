// viewer 契约测试（W1.5）：media/viewer.hpp + input/local_input.hpp 的冻结语义。
//
// 覆盖：
//   1. offscreen 参考渲染器：每帧按 frame_<stream_id>_<frame_id>.bmp 落盘且像素一致；
//   2. 反证：未 Init / Shutdown 后 Present / 格式不符 / 尺寸不足都必须拒绝；
//   3. 脚本输入源：回放顺序与文件一致、Start 重复 → Busy、Stop/ReleaseAll 幂等且回到未捕获；
//   4. 非法脚本整体拒绝（不留半截捕获状态）。

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/input/local_input.hpp"
#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/viewer.hpp"

namespace {

using nycdesk::PixelFmt;
using nycdesk::Status;
using nycdesk::media::CreateOffscreenVideoRenderer;
using nycdesk::media::CreateScriptLocalInputSource;
using nycdesk::media::FrameBuffer;
using nycdesk::media::LocalInputEvent;
using nycdesk::media::LocalInputSource;
using nycdesk::media::ReadBmpBgra32;
using nycdesk::media::RenderTarget;
using nycdesk::media::VideoRenderer;

FrameBuffer MakeFrame(std::vector<std::uint8_t>* storage, std::uint16_t width, std::uint16_t height,
                      std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a = 0xFF) {
  storage->assign(static_cast<std::size_t>(width) * height * 4u, 0);
  for (std::size_t offset = 0; offset + 3 < storage->size(); offset += 4) {
    (*storage)[offset + 0] = b;
    (*storage)[offset + 1] = g;
    (*storage)[offset + 2] = r;
    (*storage)[offset + 3] = a;
  }
  FrameBuffer frame;
  frame.data = storage->data();
  frame.capacity = storage->size();
  frame.size = storage->size();
  frame.width = width;
  frame.height = height;
  frame.stride = static_cast<std::uint32_t>(width) * 4u;
  frame.format = PixelFmt::BGRA8;
  return frame;
}

struct InputRecorder {
  std::vector<LocalInputEvent> events;
};

void RecordInput(void* ctx, const LocalInputEvent& event) {
  static_cast<InputRecorder*>(ctx)->events.push_back(event);
}

void WriteScript(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path);
  file << text;
}

}  // namespace

TEST(viewer_contract_offscreen_writes_frame_files) {
  const std::filesystem::path directory = nycdesk::test::MakeScratchDirectory("nycdesk_viewer_offscreen");
  VideoRenderer* renderer = nullptr;
  CHECK_EQ(CreateOffscreenVideoRenderer(directory.string(), &renderer), Status::Ok);
  CHECK(renderer != nullptr);
  if (renderer == nullptr) {
    return;
  }

  RenderTarget target;
  target.width = 32;
  target.height = 24;
  target.stream_id = 7;
  CHECK_EQ(renderer->Init(target), Status::Ok);

  std::vector<std::uint8_t> first;
  const FrameBuffer frame1 = MakeFrame(&first, 32, 24, 0x10, 0x20, 0x30);
  CHECK_EQ(renderer->Present(frame1), Status::Ok);

  const std::filesystem::path first_path = directory / "frame_7_1.bmp";
  CHECK(std::filesystem::exists(first_path));

  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
  CHECK_EQ(ReadBmpBgra32(first_path.string(), &pixels, &width, &height), Status::Ok);
  CHECK_EQ(width, 32);
  CHECK_EQ(height, 24);
  CHECK_EQ(pixels.size(), static_cast<std::size_t>(32 * 24 * 4));
  if (pixels.size() >= 4) {
    CHECK_EQ(static_cast<int>(pixels[0]), 0x10);
    CHECK_EQ(static_cast<int>(pixels[1]), 0x20);
    CHECK_EQ(static_cast<int>(pixels[2]), 0x30);
  }

  std::vector<std::uint8_t> second;
  const FrameBuffer frame2 = MakeFrame(&second, 32, 24, 0xAA, 0xBB, 0xCC);
  CHECK_EQ(renderer->Present(frame2), Status::Ok);
  CHECK(std::filesystem::exists(directory / "frame_7_2.bmp"));

  renderer->Shutdown();
  CHECK_EQ(renderer->Present(frame2), Status::InvalidArgument);  // Shutdown 后不得复活
  delete renderer;

  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(viewer_contract_offscreen_rejects_bad_frames) {
  const std::filesystem::path directory = nycdesk::test::MakeScratchDirectory("nycdesk_viewer_offscreen_bad");
  VideoRenderer* renderer = nullptr;
  CHECK_EQ(CreateOffscreenVideoRenderer(directory.string(), &renderer), Status::Ok);
  if (renderer == nullptr) {
    return;
  }

  std::vector<std::uint8_t> storage;
  const FrameBuffer frame = MakeFrame(&storage, 8, 8, 1, 2, 3);
  CHECK_EQ(renderer->Present(frame), Status::InvalidArgument);  // 未 Init

  RenderTarget target;
  target.width = 8;
  target.height = 8;
  target.stream_id = 1;
  CHECK_EQ(renderer->Init(target), Status::Ok);

  FrameBuffer wrong_format = frame;
  wrong_format.format = PixelFmt::NV12;
  CHECK_EQ(renderer->Present(wrong_format), Status::NotSupported);  // 不偷偷转换

  FrameBuffer too_small = frame;
  too_small.size = 10;
  CHECK_EQ(renderer->Present(too_small), Status::InvalidArgument);

  CHECK_EQ(renderer->Resize(0, 10), Status::InvalidArgument);

  renderer->Shutdown();
  renderer->Shutdown();  // 幂等
  delete renderer;
  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(viewer_contract_local_input_replays_script_in_order) {
  const std::filesystem::path directory = nycdesk::test::MakeScratchDirectory("nycdesk_local_input");
  const std::filesystem::path script = directory / "input.ndjson";
  WriteScript(script,
              "# 注释与空行必须跳过\n"
              "\n"
              "{\"kind\":\"MouseMove\",\"seq\":1,\"x_norm\":100,\"y_norm\":200}\n"
              "{\"kind\":\"Key\",\"seq\":2,\"scan_code\":30,\"down\":true,\"modifiers\":0}\n"
              "{\"kind\":\"ReleaseAll\",\"seq\":3}\n");

  LocalInputSource* source = nullptr;
  CHECK_EQ(CreateScriptLocalInputSource(script.string(), &source), Status::Ok);
  CHECK(source != nullptr);
  if (source == nullptr) {
    return;
  }

  InputRecorder recorder;
  CHECK_EQ(source->Start(&RecordInput, &recorder), Status::Ok);
  CHECK(source->capturing());
  CHECK_EQ(recorder.events.size(), static_cast<std::size_t>(3));
  if (recorder.events.size() == 3) {
    CHECK(recorder.events[0].kind == nycdesk::protocol::InputKind::MouseMove);
    CHECK_EQ(recorder.events[0].x_norm, 100);
    CHECK_EQ(recorder.events[0].y_norm, 200);
    CHECK(recorder.events[1].kind == nycdesk::protocol::InputKind::Key);
    CHECK_EQ(recorder.events[1].scan_code, 30);
    CHECK(recorder.events[1].down);
    CHECK(recorder.events[2].kind == nycdesk::protocol::InputKind::ReleaseAll);
  }

  // 重复 Start 必须 Busy：不得静默再装一套钩子。
  CHECK_EQ(source->Start(&RecordInput, &recorder), Status::Busy);

  CHECK_EQ(source->ReleaseAll(), Status::Ok);
  CHECK(!source->capturing());
  CHECK_EQ(recorder.events.size(), static_cast<std::size_t>(4));
  if (recorder.events.size() == 4) {
    CHECK(recorder.events[3].kind == nycdesk::protocol::InputKind::ReleaseAll);
  }

  source->Stop();
  source->Stop();  // 幂等
  CHECK(!source->capturing());
  CHECK_EQ(source->ReleaseAll(), Status::Ok);  // 未捕获时也必须是 Ok

  delete source;
  nycdesk::test::RemoveScratchDirectory(directory);
}

TEST(viewer_contract_local_input_rejects_bad_script) {
  const std::filesystem::path directory = nycdesk::test::MakeScratchDirectory("nycdesk_local_input_bad");
  const std::filesystem::path script = directory / "bad.ndjson";
  WriteScript(script, "{\"kind\":\"MouseMove\",\"seq\":1}\n{ not-json }\n");

  LocalInputSource* source = nullptr;
  CHECK_EQ(CreateScriptLocalInputSource(script.string(), &source), Status::Ok);
  if (source != nullptr) {
    InputRecorder recorder;
    CHECK_EQ(source->Start(&RecordInput, &recorder), Status::InvalidArgument);
    CHECK(!source->capturing());          // 不做半截捕获
    CHECK(recorder.events.empty());       // 一行都不投递
    source->Stop();                       // 未启动时 Stop 也必须安全
    delete source;
  }

  LocalInputSource* missing = nullptr;
  CHECK_EQ(CreateScriptLocalInputSource((directory / "not-there.ndjson").string(), &missing), Status::Ok);
  if (missing != nullptr) {
    CHECK_EQ(missing->Start(&RecordInput, nullptr), Status::NotFound);
    delete missing;
  }

  CHECK_EQ(CreateScriptLocalInputSource("", &missing), Status::InvalidArgument);
  nycdesk::test::RemoveScratchDirectory(directory);
}
