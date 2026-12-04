// 码率—画质回环探针：BMP 序列 → 产品编码器 → 产品解码器 → 逐帧与**同一帧的源图**比 PSNR/SSIM。
//
// 为什么需要一个新的探针而不是复用 mf_encode_probe / mf_decode_probe：那两条的激励是
// pattern.hpp 的色块渐变，测不出「文字还读不读得出来」——而地板的唯一理由就是文字。
// mkdesk.py 生成的是一屏真实桌面（标题栏/菜单栏/边框/滚动条 + 13px 正文 + 12px 等宽代码），
// 本探针把这条序列一帧一帧喂进去。参考帧一律取**同一帧的源 BMP**，所以滚动这类运动不会
// 被当成编码误差（mf_decode_probe 只能比同一张静态图，动起来就只有噪声）。
//
// 编码器/解码器都是产品实现（CreateVideoEncoder / CreateVideoDecoder，与宿主、客户端同一份），
// 探针自己只做：读 BMP、喂帧、排空、比 Y 平面、写 JSON。指标公式在 common/media/quality.hpp，
// 与会话端同口径（不在探针里另写一份 PSNR/SSIM）。
//
// 用法：
//   seq_roundtrip_probe --seq DIR [--frames N] [--bitrate 2000] [--max-bitrate 0]
//                       [--keyframe-interval 60] [--fps 30] [--hardware 1]
//                       [--stream out.h264] [--dump DIR --dump-every 8] [--json]
//
// 输出：一行 JSON（stdout）+ 可读行（stderr）。退出码 0 = 跑完且判据过
// （全部帧解出来、0 个解码错误、至少一颗关键帧），1 = 未达标，2 = 参数错误。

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
#include "probe_args.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/annexb.hpp"
#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/quality.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::media::AccumulateYPlane;
using nycdesk::media::BgraToNv12;
using nycdesk::media::ComputeNv12Layout;
using nycdesk::media::CreateVideoDecoder;
using nycdesk::media::CreateVideoEncoder;
using nycdesk::media::DecodedFrame;
using nycdesk::media::DecoderConfig;
using nycdesk::media::EncodedPacket;
using nycdesk::media::EncoderConfig;
using nycdesk::media::Nv12Layout;
using nycdesk::media::PsnrY;
using nycdesk::media::SsimY;
using nycdesk::media::VideoDecoder;
using nycdesk::media::VideoEncoder;
using nycdesk::media::YPlaneQuality;

// 一帧的编码产物（探针按帧持有，这样解码端喂的是天然的访问单元边界）。
struct FramePackets {
  std::vector<std::uint8_t> bytes;
  bool keyframe{false};
};

int CountFrames(const std::wstring& directory, std::vector<std::wstring>* paths) {
  WIN32_FIND_DATAW data{};
  const std::wstring pattern = directory + L"\\*.bmp";
  HANDLE find = ::FindFirstFileW(pattern.c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return -1;
  }
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      continue;
    }
    if (_wcsicmp(data.cFileName, L"ref.bmp") == 0) {
      continue;   // 参考图副本不是序列的一帧
    }
    paths->push_back(directory + L"\\" + data.cFileName);
  } while (::FindNextFileW(find, &data) != 0);
  ::FindClose(find);
  std::sort(paths->begin(), paths->end());
  return static_cast<int>(paths->size());
}

bool LoadReferenceNv12(const std::wstring& path, std::vector<std::uint8_t>* nv12, int* width,
                       int* height, std::uint32_t* layout_stride) {
  BmpImage image;
  if (!BmpReadBgra32(path, &image)) {
    return false;
  }
  Nv12Layout layout{};
  if (!ComputeNv12Layout(static_cast<std::uint32_t>(image.width),
                         static_cast<std::uint32_t>(image.height), &layout)) {
    return false;
  }
  nv12->resize(layout.size);
  const Status converted = BgraToNv12(
      MakeSpan(image.bgra.data(), image.bgra.size()),
      static_cast<std::uint32_t>(image.width) * 4u, static_cast<std::uint32_t>(image.width),
      static_cast<std::uint32_t>(image.height), nv12->data(), nv12->size());
  if (!IsOk(converted)) {
    return false;
  }
  *width = image.width;
  *height = image.height;
  *layout_stride = layout.y_stride;
  return true;
}

void PrintUsage() {
  std::fprintf(stderr,
               "用法：seq_roundtrip_probe --seq DIR [--frames N] [--bitrate 2000] "
               "[--max-bitrate 0]\n"
               "       [--keyframe-interval 60] [--fps 30] [--hardware 1] [--stream out.h264]\n"
               "       [--dump DIR --dump-every 8] [--json]\n");
}

int Run(const std::wstring& sequence, int max_frames, int bitrate_kbps, int max_bitrate_kbps,
        int keyframe_interval, int fps, bool hardware, const std::wstring& stream_path,
        const std::wstring& dump_dir, int dump_every) {
  std::vector<std::wstring> paths;
  const int found = CountFrames(sequence, &paths);
  if (found <= 0) {
    std::fprintf(stderr, "序列目录里没有 .bmp：%ls\n", sequence.c_str());
    return 2;
  }
  const int frames = max_frames > 0 ? std::min(max_frames, found) : found;

  BmpImage base;
  if (!BmpReadBgra32(paths[0], &base)) {
    std::fprintf(stderr, "读 BMP 失败：%ls（仅支持 24/32bpp BI_RGB）\n", paths[0].c_str());
    return 2;
  }

  EncoderConfig config;
  config.width = static_cast<std::uint16_t>(base.width);
  config.height = static_cast<std::uint16_t>(base.height);
  config.fps = static_cast<std::uint16_t>(fps);
  config.target_bitrate_kbps = static_cast<std::uint32_t>(bitrate_kbps);
  config.max_bitrate_kbps = max_bitrate_kbps > 0
                                ? static_cast<std::uint32_t>(max_bitrate_kbps)
                                : static_cast<std::uint32_t>(bitrate_kbps) * 3u / 2u;
  config.keyframe_interval = static_cast<std::uint8_t>(keyframe_interval);
  config.prefer_hardware = hardware;

  VideoEncoder* encoder = nullptr;
  const Status created = CreateVideoEncoder(config, &encoder);
  if (!IsOk(created) || encoder == nullptr) {
    std::fprintf(stderr, "CreateVideoEncoder 失败：%s\n", StatusName(created));
    return 1;
  }
  const Status configured = encoder->Configure(config);
  if (!IsOk(configured)) {
    std::fprintf(stderr, "Configure 失败：%s\n", StatusName(configured));
    encoder->Shutdown();
    delete encoder;
    return 1;
  }

  const std::uint64_t interval_us = static_cast<std::uint64_t>(1000000 / (fps > 0 ? fps : 30));
  std::vector<FramePackets> packets(static_cast<std::size_t>(frames));
  int encoded_frames = 0;
  int keyframes = 0;
  std::uint64_t total_bytes = 0;
  // 每秒窗口字节数：事项 2 要看的是「峰值有没有顶穿目标」，平均值会把它抹平。
  std::vector<std::uint64_t> window_bytes(static_cast<std::size_t>((frames + fps - 1) / fps) + 1, 0);

  auto drain = [&](int frame_index) {
    for (;;) {
      EncodedPacket packet{};
      if (encoder->TakePacket(&packet) != Status::Ok) {
        break;
      }
      FramePackets& target = packets[static_cast<std::size_t>(frame_index)];
      target.bytes.insert(target.bytes.end(), packet.data, packet.data + packet.size);
      total_bytes += packet.size;
      window_bytes[static_cast<std::size_t>(frame_index / (fps > 0 ? fps : 30))] += packet.size;
      if (packet.keyframe) {
        target.keyframe = true;
        ++keyframes;
      }
    }
  };

  for (int index = 0; index < frames; ++index) {
    BmpImage image;
    if (!BmpReadBgra32(paths[static_cast<std::size_t>(index)], &image) || image.width != base.width ||
        image.height != base.height) {
      std::fprintf(stderr, "第 %d 帧读不出或尺寸不符：%ls\n", index,
                   paths[static_cast<std::size_t>(index)].c_str());
      encoder->Shutdown();
      delete encoder;
      return 1;
    }
    const std::uint64_t pts_us = static_cast<std::uint64_t>(index) * interval_us;
    const Status sent = ProbeSendWithRetry(
        [&]() {
          return encoder->Encode(
              MakeSpan(image.bgra.data(), image.bgra.size()),
              static_cast<std::uint32_t>(image.width) * 4u, pts_us);
        },
        [&]() { drain(index); });
    if (sent != Status::Ok) {
      std::fprintf(stderr, "第 %d 帧 Encode 失败：%s\n", index, StatusName(sent));
      encoder->Shutdown();
      delete encoder;
      return 1;
    }
    ++encoded_frames;
    drain(index);
  }
  // 收尾：编码器里可能还压着一两帧（B 帧重排/缓冲）。
  for (int index = std::max(0, frames - 4); index < frames; ++index) {
    drain(index);
  }
  encoder->Shutdown();
  delete encoder;

  if (!stream_path.empty()) {
    std::vector<std::uint8_t> stream;
    for (const FramePackets& entry : packets) {
      stream.insert(stream.end(), entry.bytes.begin(), entry.bytes.end());
    }
    (void)ProbeWriteWholeFile(stream_path, stream.data(), stream.size());
  }

  DecoderConfig decoder_config;
  decoder_config.codec = nycdesk::protocol::Codec::H264;
  decoder_config.chroma = nycdesk::protocol::Chroma::Yuv420;
  decoder_config.prefer_hardware = false;
  VideoDecoder* decoder = nullptr;
  const Status decoder_created = CreateVideoDecoder(decoder_config, &decoder);
  if (!IsOk(decoder_created) || decoder == nullptr) {
    std::fprintf(stderr, "CreateVideoDecoder 失败：%s\n", StatusName(decoder_created));
    return 1;
  }

  YPlaneQuality totals;
  std::vector<double> frame_psnr;
  int decoded_frames = 0;
  int decode_errors = 0;
  int reference_misses = 0;
  std::vector<std::uint8_t> reference_nv12;
  int reference_width = 0;
  int reference_height = 0;
  std::uint32_t reference_stride = 0;
  int reference_index = -1;

  auto compare = [&](const DecodedFrame& frame, int source_index) {
    if (source_index < 0 || source_index >= frames) {
      ++reference_misses;
      return;
    }
    if (source_index != reference_index) {
      if (!LoadReferenceNv12(paths[static_cast<std::size_t>(source_index)], &reference_nv12,
                             &reference_width, &reference_height, &reference_stride)) {
        ++reference_misses;
        return;
      }
      reference_index = source_index;
    }
    if (static_cast<int>(frame.width) != reference_width ||
        static_cast<int>(frame.height) != reference_height) {
      ++reference_misses;
      return;
    }
    YPlaneQuality single;
    AccumulateYPlane(frame.data, frame.stride, reference_nv12.data(), reference_stride, frame.width,
                     frame.height, &single);
    frame_psnr.push_back(PsnrY(single));
    AccumulateYPlane(frame.data, frame.stride, reference_nv12.data(), reference_stride, frame.width,
                     frame.height, &totals);
    // 落盘只写 Y 平面（灰度）：文字读不读得出只由亮度决定，而 NV12→BGRA 的色度重建
    // 客户端那边已有一份，探针再抄一遍只会多一个有漂移的实现。
    if (!dump_dir.empty() && dump_every > 0 && source_index % dump_every == 0) {
      std::vector<std::uint8_t> gray(static_cast<std::size_t>(frame.width) * frame.height * 4u, 0xFF);
      for (std::uint32_t row = 0; row < frame.height; ++row) {
        const std::uint8_t* source = frame.data + static_cast<std::size_t>(row) * frame.stride;
        std::uint8_t* target = gray.data() + static_cast<std::size_t>(row) * frame.width * 4u;
        for (std::uint32_t col = 0; col < frame.width; ++col) {
          target[col * 4u] = source[col];
          target[col * 4u + 1u] = source[col];
          target[col * 4u + 2u] = source[col];
        }
      }
      const std::wstring path = dump_dir + L"\\dec_" + std::to_wstring(source_index) + L".bmp";
      (void)BmpWriteBgra32(path.c_str(), gray.data(), gray.size(), static_cast<int>(frame.width),
                           static_cast<int>(frame.height));
    }
  };

  auto drain_decoder = [&]() {
    for (;;) {
      DecodedFrame frame{};
      const Status taken = decoder->TakeFrame(&frame);
      if (taken != Status::Ok) {
        if (taken != Status::NotFound) {
          ++decode_errors;
        }
        break;
      }
      // 解码顺序就是显示顺序（MF 解码器已重排），pts 只是交叉验证。
      const int by_pts = frame.pts_us == 0
                             ? -1
                             : static_cast<int>(frame.pts_us / interval_us);
      compare(frame, by_pts >= 0 && by_pts < frames ? by_pts : decoded_frames);
      ++decoded_frames;
    }
  };

  for (int index = 0; index < frames; ++index) {
    const FramePackets& entry = packets[static_cast<std::size_t>(index)];
    if (entry.bytes.empty()) {
      continue;
    }
    const std::uint64_t pts_us = static_cast<std::uint64_t>(index) * interval_us;
    const Status sent = ProbeSendWithRetry(
        [&]() { return decoder->Decode(MakeSpan(entry.bytes.data(), entry.bytes.size()), pts_us); },
        drain_decoder);
    if (sent != Status::Ok) {
      ++decode_errors;
    }
    drain_decoder();
  }
  const Status flushed = decoder->Flush();
  if (!IsOk(flushed)) {
    ++decode_errors;
  }
  drain_decoder();
  decoder->Shutdown();
  delete decoder;

  // worst 是"最差的那一帧"：平均值会把一颗糊掉的帧摊平，而用户看到的是那一帧。
  double worst = 999.0;
  for (const double value : frame_psnr) {
    worst = std::min(worst, value);
  }
  std::uint64_t peak_window = 0;
  for (const std::uint64_t value : window_bytes) {
    peak_window = std::max(peak_window, value);
  }
  const double average_kbps =
      encoded_frames > 0
          ? static_cast<double>(total_bytes) * 8.0 /
                (static_cast<double>(encoded_frames) * 1000.0 / static_cast<double>(fps))
          : 0.0;
  const double peak_kbps = static_cast<double>(peak_window) * 8.0 / 1000.0;
  const bool ok = encoded_frames == frames && decoded_frames >= frames - 2 && decode_errors == 0 &&
                  keyframes >= 1 && reference_misses == 0 && total_bytes > 0;

  std::printf("{\"frames\":%d,\"bytes\":%llu,\"kbps\":%.1f,\"peak_kbps\":%.1f,"
              "\"keyframes\":%d,\"decoded\":%d,\"decode_errors\":%d,\"reference_misses\":%d,"
              "\"psnr_y_db\":%.2f,\"psnr_worst_db\":%.2f,\"ssim_y\":%.4f,"
              "\"width\":%d,\"height\":%d,\"bitrate_kbps\":%d,\"max_kbps\":%u,"
              "\"hardware\":%d,\"ok\":%s}\n",
              encoded_frames, static_cast<unsigned long long>(total_bytes), average_kbps, peak_kbps,
              keyframes, decoded_frames, decode_errors, reference_misses, PsnrY(totals),
              frame_psnr.empty() ? 0.0 : worst, SsimY(totals), base.width, base.height,
              bitrate_kbps, static_cast<unsigned>(config.max_bitrate_kbps), hardware ? 1 : 0,
              ok ? "true" : "false");
  std::fprintf(stderr,
               "序列=%d 帧 尺寸=%dx%d 目标=%d kbps 上限=%u 实测=%.1f kbps 峰值(秒)=%.1f kbps\n"
               "关键帧=%d 解码=%d 错误=%d PSNR=%.2f dB（最差帧 %.2f）SSIM=%.4f\n",
               encoded_frames, base.width, base.height, bitrate_kbps,
               static_cast<unsigned>(config.max_bitrate_kbps), average_kbps, peak_kbps, keyframes,
               decoded_frames, decode_errors, PsnrY(totals), frame_psnr.empty() ? 0.0 : worst,
               SsimY(totals));
  return ok ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::wstring sequence;
  std::wstring stream_path;
  std::wstring dump_dir;
  int frames = 0;
  int bitrate = 2000;
  int max_bitrate = 0;
  int keyframe_interval = 60;
  int fps = 30;
  int dump_every = 0;
  bool hardware = false;
  bool json = false;

  for (int index = 1; index < argc; ++index) {
    const std::wstring argument = argv[index];
    const bool has_next = index + 1 < argc;
    if (argument == L"--seq" && has_next) {
      sequence = argv[++index];
    } else if (argument == L"--stream" && has_next) {
      stream_path = argv[++index];
    } else if (argument == L"--dump" && has_next) {
      dump_dir = argv[++index];
    } else if (argument == L"--dump-every" && has_next) {
      dump_every = ProbeIntArg(argv[++index], 0, true);
    } else if (argument == L"--frames" && has_next) {
      frames = ProbeIntArg(argv[++index], 0, true);
    } else if (argument == L"--bitrate" && has_next) {
      bitrate = ProbeIntArg(argv[++index], 2000, false);
    } else if (argument == L"--max-bitrate" && has_next) {
      max_bitrate = ProbeIntArg(argv[++index], 0, true);
    } else if (argument == L"--keyframe-interval" && has_next) {
      keyframe_interval = ProbeIntArg(argv[++index], 60, false);
    } else if (argument == L"--fps" && has_next) {
      fps = ProbeIntArg(argv[++index], 30, false);
    } else if (argument == L"--hardware") {
      hardware = true;
    } else if (argument == L"--json") {
      json = true;
    } else if (argument == L"--help" || argument == L"-h") {
      PrintUsage();
      return 0;
    } else {
      ProbeReportUnknownArgument(argument);
      PrintUsage();
      return 2;
    }
  }
  (void)json;
  if (sequence.empty()) {
    PrintUsage();
    return 2;
  }
  return Run(sequence, frames, bitrate, max_bitrate, keyframe_interval, fps, hardware, stream_path,
             dump_dir, dump_every);
}
