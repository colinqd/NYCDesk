// 同一块矩形在四条捕获路径下的像素统计 + 归因结论（COL-275 / NYCD-243 取证用）。
//
// 为什么需要它：宿主走 WGC 显示器捕获，而「我们自己的窗口在远端是黑/白框」既可能是
// DWM 合成层里就没有内容（引擎没画/没合成），也可能是内容在覆盖平面/独立翻转上、
// 显示器捕获读不到，还可能是窗口级捕获路径自己坏了。这四种情况的修法完全不同，
// 只跑一条路径分不开。四条路径读的不是同一层：
//   * wgc-window   —— DWM 里属于这个窗口的表面（WGC CreateForWindow）；
//   * WGC 显示器   —— DWM 合成结果（本仓库产品路径）；
//   * GDI BitBlt   —— 屏幕 DC（老路径，对独立翻转/覆盖平面同样不可见）；
//   * DXGI Desktop Duplication —— 24H2 起与 MPO 的交互不同，是第三条独立读数。
// 最后一行 region_compare 是判据：窗口捕获与显示器捕获都均匀 → no-content（窗口里没画）；
// 窗口有纹理、显示器均匀 → window-only-content（画了但没进合成）；反之为 display-only-content。
// 判据逻辑在 native/common/include/nycdesk/common/window_region_verdict.hpp，有单测。
//
// 红线：只统计**调用方指定的矩形**或**明确指定的那个窗口**，不落 BMP、不打印颜色/文本、
// 不整屏分析。输出只有 JSON：每帧一行 + 每路一行 summary + 一行 region_compare。
//
// 用法：
//   window_region_compare --x 328 --y 137 --w 1264 --h 781 --frames 6 \
//       --levels wgc-display,gdi,dxgi [--max-fps 30]
//   window_region_compare --title NYCDesk --frames 6 \
//       --levels wgc-window,wgc-display     # 窗口腿自己取客户区，忽略 --x/--y/--w/--h
//
// 退出码：0 = 至少一路取到帧（测量本身成功，不判断内容）；1 = 全部失败。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/common/window_region_verdict.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "win_probe_hooks.hpp"

namespace {

struct Options {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  int frames = 6;
  int max_fps = 30;
  std::string levels = "wgc-display,gdi,dxgi";
  // 窗口级捕获的目标标题。只有 --levels 里带 wgc-window 时才用得到。
  std::string title;
};

void Usage() {
  std::printf(
      "usage: window_region_compare --x X --y Y --w W --h H [--frames N] [--max-fps N]\n"
      "       [--levels wgc-display,gdi,dxgi,wgc-window] [--title T]\n"
      "       wgc-window 抓 --title 指定窗口的整块内容（忽略 --x/--y/--w/--h）\n");
}

// argv 是 UTF-8（控制台已切 65001）；窗口标题走 UTF-16。
std::wstring Widen(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (length <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
  wide.resize(static_cast<std::size_t>(length - 1));
  return wide;
}

bool ParseInt(const char* text, int* out) {
  if (text == nullptr || *text == '\0') {
    return false;
  }
  char* end = nullptr;
  const long value = std::strtol(text, &end, 10);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  *out = static_cast<int>(value);
  return true;
}

// 从一帧里裁出 [x,y,w,h) 并压成连续 BGRA8/NV12 行。坐标系是**帧内**像素，不是屏幕。
// 越界时返回 false（调用方据此报 crop-out-of-bounds，而不是拿半块数据算统计）。
bool CropFrame(const nycdesk::media::FrameBuffer& frame, int x, int y, int w, int h,
               std::vector<std::uint8_t>* out, int* out_stride, nycdesk::PixelFmt* out_format) {
  if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
    return false;
  }
  const int fw = static_cast<int>(frame.width);
  const int fh = static_cast<int>(frame.height);
  if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > fw || y + h > fh) {
    return false;
  }
  const int bytes_per_pixel = frame.format == nycdesk::PixelFmt::NV12 ? 1 : 4;
  const std::size_t row_bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(bytes_per_pixel);
  out->assign(row_bytes * static_cast<std::size_t>(h), 0);
  for (int row = 0; row < h; ++row) {
    const std::uint8_t* src = frame.data +
                              static_cast<std::size_t>(y + row) * static_cast<std::size_t>(frame.stride) +
                              static_cast<std::size_t>(x) * static_cast<std::size_t>(bytes_per_pixel);
    std::memcpy(out->data() + static_cast<std::size_t>(row) * row_bytes, src, row_bytes);
  }
  *out_stride = static_cast<int>(row_bytes);
  *out_format = frame.format;
  return true;
}

struct Stats {
  bool ok = false;
  double mean = 0.0;
  double stddev = 0.0;
  double non_black = 0.0;
  const char* verdict = "NoData";
};

// stddev 只作为诊断（判据仍由 BlackFrameDetector 独占，阈值不在这里复制）。
Stats Inspect(const std::vector<std::uint8_t>& pixels, int w, int h, int stride,
              nycdesk::PixelFmt format) {
  Stats stats;
  if (pixels.empty() || w <= 0 || h <= 0) {
    return stats;
  }
  nycdesk::BlackFrameDetector detector;
  const nycdesk::FrameVerdict verdict =
      detector.Inspect(nycdesk::ByteSpan{pixels.data(), pixels.size()}, static_cast<std::uint16_t>(w),
                       static_cast<std::uint16_t>(h), static_cast<std::uint32_t>(stride), format);
  stats.ok = true;
  stats.mean = detector.stats().last_luma_mean;
  stats.non_black = detector.stats().last_non_black_ratio;
  stats.verdict = nycdesk::FrameVerdictName(verdict);

  double sum = 0.0;
  double sum_sq = 0.0;
  long count = 0;
  const int step = 2;
  for (int row = 0; row < h; row += step) {
    const std::uint8_t* line = pixels.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(stride);
    for (int col = 0; col < w; col += step) {
      int luma = 0;
      if (format == nycdesk::PixelFmt::NV12) {
        luma = line[col];
      } else {
        const std::uint8_t* px = line + static_cast<std::size_t>(col) * 4u;
        const int b = px[0];
        const int g = px[1];
        const int r = px[2];
        luma = (77 * r + 150 * g + 29 * b) >> 8;
      }
      sum += static_cast<double>(luma);
      sum_sq += static_cast<double>(luma) * static_cast<double>(luma);
      ++count;
    }
  }
  if (count > 0) {
    const double mean = sum / static_cast<double>(count);
    stats.stddev = std::sqrt(std::max(0.0, sum_sq / static_cast<double>(count) - mean * mean));
  }
  return stats;
}

}  // namespace

int main(int argc, char** argv) {
  ::SetConsoleOutputCP(CP_UTF8);
  Options options;
  for (int index = 1; index < argc; ++index) {
    const std::string flag = argv[index];
    const bool has_value = (index + 1) < argc;
    if (flag == "--x" && has_value) {
      ParseInt(argv[++index], &options.x);
    } else if (flag == "--y" && has_value) {
      ParseInt(argv[++index], &options.y);
    } else if (flag == "--w" && has_value) {
      ParseInt(argv[++index], &options.w);
    } else if (flag == "--h" && has_value) {
      ParseInt(argv[++index], &options.h);
    } else if (flag == "--frames" && has_value) {
      ParseInt(argv[++index], &options.frames);
    } else if (flag == "--max-fps" && has_value) {
      ParseInt(argv[++index], &options.max_fps);
    } else if (flag == "--levels" && has_value) {
      options.levels = argv[++index];
    } else if (flag == "--title" && has_value) {
      options.title = argv[++index];
    } else if (flag == "--help" || flag == "-h") {
      Usage();
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", flag.c_str());
      Usage();
      return 2;
    }
  }
  // wgc-window 自己决定矩形（整块窗口内容），其余三路必须显式给矩形。
  const bool window_leg_requested = options.levels.find("wgc-window") != std::string::npos;
  if ((options.w <= 0 || options.h <= 0) && !window_leg_requested) {
    Usage();
    return 2;
  }
  if (window_leg_requested && options.title.empty()) {
    std::fprintf(stderr, "wgc-window 需要 --title\n");
    return 2;
  }

  struct Leg {
    const char* name;
    nycdesk::CaptureLevel level;
  };
  const Leg all_legs[] = {
      {"wgc-display", nycdesk::CaptureLevel::WgcDisplay},
      {"gdi", nycdesk::CaptureLevel::GdiDesktop},
      {"dxgi", nycdesk::CaptureLevel::DxgiDuplication},
      {"wgc-window", nycdesk::CaptureLevel::WgcWindow},
  };

  std::vector<std::string> requested;
  {
    std::string current;
    for (const char ch : options.levels) {
      if (ch == ',') {
        if (!current.empty()) {
          requested.push_back(current);
          current.clear();
        }
      } else if (ch != ' ') {
        current.push_back(ch);
      }
    }
    if (!current.empty()) {
      requested.push_back(current);
    }
  }

  struct LegResult {
    std::string name;
    Stats best;
  };
  std::vector<LegResult> results;
  int measured_legs = 0;
  for (const Leg& leg : all_legs) {
    if (std::find(requested.begin(), requested.end(), leg.name) == requested.end()) {
      continue;
    }
    nycdesk::media::MediaEngine* engine = nullptr;
    nycdesk::Status status = nycdesk::media::CreateMediaEngine(&engine);
    if (!nycdesk::IsOk(status) || engine == nullptr) {
      std::printf("{\"level\":\"%s\",\"ok\":false,\"detail\":\"create-engine=%s\"}\n", leg.name,
                  nycdesk::StatusName(status));
      continue;
    }
    nycdesk::media::MediaConfig config;
    config.max_fps = static_cast<std::uint16_t>(options.max_fps);
    status = engine->Init(config);
    if (!nycdesk::IsOk(status)) {
      std::printf("{\"level\":\"%s\",\"ok\":false,\"detail\":\"engine-init=%s\"}\n", leg.name,
                  nycdesk::StatusName(status));
      delete engine;
      continue;
    }
    const bool window_leg = leg.level == nycdesk::CaptureLevel::WgcWindow;
    if (window_leg) {
      // 窗口级捕获的目标只能通过探针钩子注入（公共契约没有 target_window，见
      // win_probe_hooks.hpp 的「契约缺口」）。钩子只影响下一次 Init。
      const nycdesk::Status target =
          nycdesk::media::win::SetWgcWindowTargetByTitle(Widen(options.title).c_str());
      if (!nycdesk::IsOk(target)) {
        std::printf("{\"level\":\"%s\",\"ok\":false,\"detail\":\"window-not-found=%s\"}\n",
                    leg.name, nycdesk::StatusName(target));
        delete engine;
        continue;
      }
    }
    nycdesk::media::CaptureRequest request;
    request.preferred = leg.level;
    request.display_id = 0;
    request.max_fps = static_cast<std::uint16_t>(options.max_fps);
    request.allow_cursor = true;
    status = engine->capture().Init(request);
    if (!nycdesk::IsOk(status)) {
      std::printf("{\"level\":\"%s\",\"ok\":false,\"detail\":\"capture-init=%s\"}\n", leg.name,
                  nycdesk::StatusName(status));
      engine->capture().Shutdown();
      delete engine;
      continue;
    }

    // 窗口级捕获的帧含标题栏（WGC 抓的是窗口的可见边框内画面），直接统计会把
    // 标题栏的纹理当成「窗口内容」。用客户区相对窗口左上角的偏移裁掉非客户区；
    // 取到的帧比客户区略小（WGC 不含不可见的调整边框），裁剪时按帧尺寸夹紧。
    int window_crop_x = 0;
    int window_crop_y = 0;
    int window_crop_w = 0;
    int window_crop_h = 0;
    if (window_leg) {
      RECT window_rect{};
      RECT client{};
      POINT client_origin{0, 0};
      const HWND target = nycdesk::media::win::GetWgcWindowTarget();
      if (target != nullptr && ::GetWindowRect(target, &window_rect) &&
          ::GetClientRect(target, &client) && ::ClientToScreen(target, &client_origin)) {
        window_crop_x = client_origin.x - window_rect.left;
        window_crop_y = client_origin.y - window_rect.top;
        window_crop_w = client.right - client.left;
        window_crop_h = client.bottom - client.top;
        if (window_crop_x < 0 || window_crop_y < 0 || window_crop_w <= 0 || window_crop_h <= 0) {
          window_crop_w = 0;
          window_crop_h = 0;
        }
      }
    }

    int frames = 0;
    int timeouts = 0;
    int crop_failures = 0;
    Stats best;
    const std::uint64_t started_us = [] {
      LARGE_INTEGER frequency{};
      LARGE_INTEGER counter{};
      ::QueryPerformanceFrequency(&frequency);
      ::QueryPerformanceCounter(&counter);
      return static_cast<std::uint64_t>(
          static_cast<double>(counter.QuadPart) * 1000000.0 / static_cast<double>(frequency.QuadPart));
    }();
    const auto now_us = [] {
      LARGE_INTEGER frequency{};
      LARGE_INTEGER counter{};
      ::QueryPerformanceFrequency(&frequency);
      ::QueryPerformanceCounter(&counter);
      return static_cast<std::uint64_t>(
          static_cast<double>(counter.QuadPart) * 1000000.0 / static_cast<double>(frequency.QuadPart));
    };
    while (frames < options.frames && now_us() - started_us < 3000000ull) {
      nycdesk::media::FrameBuffer frame{};
      const nycdesk::Status acquired = engine->capture().Acquire(&frame);
      if (acquired == nycdesk::Status::Timeout) {
        ++timeouts;
        ::Sleep(5);
        continue;
      }
      if (!nycdesk::IsOk(acquired)) {
        std::printf("{\"level\":\"%s\",\"ok\":false,\"detail\":\"acquire=%s\"}\n", leg.name,
                    nycdesk::StatusName(acquired));
        break;
      }
      std::vector<std::uint8_t> cropped;
      int stride = 0;
      nycdesk::PixelFmt format = nycdesk::PixelFmt::BGRA8;
      Stats stats;
      // 窗口级捕获的帧就是窗口内容本身，矩形从帧上取；其余三路裁调用方给的屏幕矩形。
      int crop_x = options.x;
      int crop_y = options.y;
      int crop_w = options.w;
      int crop_h = options.h;
      if (window_leg) {
        const int frame_w = static_cast<int>(frame.width);
        const int frame_h = static_cast<int>(frame.height);
        crop_x = std::min(window_crop_x, frame_w - 1);
        crop_y = std::min(window_crop_y, frame_h - 1);
        crop_w = std::min(window_crop_w, frame_w - crop_x);
        crop_h = std::min(window_crop_h, frame_h - crop_y);
      }
      if (CropFrame(frame, crop_x, crop_y, crop_w, crop_h, &cropped, &stride, &format)) {
        stats = Inspect(cropped, crop_w, crop_h, stride, format);
      } else {
        ++crop_failures;
      }
      const int frame_width = static_cast<int>(frame.width);
      const int frame_height = static_cast<int>(frame.height);
      engine->capture().Release(&frame);
      ++frames;
      if (stats.ok && (!best.ok || stats.non_black > best.non_black)) {
        best = stats;
      }
      std::printf(
          "{\"level\":\"%s\",\"frame\":%d,\"frame_size\":\"%dx%d\",\"crop_ok\":%s,"
          "\"mean\":%.2f,\"std\":%.2f,\"non_black\":%.4f,\"verdict\":\"%s\"}\n",
          leg.name, frames, frame_width, frame_height, stats.ok ? "true" : "false", stats.mean,
          stats.stddev, stats.non_black, stats.verdict);
      // 静态窗口 WGC 只交一帧，后面全是超时；再等只是把 3 秒预算跑满。
      if (window_leg && stats.ok) {
        break;
      }
    }
    if (best.ok) {
      ++measured_legs;
    }
    results.push_back(LegResult{leg.name, best});
    std::printf(
        "{\"level\":\"%s\",\"summary\":true,\"frames\":%d,\"timeouts\":%d,\"crop_failures\":%d,"
        "\"best_mean\":%.2f,\"best_std\":%.2f,\"best_non_black\":%.4f,\"best_verdict\":\"%s\"}\n",
        leg.name, frames, timeouts, crop_failures, best.mean, best.stddev, best.non_black,
        best.verdict);
    engine->capture().Shutdown();
    delete engine;
    if (window_leg) {
      nycdesk::media::win::ClearWgcWindowTarget();
    }
  }

  // 结论只由数据决定：窗口级捕获 vs 显示器级捕获。
  // 显示器侧优先用产品路径（wgc-display），没测到就退到第一条测到的显示器路径。
  const auto find_result = [&results](const std::string& name) -> const LegResult* {
    for (const LegResult& result : results) {
      if (result.name == name) {
        return &result;
      }
    }
    return nullptr;
  };
  nycdesk::RegionSample window_sample;
  if (const LegResult* window = find_result("wgc-window"); window != nullptr && window->best.ok) {
    window_sample.measured = true;
    window_sample.mean = window->best.mean;
    window_sample.stddev = window->best.stddev;
    window_sample.non_black = window->best.non_black;
  }
  nycdesk::RegionSample display_sample;
  const LegResult* display_leg = find_result("wgc-display");
  if (display_leg == nullptr || !display_leg->best.ok) {
    display_leg = find_result("gdi");
  }
  if (display_leg == nullptr || !display_leg->best.ok) {
    display_leg = find_result("dxgi");
  }
  if (display_leg != nullptr && display_leg->best.ok) {
    display_sample.measured = true;
    display_sample.mean = display_leg->best.mean;
    display_sample.stddev = display_leg->best.stddev;
    display_sample.non_black = display_leg->best.non_black;
  }
  const nycdesk::RegionComparison comparison =
      nycdesk::CompareRegionSamples(window_sample, display_sample);
  std::printf(
      "{\"region_compare\":true,\"verdict\":\"%s\",\"window\":\"%s\",\"display\":\"%s\","
      "\"display_leg\":\"%s\",\"measured_legs\":%d}\n",
      nycdesk::RegionComparisonName(comparison),
      nycdesk::RegionContentName(nycdesk::ClassifyRegionSample(window_sample)),
      nycdesk::RegionContentName(nycdesk::ClassifyRegionSample(display_sample)),
      display_leg != nullptr ? display_leg->name.c_str() : "none", measured_legs);
  return measured_legs > 0 ? 0 : 1;
}
