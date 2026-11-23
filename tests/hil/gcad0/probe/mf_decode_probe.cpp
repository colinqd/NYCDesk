// P1-5 离线回环验收探针：Annex-B H.264 → MF H.264 解码器 → NV12，并对参考帧算 PSNR/SSIM。
//
// 为什么探针在 tests/ 而实现不在：与 mf_encode_probe 同样的边界纪律 —— 平台层只做
// 「喂包/取帧」，造参考图案（pattern.hpp）、切访问单元、算指标、打印 JSON 都是测试代码。
//
// 用法：
//   mf_decode_probe --h264 in.h264 [--frames 60] [--skip 0] [--json]
//
// 参考帧同源：编码探针用 pattern.hpp 的第 frame 帧做输入，本探针用
// pattern.hpp 的第 (skip + 输出序号) 帧重建 BGRA，再经 BgraToNv12 得到参考 Y 平面。
// 两边图案来自同一份 header，PSNR/SSIM 里不会混进「图案不一致」的噪声。
//
// 指标口径：
//   * psnr_y_db：所有帧 Y 平面的全局 MSE → 10*log10(255^2/mse)；
//   * ssim_y：8×8 非重叠块 SSIM（C1=(0.01*255)^2, C2=(0.03*255)^2），逐帧块均值再对帧取均值；
//   * non_black_ratio：解码 Y > 24 的样本占比，仅辅助判断「不是全黑」。
//
// 判据：frames>=55 且 decode_errors==0 且 psnr_y_db>=35 且 ssim_y>=0.90。
// 退出码：0 = 判据全过；1 = 未达标/运行失败；2 = 参数错误。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "bmp_io.hpp"
#include "pattern.hpp"
#include "probe_args.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/quality.hpp"

namespace {

using nycdesk::media::AccumulateYPlane;
using nycdesk::media::BgraToNv12;
using nycdesk::media::ComputeNv12Layout;
using nycdesk::media::CreateVideoDecoder;
using nycdesk::media::DecodedFrame;
using nycdesk::media::DecoderConfig;
using nycdesk::media::NonBlackRatioY;
using nycdesk::media::Nv12Layout;
using nycdesk::media::PsnrY;
using nycdesk::media::SsimY;
using nycdesk::media::VideoDecoder;
using nycdesk::media::YPlaneQuality;

using nycdesk::ByteSpan;
using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::StatusName;

constexpr std::uint64_t kFrameIntervalUs = 33333;  // 30fps 的整数近似

// ---------------------------------------------------------------------------
// Annex-B 访问单元切分
// ---------------------------------------------------------------------------
// 先扫出每个 NAL 的起始偏移与类型；有 AUD（type 9）时以 AUD 为 AU 边界，
// 没有 AUD 时退化为「整文件作为一个包」（P1 编码器每帧都发 AUD，主路径不走退化）。
struct NalRef {
  std::size_t offset{0};
  std::uint8_t type{0};
};

std::vector<NalRef> ScanNals(const std::vector<std::uint8_t>& data) {
  std::vector<NalRef> nals;
  std::size_t index = 0;
  while (index + 3 <= data.size()) {
    if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) {
      const std::size_t header = index + 3;
      if (header < data.size()) {
        NalRef nal;
        nal.offset = index;
        nal.type = static_cast<std::uint8_t>(data[header] & 0x1Fu);
        nals.push_back(nal);
      }
      index += 3;
    } else {
      ++index;
    }
  }
  return nals;
}

// 返回 [起始偏移, 结束偏移) 的 AU 列表。
std::vector<std::pair<std::size_t, std::size_t>> SplitAccessUnits(const std::vector<NalRef>& nals,
                                                                 std::size_t file_size) {
  std::vector<std::pair<std::size_t, std::size_t>> units;
  bool has_aud = false;
  for (const NalRef& nal : nals) {
    if (nal.type == 9) {
      has_aud = true;
      break;
    }
  }
  if (!has_aud) {
    units.emplace_back(0, file_size);
    return units;
  }

  std::vector<std::size_t> starts;
  starts.push_back(nals.front().offset);
  for (const NalRef& nal : nals) {
    if (nal.type == 9 && nal.offset != nals.front().offset) {
      starts.push_back(nal.offset);
    }
  }
  starts.push_back(file_size);
  for (std::size_t index = 0; index + 1 < starts.size(); ++index) {
    units.emplace_back(starts[index], starts[index + 1]);
  }
  return units;
}

// ---------------------------------------------------------------------------
// 指标
// ---------------------------------------------------------------------------
// 公式在 common/media/quality.hpp：探针与会话端必须同口径（数值不允许两套实现）。
void AccumulateFrame(const DecodedFrame& frame, const std::vector<std::uint8_t>& reference_nv12,
                     YPlaneQuality* acc) {
  if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
    return;
  }
  // BgraToNv12 的输出是紧密排布，参考图 stride 就是宽度。
  AccumulateYPlane(frame.data, frame.stride, reference_nv12.data(), frame.width, frame.width,
                   frame.height, acc);
}

// ---------------------------------------------------------------------------
// 主流程
// ---------------------------------------------------------------------------
void PrintJson(int frames, std::uint64_t bytes_in, int decode_errors, double avg_ms_per_frame,
               const YPlaneQuality& acc, bool ok) {
  std::printf(
      "{\"frames\":%d,\"bytes_in\":%llu,\"decode_errors\":%d,\"avg_ms_per_frame\":%.3f,"
      "\"non_black_ratio\":%.4f,\"psnr_y_db\":%.2f,\"ssim_y\":%.4f,\"ok\":%s}\n",
      frames, static_cast<unsigned long long>(bytes_in), decode_errors, avg_ms_per_frame,
      NonBlackRatioY(acc), PsnrY(acc), SsimY(acc), ok ? "true" : "false");
}

void PrintUsage() {
  std::fprintf(stderr,
               "用法：\n"
               "  mf_decode_probe --h264 in.h264 [--frames 60] [--skip 0] [--json]\n");
}

int RunDecode(const std::wstring& input, int max_frames, int skip) {
  std::vector<std::uint8_t> file;
  if (!ProbeReadWholeFile(input, &file)) {
    std::fprintf(stderr, "读 H.264 文件失败（路径是否存在？）\n");
    return 1;
  }
  const std::vector<NalRef> nals = ScanNals(file);
  if (nals.empty()) {
    std::fprintf(stderr, "文件里没有 Annex-B 起始码\n");
    return 1;
  }
  const auto units = SplitAccessUnits(nals, file.size());

  DecoderConfig config;
  config.codec = nycdesk::protocol::Codec::H264;
  config.chroma = nycdesk::protocol::Chroma::Yuv420;
  config.prefer_hardware = false;

  VideoDecoder* decoder = nullptr;
  const Status created = CreateVideoDecoder(config, &decoder);
  if (!IsOk(created) || decoder == nullptr) {
    std::fprintf(stderr, "CreateVideoDecoder 失败：%s\n", StatusName(created));
    return 1;
  }

  YPlaneQuality acc;
  std::vector<std::uint8_t> reference_bgra;
  std::vector<std::uint8_t> reference_nv12;
  int decoded_frames = 0;
  int decode_errors = 0;
  int fed_units = 0;
  int width = 0;
  int height = 0;

  auto drain = [&]() {
    for (;;) {
      DecodedFrame frame{};
      if (decoder->TakeFrame(&frame) != Status::Ok) {
        break;
      }
      // 指针只保证到下一次 Decode，必须在本轮立刻算完指标。
      if (frame.width == 0 || frame.height == 0) {
        ++decode_errors;
        continue;
      }
      if (width == 0) {
        width = frame.width;
        height = frame.height;
      }
      const bool same_size = static_cast<int>(frame.width) == width && static_cast<int>(frame.height) == height;
      if (same_size &&
          nycdesk::hil_probe::MakePatternFrame(width, height, skip + decoded_frames, &reference_bgra)) {
        Nv12Layout layout{};
        if (ComputeNv12Layout(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                              &layout)) {
          if (reference_nv12.size() < layout.size) {
            reference_nv12.resize(layout.size);
          }
          if (IsOk(BgraToNv12(MakeSpan(reference_bgra.data(), reference_bgra.size()),
                              static_cast<std::uint32_t>(width) * 4u,
                              static_cast<std::uint32_t>(width),
                              static_cast<std::uint32_t>(height), reference_nv12.data(),
                              reference_nv12.size()))) {
            AccumulateFrame(frame, reference_nv12, &acc);
          }
        }
      }
      ++decoded_frames;
    }
  };

  LARGE_INTEGER frequency{};
  LARGE_INTEGER begin{};
  LARGE_INTEGER end{};
  ::QueryPerformanceFrequency(&frequency);
  ::QueryPerformanceCounter(&begin);

  for (const auto& unit : units) {
    if (fed_units >= max_frames) {
      break;
    }
    const std::size_t length = unit.second - unit.first;
    if (length == 0) {
      continue;
    }
    const ByteSpan span = MakeSpan(file.data() + unit.first, length);
    const std::uint64_t pts_us = static_cast<std::uint64_t>(fed_units) * kFrameIntervalUs;
    // Busy 时先排空已有输出再重试同一包（重试逻辑在 probe_args.hpp 里）。
    const Status sent = ProbeSendWithRetry([&]() { return decoder->Decode(span, pts_us); }, drain);
    if (sent != Status::Ok) {
      ++decode_errors;
      std::fprintf(stderr, "第 %d 个访问单元 Decode 失败：%s\n", fed_units, StatusName(sent));
    }
    drain();
    ++fed_units;
  }

  // 文件结束：排空重排序缓冲里可能残留的帧。
  const Status flushed = decoder->Flush();
  if (!IsOk(flushed)) {
    ++decode_errors;
    std::fprintf(stderr, "Flush 失败：%s\n", StatusName(flushed));
  }
  drain();

  ::QueryPerformanceCounter(&end);

  decoder->Shutdown();
  delete decoder;

  const double elapsed_ms =
      frequency.QuadPart > 0
          ? (static_cast<double>(end.QuadPart - begin.QuadPart) * 1000.0) / static_cast<double>(frequency.QuadPart)
          : 0.0;
  const double avg_ms = decoded_frames > 0 ? elapsed_ms / static_cast<double>(decoded_frames) : 0.0;

  const bool ok = decoded_frames >= 55 && decode_errors == 0 && PsnrY(acc) >= 35.0 &&
                  SsimY(acc) >= 0.90;
  PrintJson(decoded_frames, static_cast<std::uint64_t>(file.size()), decode_errors, avg_ms, acc, ok);
  std::fprintf(stderr,
               "输入=%llu 字节 访问单元=%zu 解码帧=%d 尺寸=%dx%d 解码错误=%d PSNR_Y=%.2f dB "
               "SSIM_Y=%.4f 非黑占比=%.4f 平均=%.3f ms/帧\n",
               static_cast<unsigned long long>(file.size()), units.size(), decoded_frames, width, height,
               decode_errors, PsnrY(acc), SsimY(acc), NonBlackRatioY(acc), avg_ms);
  if (!ok) {
    std::fprintf(stderr, "判据未过：frames>=55 且 decode_errors==0 且 psnr_y_db>=35 且 ssim_y>=0.90\n");
    return 1;
  }
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  ::SetConsoleOutputCP(CP_UTF8);

  std::wstring input;
  int frames = 60;
  int skip = 0;

  int index = 1;
  while (index < argc) {
    const std::wstring argument = argv[index];
    ++index;
    if (argument == L"--h264" && index < argc) {
      input = argv[index++];
    } else if (argument == L"--frames" && index < argc) {
      frames = ProbeIntArg(argv[index++], frames, false);
    } else if (argument == L"--skip" && index < argc) {
      skip = ProbeIntArg(argv[index++], skip, true);
    } else if (argument == L"--json") {
      // 输出始终是 JSON 单行；保留开关只为调用方脚本可读。
    } else {
      ProbeReportUnknownArgument(argument);
      PrintUsage();
      return 2;
    }
  }

  if (input.empty()) {
    PrintUsage();
    return 2;
  }
  if (frames <= 0) {
    frames = 60;
  }
  return RunDecode(input, frames, skip);
}
