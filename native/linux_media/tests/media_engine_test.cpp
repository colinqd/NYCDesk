// media_engine 套件：Linux 媒体引擎的装配、CaptureLevel 档位、黑帧策略与
// 「一帧真数据走完链路」（X11 抓帧 → 软件 H.264 编码 → 解码回图画质）。
//
// 这个套件需要活的 X server（Xvfb 亦可）。没有 DISPLAY 时每条用例自己跳过并打印原因，
// run-ci.sh 用 NYCDESK_REQUIRE_X11=1 把「跳过」变成失败 —— CI 里不许出现「绿但没跑」。
//
// 断言口径：所有「链通了」的结论都指明**通到哪一跳**：
//   * 抓帧这一跳    → 引擎返回的 BGRA 像素四象限颜色正确；
//   * 编码这一跳    → 包是 IDR 且自带 SPS/PPS；
//   * 码流这一跳    → 解码器解出来的尺寸/逐块 Y/整帧 PSNR 都对得上参考图。

#include "media_test_support.hpp"
#include "mini_test.hpp"
#include "x11_test_env.hpp"

#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "media_engine_linux.hpp"

// LadderPolicy（黑帧阈值）经 media_engine_linux.hpp → media/interfaces.hpp 传递进来，
// **不**直接 include capture_ladder.hpp：boundary_check 规则②把那一行算作「业务逻辑下沉」，
// 而本用例只是读 common 的阈值字段，没有复制任何判据。
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/quality.hpp"
#include "platform_caps.hpp"

namespace {

using nycdesk::CaptureLevel;
using nycdesk::CaptureLevelName;
using nycdesk::Status;
using nycdesk::linux_media::LinuxMediaEngine;
using nycdesk::linux_media::ProbeVaapiEncoder;
using nycdesk::linux_media::ProbeX11Capture;
namespace ts = nycdesk::linux_media::test_support;

using ts::DecodeAnnexB;
using ts::DecodedFrame;

using nycdesk::linux_media::x11_test::PatternWindow;
using nycdesk::linux_media::x11_test::QueryScreenSize;
using nycdesk::linux_media::x11_test::RequireDisplay;
using nycdesk::linux_media::x11_test::ScreenSize;
using nycdesk::media::MediaConfig;
using nycdesk::media::MediaEngine;

MediaConfig EngineConfig(const ScreenSize& screen) {
  MediaConfig config;
  config.max_width = static_cast<std::uint16_t>(screen.width);
  config.max_height = static_cast<std::uint16_t>(screen.height);
  config.max_fps = 30;
  config.max_bitrate_kbps = 4000;
  config.prefer_hardware = false;
  return config;
}

}  // namespace

TEST(media_engine_reports_x11_shm_level) {
  if (!RequireDisplay("media_engine_reports_x11_shm_level")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  CHECK(screen.width > 0 && screen.height > 0);

  MediaEngine* engine = nullptr;
  CHECK_EQ(nycdesk::media::CreateMediaEngine(&engine), Status::Ok);
  if (engine == nullptr) {
    return;
  }
  CHECK_EQ(engine->Init(EngineConfig(screen)), Status::Ok);

  nycdesk::media::CaptureRequest request;
  request.preferred = CaptureLevel::X11Shm;
  request.display_id = 0;
  request.max_fps = 30;
  CHECK_EQ(engine->capture().Init(request), Status::Ok);
  CHECK_EQ(engine->Start(), Status::Ok);

  // 验收 #3：Linux 必须报 X11Shm，不能报 GdiDesktop（后者在指标里等于「降级」）。
  std::printf("  level=%s (%d) cursor_baked=%d\n", CaptureLevelName(engine->capture().level()),
              static_cast<int>(engine->capture().level()), engine->capture().cursor_baked() ? 1 : 0);
  CHECK_EQ(engine->capture().level(), CaptureLevel::X11Shm);
  CHECK_EQ(engine->Stats().level, CaptureLevel::X11Shm);
  CHECK(std::string(CaptureLevelName(CaptureLevel::X11Shm)) == "x11_shm");
  // 没有 XFixes 就没有光标合成：上层据此不隐藏本地光标（NYCD-15 M6）。
  CHECK(!engine->capture().cursor_baked());

  CHECK_EQ(engine->Stop(), Status::Ok);
  delete engine;
}

TEST(media_engine_rejects_windows_only_levels) {
  if (!RequireDisplay("media_engine_rejects_windows_only_levels")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  LinuxMediaEngine engine;
  CHECK_EQ(engine.Init(EngineConfig(screen)), Status::Ok);

  // WGC/DXGI 在 Linux 上不存在。如实拒绝比「反正都是读屏」正确：后者会让
  // capture_level 报出一个本平台没有的级别，把指标引向一条不存在的回退链。
  nycdesk::media::CaptureRequest request;
  request.preferred = CaptureLevel::WgcDisplay;
  CHECK_EQ(engine.capture().Init(request), Status::NotSupported);
  request.preferred = CaptureLevel::DxgiDuplication;
  CHECK_EQ(engine.capture().Init(request), Status::NotSupported);
  // GdiDesktop 是 W3.3 之前的对外别名，仍按 X11 执行（但 level() 报 X11Shm）。
  request.preferred = CaptureLevel::GdiDesktop;
  CHECK_EQ(engine.capture().Init(request), Status::Ok);
  CHECK_EQ(engine.capture().level(), CaptureLevel::X11Shm);
}

TEST(media_engine_captures_pattern_and_encodes_real_frame) {
  if (!RequireDisplay("media_engine_captures_pattern_and_encodes_real_frame")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  // 图案窗口 640×400 贴在根窗口左上角：四象限各 320×200，采样点离边界很远，
  // Xvfb 的根窗口默认是黑的，所以只断言窗口区域内的像素。
  PatternWindow window(0, 0, 640, 400, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00);
  CHECK(window.ok());
  if (!window.ok()) {
    return;
  }

  LinuxMediaEngine engine;
  CHECK_EQ(engine.Init(EngineConfig(screen)), Status::Ok);
  nycdesk::media::CaptureRequest request;
  request.preferred = CaptureLevel::X11Shm;
  request.display_id = 0;
  CHECK_EQ(engine.capture().Init(request), Status::Ok);
  CHECK_EQ(engine.Start(), Status::Ok);

  LinuxMediaEngine::PumpOutput pump;
  const Status pumped = engine.PumpFrame(&pump);
  std::printf("  pump status=%s has_frame=%d has_packet=%d black=%d frame=%ux%u stride=%u\n",
              nycdesk::StatusName(pumped), pump.has_frame ? 1 : 0, pump.has_packet ? 1 : 0,
              pump.black ? 1 : 0, static_cast<unsigned>(pump.frame.width),
              static_cast<unsigned>(pump.frame.height), pump.frame.stride);
  CHECK_EQ(pumped, Status::Ok);
  CHECK(pump.has_frame);
  CHECK(!pump.black);  // 有内容就不该触发黑帧判据
  CHECK_EQ(pump.frame.width, static_cast<std::uint16_t>(screen.width));
  CHECK_EQ(pump.frame.height, static_cast<std::uint16_t>(screen.height));

  // ---- 第 1 跳：抓帧像素 ----
  // 引擎在 PumpFrame 内部已经 Release 了帧（像素内存仍归后端复用），所以这里先整块拷贝，
  // 后续任何一次 Acquire 都不会把参考图改掉。
  const std::size_t frame_bytes = static_cast<std::size_t>(pump.frame.stride) * pump.frame.height;
  std::vector<std::uint8_t> captured(pump.frame.data, pump.frame.data + frame_bytes);
  auto pixel = [&](unsigned x, unsigned y) {
    const std::uint8_t* at = captured.data() + static_cast<std::size_t>(y) * pump.frame.stride + x * 4u;
    return std::array<int, 3>{at[2], at[1], at[0]};  // BGRA → R,G,B
  };
  const std::array<int, 3> tl = pixel(160, 100);
  const std::array<int, 3> tr = pixel(480, 100);
  const std::array<int, 3> bl = pixel(160, 300);
  const std::array<int, 3> br = pixel(480, 300);
  std::printf("  TL=(%d,%d,%d) TR=(%d,%d,%d) BL=(%d,%d,%d) BR=(%d,%d,%d)\n", tl[0], tl[1], tl[2],
              tr[0], tr[1], tr[2], bl[0], bl[1], bl[2], br[0], br[1], br[2]);
  CHECK_EQ(tl[0], 0xFF);
  CHECK_EQ(tl[1], 0x00);
  CHECK_EQ(tl[2], 0x00);
  CHECK_EQ(tr[0], 0x00);
  CHECK_EQ(tr[1], 0xFF);
  CHECK_EQ(tr[2], 0x00);
  CHECK_EQ(bl[0], 0x00);
  CHECK_EQ(bl[1], 0x00);
  CHECK_EQ(bl[2], 0xFF);
  CHECK_EQ(br[0], 0xFF);
  CHECK_EQ(br[1], 0xFF);
  CHECK_EQ(br[2], 0x00);

  // ---- 第 2 跳：编码包 ----
  CHECK(pump.has_packet);
  const nycdesk::media::EncodedPacket& packet = pump.packet;
  std::printf("  packet size=%zu nals=%u keyframe=%d sps_pps=%d\n", packet.size,
              static_cast<unsigned>(packet.nals), packet.keyframe ? 1 : 0,
              packet.has_sps_pps ? 1 : 0);
  CHECK(packet.size > 0);
  CHECK(packet.keyframe);
  CHECK(packet.has_sps_pps);
  const std::vector<std::uint8_t> bitstream(packet.data, packet.data + packet.size);

  // ---- 第 3 跳：码流真的解回这张图 ----
  const std::vector<std::uint8_t> reference = ts::ReferenceY(
      captured, pump.frame.stride, screen.width, screen.height);
  CHECK_EQ(reference.size(), static_cast<std::size_t>(screen.width) * screen.height);
  // 容忍 12 级：屏幕内容编码 + 4:2:0 色度采样，图案窗口比编码器契约用例更大。
  const ts::RoundTrip trip =
      ts::RoundTripCheck(bitstream.data(), bitstream.size(),
                                                        reference, screen.width, screen.width,
                                                        screen.height, 12);
  CHECK(trip.decoded);
  CHECK(trip.Matches(screen.width, screen.height));
  CHECK(trip.quadrants_ok);
  CHECK(trip.psnr_db >= 35.0);

  // ---- 统计：报的是「发生了多少」，不是估的 ----
  const nycdesk::media::MediaStats stats = engine.Stats();
  std::printf("  stats level=%s frames_captured=%llu frames_encoded=%llu bitrate_kbps=%u\n",
              CaptureLevelName(stats.level),
              static_cast<unsigned long long>(stats.frames_captured),
              static_cast<unsigned long long>(stats.frames_encoded), stats.bitrate_kbps);
  CHECK_EQ(stats.level, CaptureLevel::X11Shm);
  CHECK_EQ(stats.frames_captured, static_cast<std::uint64_t>(1));
  CHECK_EQ(stats.frames_encoded, static_cast<std::uint64_t>(1));
  CHECK(stats.bitrate_kbps > 0);
  CHECK_EQ(engine.black_frames(), static_cast<std::uint64_t>(0));
  CHECK(!engine.black_exhausted());
}

TEST(media_engine_black_frames_are_counted_not_hidden) {
  if (!RequireDisplay("media_engine_black_frames_are_counted_not_hidden")) {
    return;
  }
  const ScreenSize screen = QueryScreenSize();
  // 不画任何窗口：Xvfb 的根窗口是纯黑。判黑由 common 的 BlackFrameDetector 做，
  // 引擎只按 common 的 LadderPolicy 阈值给出「无级可退」这个结论。
  LinuxMediaEngine engine;
  CHECK_EQ(engine.Init(EngineConfig(screen)), Status::Ok);
  nycdesk::media::CaptureRequest request;
  request.preferred = CaptureLevel::X11Shm;
  request.display_id = 0;
  CHECK_EQ(engine.capture().Init(request), Status::Ok);
  CHECK_EQ(engine.Start(), Status::Ok);

  const nycdesk::LadderPolicy policy;  // 阈值取自 common，不在用例里写死数字
  std::uint32_t black_seen = 0;
  for (std::uint32_t attempt = 0; attempt < policy.black_frames_to_fallback + 2u; ++attempt) {
    LinuxMediaEngine::PumpOutput pump;
    if (!nycdesk::IsOk(engine.PumpFrame(&pump))) {
      continue;
    }
    if (pump.black) {
      ++black_seen;
    }
  }
  std::printf("  black_frames=%llu black_seen=%u exhausted=%d\n",
              static_cast<unsigned long long>(engine.black_frames()), black_seen,
              engine.black_exhausted() ? 1 : 0);
  CHECK(black_seen > 0);
  CHECK_EQ(engine.black_frames(), static_cast<std::uint64_t>(black_seen));
  CHECK(engine.black_exhausted());  // 连黑超过阈值：本平台没有更低的级别可退

  // 黑屏不能改变级别，也不能偷偷把引擎停掉：黑是画面状态，不是链路状态。
  CHECK_EQ(engine.capture().level(), CaptureLevel::X11Shm);
  CHECK_EQ(engine.Stats().level, CaptureLevel::X11Shm);
}

TEST(media_engine_vaapi_probe_is_honest_without_gpu) {
  // 验收 #4：容器里没有 /dev/dri，VAAPI 探测必须如实返回 NotSupported。
  // 为什么用例自己再查一次节点：在有真 GPU 的开发机上这条断言会变成一条「永远绿不了」
  // 的假验收 —— 所以判据是「有没有渲染节点」，而不是「本机的固定结论」。
  const bool has_render_node = ts::HasRenderNode();
  const Status probed = ProbeVaapiEncoder();
  std::printf("  render_node=%d vaapi=%s detail=%s\n", has_render_node ? 1 : 0,
              nycdesk::StatusName(probed), nycdesk::linux_media::ProbeDetail());
  CHECK(ProbeX11Capture() == Status::Ok || !has_render_node);
  if (!has_render_node) {
    CHECK_EQ(probed, Status::NotSupported);
  } else {
    // 有渲染节点时不断言具体结论（可能只支持解码、可能驱动没装 media 栈），
    // 但探测必须给出一个明确答案且带原因，不许返回 Internal 当万能错。
    CHECK(probed != Status::Internal);
    CHECK(std::string(nycdesk::linux_media::ProbeDetail()).size() > 0);
  }
}

TEST(media_engine_reports_openh264_encoder_name) {
  // 验收（NYCD-47 #2）：引擎里那个编码器**自报** OpenH264，日志里的 encoder= 由 common 的
  // EncoderKindName 从 kind 拼出。钉 kind 而不是钉字符串，是因为换实现时字符串没人会记得改，
  // 而 kind 报错会让这里先红。不需要 X server：Init 只建编码器，不开捕获连接。
  LinuxMediaEngine engine;
  MediaConfig config;
  config.max_width = 1280;
  config.max_height = 800;
  config.max_fps = 30;
  config.max_bitrate_kbps = 4000;
  CHECK_EQ(engine.Init(config), Status::Ok);
  CHECK(engine.encoder() != nullptr);
  if (engine.encoder() == nullptr) {
    return;
  }
  CHECK_EQ(engine.encoder()->kind(), nycdesk::media::EncoderKind::OpenH264);
  const std::string name(engine.encoder_name());
  std::printf("  encoder_name=%s kind=%d\n", name.c_str(),
              static_cast<int>(engine.encoder()->kind()));
  CHECK(name == "openh264");
  // Linux 上不许出现 Windows 的牌子（NYCD-47：host_state 曾硬写 encoder=mf_software）。
  CHECK(name.find("mf_") == std::string::npos);
}
