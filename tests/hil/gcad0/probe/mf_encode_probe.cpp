// P1-5 离线验收探针：BGRA BMP → MF 软件 H.264 → Annex-B 文件，并自解析输出。
//
// 为什么探针在 tests/ 而实现不在：与 win_capture_probe 同样的边界纪律 —— 平台层只做
// 「喂帧/取包」，造图案、写 BMP、统计 NAL、打印 JSON 都是测试代码。
//
// 用法：
//   mf_encode_probe --make-bmp out.bmp [--width 1920] [--height 1080]
//   mf_encode_probe --encode in.bmp [--frames 60] [--out out.h264] [--bitrate 8000] [--json]
//
// --encode 的帧序列不是同一张图重复：以 BMP 为底图，每帧叠加一个水平移动的色块，
// 既覆盖「静止大面积」也覆盖「局部运动」，避免编码器把 60 帧压成几个字节的假通过。
// pts 固定 33333us（30fps）。输出文件是 Annex-B，可直接用 ffprobe/ffplay 目视。
//
// 退出码：0 = 判据全过；1 = 未达标/运行失败；2 = 参数错误。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "bmp_io.hpp"
#include "pattern.hpp"
#include "probe_args.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/annexb.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/encoder.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::media::CreateVideoEncoder;
using nycdesk::media::EncodedPacket;
using nycdesk::media::EncoderConfig;
using nycdesk::media::VideoEncoder;

constexpr std::uint64_t kFrameIntervalUs = 33333;  // 30fps 的整数近似

// ---------------------------------------------------------------------------
// 输出包统计（与 encoder 内部的扫描口径一致）
// ---------------------------------------------------------------------------
std::string JsonEscape(const std::string& text) {
  std::string result;
  result.reserve(text.size() + 8);
  for (const char character : text) {
    if (character == '\\' || character == '"') {
      result.push_back('\\');
      result.push_back(character);
    } else if (character == '\n') {
      result += "\\n";
    } else {
      result.push_back(character);
    }
  }
  return result;
}

std::string Utf8(const std::wstring& text) {
  if (text.empty()) {
    return {};
  }
  // 每个 UTF-16 单元最多 3 字节，留 8 字节余量给代理对。
  std::string result(text.size() * 3u + 8u, '\0');
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                            result.data(), static_cast<int>(result.size()), nullptr,
                                            nullptr);
  if (written <= 0) {
    return {};
  }
  result.resize(static_cast<std::size_t>(written));
  return result;
}

void PrintJson(bool ok, int frames, std::uint64_t bytes, int nals, int vcl, int keyframes,
               bool first_has_sps_pps) {
  const double average = frames > 0 ? static_cast<double>(bytes) / frames : 0.0;
  std::printf(
      "{\"frames\":%d,\"bytes\":%llu,\"nals\":%d,\"vcl\":%d,\"keyframes\":%d,"
      "\"first_has_sps_pps\":%s,\"avg_bytes_per_frame\":%.0f,\"ok\":%s}\n",
      frames, static_cast<unsigned long long>(bytes), nals, vcl, keyframes,
      first_has_sps_pps ? "true" : "false", average, ok ? "true" : "false");
}

// ---------------------------------------------------------------------------
// 两个模式
// ---------------------------------------------------------------------------
int RunMakeBmp(const std::wstring& path, int width, int height) {
  std::vector<std::uint8_t> pattern;
  if (!nycdesk::hil_probe::MakePatternBackground(width, height, &pattern)) {
    std::fprintf(stderr, "图案尺寸非法（需正偶数）：%dx%d\n", width, height);
    return 2;
  }
  const bool ok = BmpWriteBgra32(path.c_str(), pattern.data(), pattern.size(), width, height);
  const std::string utf8_path = JsonEscape(Utf8(path));
  std::printf("{\"bmp\":\"%s\",\"width\":%d,\"height\":%d,\"bytes\":%llu,\"ok\":%s}\n", utf8_path.c_str(),
              width, height, static_cast<unsigned long long>(pattern.size()),
              ok ? "true" : "false");
  if (!ok) {
    std::fprintf(stderr, "写 BMP 失败（路径是否可写？）\n");
    return 1;
  }
  return 0;
}

int RunEncode(const std::wstring& input, const std::wstring& output, int frames, int bitrate_kbps) {
  BmpImage base;
  if (!BmpReadBgra32(input, &base)) {
    std::fprintf(stderr, "读 BMP 失败：请先用 --make-bmp 生成（仅支持 24/32bpp BI_RGB）\n");
    return 1;
  }

  EncoderConfig config;
  config.width = static_cast<std::uint16_t>(base.width);
  config.height = static_cast<std::uint16_t>(base.height);
  config.fps = 30;
  config.target_bitrate_kbps = static_cast<std::uint32_t>(bitrate_kbps);
  config.max_bitrate_kbps = static_cast<std::uint32_t>(bitrate_kbps) * 3u / 2u;
  config.keyframe_interval = 60;

  VideoEncoder* encoder = nullptr;
  const Status created = CreateVideoEncoder(config, &encoder);
  if (!IsOk(created) || encoder == nullptr) {
    std::fprintf(stderr, "CreateVideoEncoder 失败：%s\n", StatusName(created));
    return 1;
  }

  std::vector<std::uint8_t> stream;
  stream.reserve(static_cast<std::size_t>(bitrate_kbps) * 1000u / 8u * 2u + 4096u);

  int encoded_frames = 0;
  int keyframes = 0;
  int total_nals = 0;
  int total_vcl = 0;
  bool first_has_sps_pps = false;
  bool first_packet = true;
  const std::uint32_t stride = static_cast<std::uint32_t>(base.width) * 4u;

  auto drain = [&]() {
    for (;;) {
      EncodedPacket packet{};
      if (encoder->TakePacket(&packet) != Status::Ok) {
        break;
      }
      stream.insert(stream.end(), packet.data, packet.data + packet.size);
      const nycdesk::media::AnnexBNalStats stats =
          nycdesk::media::ScanAnnexB(packet.data, packet.size);
      total_nals += static_cast<int>(stats.start_codes);
      total_vcl += static_cast<int>(stats.vcl);
      if (packet.keyframe) {
        ++keyframes;
      }
      if (first_packet) {
        first_has_sps_pps = stats.sps && stats.pps;
        first_packet = false;
      }
    }
  };

  std::vector<std::uint8_t> frame_bgra;
  for (int frame = 0; frame < frames; ++frame) {
    if (!nycdesk::hil_probe::MakePatternFrame(base.width, base.height, frame, &frame_bgra)) {
      std::fprintf(stderr, "第 %d 帧图案生成失败\n", frame);
      encoder->Shutdown();
      delete encoder;
      return 1;
    }
    const std::uint64_t pts_us = static_cast<std::uint64_t>(frame) * kFrameIntervalUs;
    // Busy 时先排空已有输出再重试同一帧（重试逻辑在 probe_args.hpp 里）。
    const Status sent = ProbeSendWithRetry(
        [&]() { return encoder->Encode(MakeSpan(frame_bgra.data(), frame_bgra.size()), stride, pts_us); },
        drain);
    if (sent != Status::Ok) {
      std::fprintf(stderr, "第 %d 帧 Encode 失败：%s\n", frame, StatusName(sent));
      encoder->Shutdown();
      delete encoder;
      return 1;
    }
    ++encoded_frames;
    drain();
  }

  encoder->Shutdown();
  delete encoder;

  const bool wrote = ProbeWriteWholeFile(output, stream.data(), stream.size());
  const bool ok = wrote && encoded_frames == frames && keyframes >= 1 && first_has_sps_pps && !stream.empty();

  PrintJson(ok, encoded_frames, stream.size(), total_nals, total_vcl, keyframes, first_has_sps_pps);
  std::fprintf(stderr,
               "输入=%d×%d 帧=%d 码率=%dkbps 关键帧=%d 起始码=%d VCL=%d 首帧SPS+PPS=%s 写出=%s\n",
               base.width, base.height, encoded_frames, bitrate_kbps, keyframes, total_nals, total_vcl,
               first_has_sps_pps ? "是" : "否", wrote ? "成功" : "失败");
  if (!ok) {
    std::fprintf(stderr, "判据未过：frames==%d 且 keyframes>=1 且 first_has_sps_pps 且 bytes>0\n", frames);
    return 1;
  }
  return 0;
}

void PrintUsage() {
  std::fprintf(stderr,
               "用法：\n"
               "  mf_encode_probe --make-bmp out.bmp [--width 1920] [--height 1080]\n"
               "  mf_encode_probe --encode in.bmp [--frames 60] [--out out.h264] [--bitrate 8000] [--json]\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  ::SetConsoleOutputCP(CP_UTF8);

  std::wstring make_bmp;
  std::wstring encode_input;
  std::wstring output;
  int width = 1920;
  int height = 1080;
  int frames = 60;
  int bitrate = 8000;

  for (int index = 1; index < argc; ++index) {
    const std::wstring argument = argv[index];
    const bool has_next = (index + 1) < argc;
    if (argument == L"--make-bmp" && has_next) {
      make_bmp = argv[++index];
    } else if (argument == L"--encode" && has_next) {
      encode_input = argv[++index];
    } else if (argument == L"--out" && has_next) {
      output = argv[++index];
    } else if (argument == L"--width" && has_next) {
      width = ProbeIntArg(argv[++index], width, false);
    } else if (argument == L"--height" && has_next) {
      height = ProbeIntArg(argv[++index], height, false);
    } else if (argument == L"--frames" && has_next) {
      frames = ProbeIntArg(argv[++index], frames, false);
    } else if (argument == L"--bitrate" && has_next) {
      bitrate = ProbeIntArg(argv[++index], bitrate, false);
    } else if (argument == L"--json") {
      // 输出始终是 JSON 单行；保留开关只为调用方脚本可读。
    } else {
      ProbeReportUnknownArgument(argument);
      PrintUsage();
      return 2;
    }
  }

  if (!make_bmp.empty()) {
    return RunMakeBmp(make_bmp, width, height);
  }
  if (!encode_input.empty()) {
    if (output.empty()) {
      output = L"out.h264";
    }
    return RunEncode(encode_input, output, frames, bitrate);
  }
  PrintUsage();
  return 2;
}
