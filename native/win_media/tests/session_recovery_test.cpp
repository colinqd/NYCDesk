// 会话中途「画面丢失」的恢复验收：真 RunHost + 真 RunVideoClient + 真 MF 编码器 + 真回环。
//
// 为什么用脚本化的假采集后端，而不是真桌面：本机 WGC/DXGI 初始化即失败（真机日志是
// capture_level=gdi），而锁屏/切分辨率/全屏独占这三类真触发器不能在无人值守的机器上
// 反复按 —— 锁屏要人来解锁，切分辨率会改用户桌面。所以这里把**故障**做成脚本，把
// **恢复行为**交给被测的真实代码路径（host_runner 的会话主循环 + 真实编码器 + 真实链路）。
//
// 假后端不是"随便造个错"，每一处都照抄真后端在接口上的契约（否则测的是假货的行为）：
//
//   1. StickyCapture（建模 capture_dxgi.cpp）：AcquireNextFrame 拿到 DXGI_ERROR_ACCESS_LOST
//      之后复制会话**永久失效**，本类此后每次 Acquire 都返回 IoError，直到上层重新 Init
//      （文件头原文：「必须重新 Init —— 本类只把 access_lost 标出来，不在内部偷偷重建」）。
//      真机上这个错误的触发条件是切分辨率/全屏/显示器插拔/安全桌面。
//
//   2. StaleSurfaceCapture（建模 capture_gdi.cpp）：DIB 表面只在 Init 里按当时枚举到的
//      显示器尺寸建一次（RecreateSurface 只被 Init 调用）。分辨率变了之后 BitBlt 仍然
//      **成功**，只是往旧尺寸的表面上裁一块 —— 没有错误、没有新尺寸，上层看到的永远是
//      旧几何。用户看到的是「画面定格在旧分辨率的一角」。
//
//   3. 坏 stride 窗口：连续几帧的 stride 比 width*4 少 8 字节（BgraToNv12 的「小 stride
//      每行少读像素」判据会直接拒绝）。修复前 host 在 Encode 失败时置 video_done = true，
//      整条会话的画面就此永久停掉 —— 而真实世界里这类帧来自「DIB 表面还没按新几何重建」
//      的那一拍。
//
// 三个用例都断言同一件事：**故障窗口过去之后，客户端还能继续收到（新）帧**。
// 修复前它们全红 —— 这正是用户报的「连上之后会话中途画面丢失，日志里什么都没有」。
//
// 激励内容必须**每帧整屏都变**，这不是为了「给编码器点活干」：静止判定按 16px 格的
// 平均亮度差分（frame_change.hpp），只动一个字节在格子里会被平均成 0，于是 30fps 的
// 「会动的桌面」被判成静止，跳帧后客户端每 3 秒只剩 1 帧心跳 —— 恢复用例会假红（2026-11-30
// 在 MSVC ctest 上实测：`after_3s=3`、`video_static leave skipped=16`）。要验的是
// 「故障之后帧能回来」，激励就得先真的是一段在动的画面。
//
// 第四个用例反过来：真静止画面（像素一个都不变）遇到同样的粘性故障，恢复之后心跳帧
// 必须重新到达，且恢复后的第一帧必须是关键帧 —— 否则主控端在静默期后没有参考帧，
// 收到的心跳也解不出来。

#define WIN32_LEAN_AND_MEAN

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace {

using nycdesk::CaptureLevel;
using nycdesk::Status;
using nycdesk::transport::Listener;

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)
#define CHECK_EQ(actual, expected) CHECK((actual) == (expected))


std::uint16_t ReserveFreePort() {
  Listener* probe = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &probe)) || probe == nullptr) {
    return 0;
  }
  const std::uint16_t port = probe->bound_port();
  probe->Close();
  delete probe;
  return port;
}

std::uint64_t NowMs() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

// 采集脚本：三个正交的故障旋钮，全部以「第几帧」为触发点，所以用例是确定的而不是碰运气。
struct CaptureScript {
  std::uint16_t width{1280};
  std::uint16_t height{720};
  // 第 N 帧起进入「粘性故障」：之后每次 Acquire 都返回 IoError，直到 Init 被再次调用。
  std::uint32_t break_at_frame{0};
  std::uint32_t break_ms{1500};  // 触发条件持续多久（模拟分辨率切换/安全桌面尚未结束）
  // 第 N 帧起显示器几何变成 new_width × new_height；后端自身仍按旧尺寸出帧直到重新 Init。
  std::uint32_t resize_at_frame{0};
  std::uint16_t new_width{0};
  std::uint16_t new_height{0};
  // 第 [from, from+count) 帧的 stride 比 width*4 少 8 字节：BgraToNv12 直接判 InvalidArgument
  // （「小 stride 每行少读像素」），于是编码这一跳确定性失败 —— 这是「一帧坏几何把整条
  // 会话的画面永久停掉」的那条路径。
  std::uint32_t bad_stride_from{0};
  std::uint32_t bad_stride_count{0};
  // 激励是「会动的桌面」还是「真静止桌面」。恢复用例要用前者（否则静止判定会接管），
  // 心跳用例要用后者（它验的正是静止画面下恢复后还能不能出画）。
  bool vary_content{true};
};

class ScriptedCapture final : public nycdesk::media::CaptureBackend {
 public:
  explicit ScriptedCapture(CaptureScript script) : script_(script) {
    buffer_.assign(static_cast<std::size_t>(script.width) * 4u * script.height, 0x40);
  }

  CaptureLevel level() const override { return CaptureLevel::GdiDesktop; }

  Status Init(const nycdesk::media::CaptureRequest& request) override {
    ++inits_;
    display_id_ = request.display_id;
    // 表面几何在 Init 时按「枚举到的显示器」定一次；分辨率变了之后只有重新 Init 才跟上
    // （GDI 的 RecreateSurface 只在 Init 里被调用）。
    const bool resized = script_.resize_at_frame != 0 && frames_ >= script_.resize_at_frame;
    width_ = resized ? script_.new_width : script_.width;
    height_ = resized ? script_.new_height : script_.height;
    buffer_.assign(static_cast<std::size_t>(width_) * 4u * height_, 0x40);
    if (broken_) {
      reinit_since_fault_ = true;
    }
    return Status::Ok;
  }

  Status Acquire(nycdesk::media::FrameBuffer* out) override {
    if (broken_) {
      // 粘性失效：既要「重新 Init 过」（DXGI 的契约），也要等触发条件过去（分辨率切换/安全
      // 桌面结束）—— 两者缺一，真机上 Initialize 也起不来。
      if (reinit_since_fault_ && NowMs() - fault_at_ms_ >= script_.break_ms) {
        broken_ = false;
        reinit_since_fault_ = false;
      } else {
        return Status::IoError;
      }
    }
    ++frames_;
    if (script_.break_at_frame != 0 && frames_ >= script_.break_at_frame && !fault_started_) {
      fault_started_ = true;
      broken_ = true;
      fault_at_ms_ = NowMs();
      return Status::IoError;
    }
    std::uint32_t stride = static_cast<std::uint32_t>(width_) * 4u;
    if (script_.bad_stride_count != 0 && frames_ >= script_.bad_stride_from &&
        frames_ - script_.bad_stride_from < script_.bad_stride_count) {
      stride -= 8u;
    }
    FillFrame(width_, height_, stride, out);
    return Status::Ok;
  }

  void Release(nycdesk::media::FrameBuffer* frame) override {
    if (frame != nullptr) {
      frame->size = 0;
    }
  }

  std::vector<nycdesk::DisplayInfo> EnumerateDisplays() const override {
    std::vector<nycdesk::DisplayInfo> displays;
    nycdesk::DisplayInfo info{};
    info.id = display_id_;
    info.primary = true;
    // 枚举到的几何是「显示器现在有多大」，与后端手里的表面尺寸是两件事 —— GDI 的表面
    // 只在 Init 里按它重建，这正是陈旧几何的来源。
    const bool resized = script_.resize_at_frame != 0 && frames_ >= script_.resize_at_frame;
    info.width = resized ? script_.new_width : script_.width;
    info.height = resized ? script_.new_height : script_.height;
    displays.push_back(info);
    return displays;
  }

  void Shutdown() override { broken_ = false; }

  std::uint32_t inits() const { return inits_; }
  std::uint32_t frames() const { return frames_; }

 private:
  void FillFrame(std::uint16_t width, std::uint16_t height, std::uint32_t stride,
                 nycdesk::media::FrameBuffer* out) {
    const std::size_t bytes = static_cast<std::size_t>(stride) * height;
    if (buffer_.size() < bytes) {
      buffer_.assign(bytes, 0x40);
    }
    // 逐行填一次（不是逐像素算），但「会动的桌面」**整屏每帧都在变**：静止判定按 16px 格取
    // 平均亮度，一格里改一个字节等于没改；扫描线每帧下移 8 行，任何一格的平均亮度都变。
    for (std::uint32_t y = 0; y < height; ++y) {
      const std::uint8_t value = script_.vary_content
                                     ? static_cast<std::uint8_t>(y + frames_ * 8u)
                                     : static_cast<std::uint8_t>(0x40);
      std::memset(buffer_.data() + static_cast<std::size_t>(y) * stride, value, stride);
    }
    out->data = buffer_.data();
    out->capacity = buffer_.size();
    out->size = bytes;
    out->width = width;
    out->height = height;
    out->stride = stride;
    out->format = nycdesk::PixelFmt::BGRA8;
    out->display_id = display_id_;
    out->timestamp_us = 0;
    out->cursor_baked = false;
  }

  CaptureScript script_;
  std::vector<std::uint8_t> buffer_;
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint32_t display_id_{0};
  std::uint32_t inits_{0};
  std::uint32_t frames_{0};
  bool broken_{false};
  bool fault_started_{false};
  bool reinit_since_fault_{false};
  std::uint64_t fault_at_ms_{0};
};

// 客户端观测点：每收到一帧解出来的画面就记一条（时间 + 尺寸 + 是不是关键帧）。
// 关键帧要单独记：静默期之后主控端的参考链已经断了，收到一帧 P frame 也解不出来，
// 所以「恢复后出画」的真正判据是「恢复后收到过 IDR」。
struct FrameLog {
  struct Entry {
    std::uint64_t ms;
    std::uint16_t width;
    std::uint16_t height;
    bool keyframe;
  };

  mutable std::mutex mutex;
  std::vector<Entry> frames;

  void Add(const nycdesk::media::DecodedFrame& frame) {
    std::lock_guard<std::mutex> lock(mutex);
    frames.push_back(Entry{NowMs(), frame.width, frame.height, frame.keyframe});
  }

  std::size_t Count() const {
    std::lock_guard<std::mutex> lock(mutex);
    return frames.size();
  }

  std::size_t CountAfter(std::uint64_t since_ms) const {
    std::lock_guard<std::mutex> lock(mutex);
    std::size_t count = 0;
    for (const auto& item : frames) {
      if (item.ms >= since_ms) {
        ++count;
      }
    }
    return count;
  }

  std::size_t CountKeyframesAfter(std::uint64_t since_ms) const {
    std::lock_guard<std::mutex> lock(mutex);
    std::size_t count = 0;
    for (const auto& item : frames) {
      if (item.ms >= since_ms && item.keyframe) {
        ++count;
      }
    }
    return count;
  }

  std::pair<std::uint16_t, std::uint16_t> LastSize() const {
    std::lock_guard<std::mutex> lock(mutex);
    if (frames.empty()) {
      return std::make_pair<std::uint16_t, std::uint16_t>(0, 0);
    }
    return std::make_pair(frames.back().width, frames.back().height);
  }
};

struct RunningHost {
  std::thread thread;
  std::atomic<bool> stop{false};
  Status status = Status::Internal;
};

std::unique_ptr<RunningHost> StartHost(nycdesk::media::CaptureBackend* capture, std::uint16_t port,
                                       std::uint16_t fps,
                                       const std::function<void(nycdesk::session::HostConfig&)>& tweak = {}) {
  auto host = std::make_unique<RunningHost>();
  nycdesk::session::HostConfig config;
  std::snprintf(config.bind_addr, sizeof(config.bind_addr), "127.0.0.1");
  config.port = port;
  config.print_port = false;
  config.echo_only = true;  // 自动化绝不注入本机键鼠
  config.video = true;
  config.video_fps = fps;
  config.video_bitrate_kbps = 4000;
  config.capture = capture;
  config.capture_preferred = CaptureLevel::GdiDesktop;
  config.capture_ladder.push_back(CaptureLevel::GdiDesktop);
  config.stop_requested = &host->stop;
  if (tweak) {
    tweak(config);
  }
  RunningHost* raw = host.get();
  raw->thread = std::thread([raw, config]() { raw->status = nycdesk::session::RunHost(config); });
  return host;
}

void StopHost(std::unique_ptr<RunningHost>& host) {
  host->stop.store(true);
  if (host->thread.joinable()) {
    host->thread.join();
  }
}

Status RunVideoClientFor(std::uint16_t port, std::uint32_t seconds, FrameLog* log) {
  nycdesk::session::ClientConfig config;
  std::snprintf(config.endpoint.host, sizeof(config.endpoint.host), "127.0.0.1");
  config.endpoint.port = port;
  config.timeout_ms = 8000;
  config.receive_sec = seconds;
  config.stats_interval_sec = 0;
  config.tls.enabled = false;  // 回环明文：本用例验的是恢复行为，不是传输加密
  config.on_decoded_frame = [log](const nycdesk::media::DecodedFrame& frame) { log->Add(frame); };
  return nycdesk::session::RunClient(config);
}

}  // namespace

// 用例 1：粘性捕获失效（DXGI ACCESS_LOST 语义）之后必须自愈。
//
// 修复前的行为：Acquire 返回 IoError 时主机只打一行「捕获失败，视频降级」，此后每一拍
// 都继续拿到 IoError，**永远不重新 Init** → 客户端从此一帧都收不到，日志里再没有任何
// 后续行。用户看到的就是「画面定格」。
void RunStickyCaptureCase() {
  CaptureScript script;
  script.break_at_frame = 20;
  ScriptedCapture capture(script);
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);

  auto host = StartHost(&capture, port, 30);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  FrameLog log;
  const std::uint64_t fault_seen_ms = NowMs();
  const Status client_status = RunVideoClientFor(port, 6, &log);
  // 故障在第 20 帧（≈0.7s）出现，之后要留出退避 + 恢复的时间，所以拿「后 3 秒」判定。
  const std::size_t resumed = log.CountAfter(fault_seen_ms + 3000);

  StopHost(host);

  CHECK(nycdesk::IsOk(client_status));
  CHECK(capture.inits() >= 2);  // 只有重新 Init 才能解开粘性失效
  CHECK(resumed >= 20);         // 故障窗口之后画面真的回来了（不是定格）
  std::printf("[sticky] decoded=%zu after_3s=%zu inits=%u frames=%u\n", log.Count(), resumed,
              capture.inits(), capture.frames());
}

// 用例 2：分辨率变了之后必须跟上新几何。
//
// 修复前的行为：GDI 的 DIB 只在 Init 里按显示器尺寸建一次，分辨率变了它照样 BitBlt
// 成功（往旧尺寸表面裁一块），所以**没有任何错误**可触发恢复 —— 帧尺寸一直是旧的，
// 客户端把旧尺寸的画面拉伸显示，内容被裁在角落里。判据只能是「主动比对枚举到的显示器
// 几何与当前出帧尺寸」。
void RunResizeCase() {
  CaptureScript script;
  script.width = 1280;
  script.height = 720;
  script.resize_at_frame = 20;
  script.new_width = 960;
  script.new_height = 540;
  ScriptedCapture capture(script);
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);

  auto host = StartHost(&capture, port, 30);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  FrameLog log;
  const Status client_status = RunVideoClientFor(port, 6, &log);
  const auto last_size = log.LastSize();

  StopHost(host);

  CHECK(nycdesk::IsOk(client_status));
  CHECK(capture.inits() >= 2);
  CHECK_EQ(last_size.first, static_cast<std::uint16_t>(960));
  CHECK_EQ(last_size.second, static_cast<std::uint16_t>(540));
  std::printf("[resize] decoded=%zu last=%ux%u inits=%u\n", log.Count(), last_size.first,
              last_size.second, capture.inits());
}

// 用例 3：编码失败之后必须重试/重建，而不是把视频永久停掉。
//
// 修复前的行为：`Encode` 返回错误 → `video_done = true` → 主循环再也不会取帧/编码，
// 客户端停在最后一帧。四帧坏 stride（每帧都会让 BgraToNv12 判定非法）就足以让整条会话
// 的画面永久损失 —— 而真实世界里这类帧来自「DIB 表面还没按新几何重建」的那一拍。
void RunEncoderFaultCase() {
  CaptureScript script;
  script.bad_stride_from = 20;
  script.bad_stride_count = 4;
  ScriptedCapture capture(script);
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);

  auto host = StartHost(&capture, port, 30);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  FrameLog log;
  const std::uint64_t start_ms = NowMs();
  const Status client_status = RunVideoClientFor(port, 6, &log);
  const std::size_t resumed = log.CountAfter(start_ms + 3000);

  StopHost(host);

  CHECK(nycdesk::IsOk(client_status));
  CHECK(resumed >= 20);
  std::printf("[encoder] decoded=%zu after_3s=%zu frames=%u\n", log.Count(), resumed,
              capture.frames());
}

// 用例 4：静止桌面 + 粘性捕获失效（同一个故障，另一种内容）。
//
// 为什么必须单独有用例：静止桌面上被控端**一帧都不发**（2026-12-01：每秒那颗"心跳"
// 几乎总是 IDR，低码率下直接吃预算，改为靠 session.stats/TCP 维持活性）。所以拿用例 1 的
// 「≥20 帧」去套静止画面必然是错的，而把断言改小到"0 也行"又会把真正的故障（画面永久定格）
// 放过去。
// 这里验的是静止画面下恢复链路的**两条**真实要求：
//   1. 故障修好后必须**补一帧**（不是零帧就结束）—— 靠的是"捕获重建/对端要 IDR 时即使
//      内容没变也必须发"，这条是新契约里唯一的"解冻"手段；
//   2. 那一帧必须是 IDR（静默期之后主控端的参考链已经断了，只发 P frame 等于没恢复）。
void RunStaticHeartbeatCase() {
  CaptureScript script;
  script.break_at_frame = 20;
  script.vary_content = false;
  ScriptedCapture capture(script);
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);

  auto host = StartHost(&capture, port, 30);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  FrameLog log;
  const std::uint64_t fault_seen_ms = NowMs();
  const Status client_status = RunVideoClientFor(port, 6, &log);
  // 故障在第 20 帧（≈0.7s）出现，break_ms=1500 之后才允许恢复；IDR 在恢复那一拍发出，
  // 所以关键帧从「故障 + 1.5s」开始数。静止期没有心跳，恢复后那一**帧**就是全部（不是 2 帧）。
  const std::size_t resumed = log.CountAfter(fault_seen_ms + 1500);
  const std::size_t keyframes = log.CountKeyframesAfter(fault_seen_ms + 1500);

  StopHost(host);

  CHECK(nycdesk::IsOk(client_status));
  CHECK(capture.inits() >= 2);
  // 新契约：恢复后至少补一帧（旧契约是"1fps 心跳至少 2 帧"，心跳已按 Captain 决定删除）。
  CHECK(resumed >= 1);
  CHECK(keyframes >= 1);
  // 反面断言：静止桌面不许变成"一直在发"—— 否则这条用例就不再盯着跳帧了。
  CHECK(log.Count() < 20);
  std::printf("[static] decoded=%zu after_3s=%zu keyframes=%zu inits=%u frames=%u\n", log.Count(),
              resumed, keyframes, capture.inits(), capture.frames());
}

// ---------------------------------------------------------------------------
// 用例 5：传 100 MB 文件期间，输入与视频还活着（schema_rev 21 的劣化判据）
// ---------------------------------------------------------------------------
//
// 要证的不是"文件能传完"（那是 e2e 的事），而是**另外两条通道没被文件和视频挤死**：
//   * 鼠标（Input.reliable）队列 P95 延迟相对空闲时劣化 <= 20%；
//   * 30 fps 的视频在传文件期间仍然持续出帧（帧间隔如实报，不断言上限 —— 文件让路给
//     视频的粒度是 8 块/轮，链路上必然看到抖动，把抖动断言成常数就是假验收）。
//
// 为什么必须在这个二进制里：被测对象是 host_runner + 客户端会话循环 + 真 MF 编码器 +
// 真回环。任何一环换成假对象，"文件把视频饿死"这类问题就测不出来。
// 输入只入队不注入（宿主带 echo_only）：这条用例绝不碰用户真实桌面。
//
// 两段窗口用**两个不同的 SendQueue**：延迟百分位在一个环形采样窗口里滚动，
// 混用它就分不出"空闲"和"传文件"的差别 —— 而那正是要看的东西。

namespace fs = std::filesystem;

constexpr std::uint64_t kInterferenceFileBytes = 100ull * 1024ull * 1024ull;
constexpr std::uint64_t kInterferenceIdleMs = 3000;
constexpr std::uint64_t kInterferenceBudgetMs = 180000;
constexpr std::uint64_t kInterferenceInputMs = 8;  // 125 Hz：接近真实鼠标采样上限
// 亚毫秒数字上的"<=1.2 倍"没有统计意义（空闲 P95 可能是 30 us，抖一下就是两倍），
// 所以断言取「1.2 x 空闲」与 2 ms 里**更宽**的那个。2 ms 是"用户还指得准"的经验上限。
constexpr std::uint64_t kInterferenceInputFloorUs = 2000;

std::uint64_t Percentile95(std::vector<std::uint64_t> values) {
  if (values.empty()) {
    return 0;
  }
  std::sort(values.begin(), values.end());
  // (std::min)：windows.h 的 min 宏会把 std::min( 拆成 std::( —— MSVC /W4 直接报 C2589。
  return values[(std::min)(values.size() * 95u / 100u, values.size() - 1)];
}

void WritePatternFile(const std::string& path, std::uint64_t size) {
  std::vector<std::uint8_t> block(1024u * 1024u);
  for (std::size_t index = 0; index < block.size(); ++index) {
    block[index] = static_cast<std::uint8_t>((index * 31u) % 251u);
  }
  std::ofstream out(fs::u8path(path), std::ios::binary | std::ios::trunc);
  std::uint64_t written = 0;
  while (written < size) {
    const std::size_t take =
        static_cast<std::size_t>((std::min<std::uint64_t>)(block.size(), size - written));
    out.write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(take));
    written += take;
  }
  out.flush();
}

struct LoadMetrics {
  std::uint64_t idle_input_p95_us{0};
  std::uint64_t load_input_p95_us{0};
  std::uint64_t load_file_p95_us{0};
  std::uint64_t idle_frame_p95_ms{0};
  std::uint64_t load_frame_p95_ms{0};
  std::uint64_t idle_frames{0};
  std::uint64_t load_frames{0};
  std::uint64_t idle_inputs{0};
  std::uint64_t load_inputs{0};
  std::uint64_t idle_inputs_enqueued{0};
  std::uint64_t load_inputs_enqueued{0};
  std::uint64_t load_iters{0};
  std::uint64_t load_pump_us{0};
  std::uint64_t load_sender_us{0};
  std::uint64_t load_queue_us{0};
  std::uint64_t load_drain_us{0};
  std::uint64_t load_inflight_max_bytes{0};
  std::uint64_t load_rate_bps{0};
  std::uint64_t cancel_drain_ms{0};
  std::uint64_t cancel_parts{0};
  // 会话循环的回合周期（起 -> 起）。它才是"输入从 UI 线程进队列之后要等多久"：
  // 生产者线程与消费者是两条线程（生产者在 runner 的输入队列上），消费者被一次写卡住多久，
  // 输入就要等多久。用队列自己的 delay_p95 量不到这件事 —— 入队和发出发生在同一拍里。
  std::uint64_t idle_iter_period_p95_us{0};
  std::uint64_t load_iter_period_p95_us{0};
  std::uint64_t load_iter_period_first_p95_us{0};
  std::uint64_t load_iter_period_second_p95_us{0};
  std::uint64_t load_seconds{0};
  bool file_done{false};
  bool file_ok{false};
  bool cancelled{false};
  std::string file_error;
};

// 客户端循环刻意照抄 RunFileClient 的形状（Pump -> sender.Pump -> queue.Pump -> 睡 1 ms）：
// "输入会不会被文件块堵住"取决于这个循环的真实节拍，而不是某个理想的调度器。
struct LoadRun {
  // 负载窗口多久（0 = 一直跑到传完）。限速链路上 100 MB 要跑一个多小时，所以那条用例
  // 只取一个固定窗口的样本，然后主动取消 —— 判据本来就是"传输期间"的排队行为。
  std::uint64_t load_window_ms{0};
  // 窗口结束时主动取消传输（限速链路用例要顺带验"取消不留 .part"）。
  bool cancel_at_end{false};
  // 取消之后盯着这个目录等到 .part 消失：慢链路上取消自己也要排队，所以要量"多久清掉"。
  std::string part_dir;
};

LoadMetrics RunLoadedClient(std::uint16_t port, const std::string& source, const LoadRun& run) {
  LoadMetrics metrics;
  nycdesk::SteadyClock clock;
  nycdesk::transport::Endpoint endpoint;
  std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
  endpoint.port = port;
  nycdesk::transport::SessionTlsConfig tls;
  tls.enabled = false;  // 回环明文：这里验的是通道间互相劣化，不是传输加密
  const nycdesk::transport::RelayEndpoint relay;
  const std::uint32_t connect_timeout_ms = 8000;
  auto dial = [endpoint, connect_timeout_ms, tls, relay](nycdesk::transport::Socket** out) -> Status {
    return nycdesk::transport::DialSessionOrRelay(endpoint, relay, tls, connect_timeout_ms, out);
  };
  std::unique_ptr<nycdesk::transport::Channel> channel = nycdesk::transport::MakeMessageChannel(
      dial, nycdesk::transport::ChannelConfig{}, clock);
  const Status opened = nycdesk::session::WaitForSessionOpen(*channel, clock, 8000);
  if (!nycdesk::IsOk(opened)) {
    metrics.file_error = std::string("dial:") + nycdesk::StatusName(opened);
    return metrics;
  }

  nycdesk::transport::SendQueue idle_queue(*channel, clock, nycdesk::transport::SendQueueConfig{});
  nycdesk::transport::SendQueue load_queue(*channel, clock, nycdesk::transport::SendQueueConfig{});
  nycdesk::session::PeerSessionConfig session_config;
  session_config.local_role = nycdesk::protocol::Role::Client;
  session_config.auto_active = true;
  session_config.grant_required = false;
  nycdesk::session::PeerSession session(*channel, clock, session_config);
  session.SetSendQueue(&idle_queue);

  nycdesk::session::FileTransferSender sender(load_queue, clock);
  sender.set_result_handler([&metrics](const nycdesk::session::FileSendResult& result) {
    metrics.file_done = true;
    metrics.file_ok = result.ok;
    metrics.file_error = result.error;
  });
  // 必须有这一行：peer_session 只负责把六条消息分流到"注册过的回调"上，
  // 没有 WireFileTransferHandlers 时 accept 会被静默丢掉（第一版本用例就是这么红的：
  // 客户端收得到 accept，但 file_accept_handler_ 是空的，于是永远停在 Offering）。
  nycdesk::session::FileReceivePolicy receiver_policy;
  receiver_policy.enabled = false;  // 本用例只发不收
  nycdesk::session::FileTransferReceiver receiver(load_queue, clock, receiver_policy);
  nycdesk::session::WireFileTransferHandlers(session, sender, receiver);

  std::uint32_t input_seq = 0;
  std::vector<std::uint64_t> idle_frames;
  std::vector<std::uint64_t> load_frames;
  std::vector<std::uint8_t> assembled;
  nycdesk::protocol::MediaHeader header{};
  const auto drain_frames = [&](std::vector<std::uint64_t>* into) {
    while (session.TakeFrame("host_to_client", &assembled, &header)) {
      into->push_back(NowMs());
    }
  };
  // 输入怎么进队列：SendInput 会先查 session.grant 的租约，而租约由真正的控制端
  // （UI/FFI 那一层）建立，本用例不建它 —— 直接按 SendInput 的同一编码把消息投进
  // Reliable 类。被测对象是「队列在文件块面前的优先级」，租约判定是一次内存查表，
  // 不在这条判据里；这样也避免把 grant 语义偷偷测成别的东西。
  const auto inject_input = [&](nycdesk::transport::SendQueue& queue) {
    nycdesk::protocol::Input message{};
    message.kind = nycdesk::protocol::InputKind::MouseMove;
    message.seq = input_seq++;
    // 生产者（主控端 UI）写的就是 x_norm/y_norm：夹具必须照生产者的字段造数据。
    message.x_norm = static_cast<std::uint16_t>(32000u + (message.seq * 97u) % 640u);
    message.y_norm = static_cast<std::uint16_t>(32000u + (message.seq * 53u) % 480u);
    const std::string body = nycdesk::protocol::EncodeInput(message);
    (void)queue.Send(nycdesk::transport::SendClass::Reliable,
                     nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                       body.size()));
    // 入队后立刻泵一次：本用例要量的是「队列把输入插到文件块前面」的决定有多快，
    // 而不是本线程 sleep(1ms) 在 Windows 上实际是 15.6ms 这件事（默认计时器粒度）。
    // 不泵的话 P95 会被那个量子整除成 15ms 量级，判据就永远量不出来。
    (void)queue.Pump();
  };

  std::uint64_t next_input_ms = 0;
  std::vector<std::uint64_t> idle_iter_starts;
  std::vector<std::uint64_t> load_iter_starts;
  const std::uint64_t idle_start_ms = NowMs();
  while (NowMs() - idle_start_ms < kInterferenceIdleMs) {
    idle_iter_starts.push_back(clock.NowUs());
    (void)session.Pump();
    (void)idle_queue.Pump();
    drain_frames(&idle_frames);
    const std::uint64_t now_ms = NowMs();
    if (now_ms >= next_input_ms) {
      inject_input(idle_queue);
      next_input_ms = now_ms + kInterferenceInputMs;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (channel->state() == nycdesk::transport::ChannelState::Closed) {
      break;
    }
  }
  {
    std::vector<std::uint64_t> periods;
    for (std::size_t index = 1; index < idle_iter_starts.size(); ++index) {
      periods.push_back(idle_iter_starts[index] - idle_iter_starts[index - 1]);
    }
    metrics.idle_iter_period_p95_us = Percentile95(periods);
  }
  metrics.idle_input_p95_us = idle_queue.stats().reliable.delay_p95_us;
  metrics.idle_inputs = idle_queue.stats().reliable.messages_sent;
  metrics.idle_inputs_enqueued = idle_queue.stats().reliable.messages_enqueued;
  metrics.idle_frames = idle_frames.size();
  {
    std::vector<std::uint64_t> intervals;
    for (std::size_t index = 1; index < idle_frames.size(); ++index) {
      intervals.push_back(idle_frames[index] - idle_frames[index - 1]);
    }
    metrics.idle_frame_p95_ms = Percentile95(intervals);
  }

  session.SetSendQueue(&load_queue);
  const Status offered = sender.Offer(source, nycdesk::session::FileDirection::ClientToHost);
  if (!nycdesk::IsOk(offered)) {
    metrics.file_error = std::string("offer:") + nycdesk::StatusName(offered);
    return metrics;
  }
  const std::uint64_t load_start_ms = NowMs();
  const std::uint64_t load_limit_ms =
      run.load_window_ms != 0 ? run.load_window_ms : kInterferenceBudgetMs;
  while (!metrics.file_done && NowMs() - load_start_ms < load_limit_ms) {
    ++metrics.load_iters;
    load_iter_starts.push_back(clock.NowUs());
    // 逐段计时："输入发不出去"到底是 Pump 堵在 socket 写、还是 sender 在读盘、
    // 还是队列自己在让路 —— 只看一个总时长分不出来，而这三者的修法完全不同。
    std::uint64_t phase_start_us = clock.NowUs();
    (void)session.Pump();
    std::uint64_t phase_us = clock.NowUs();
    metrics.load_pump_us += phase_us - phase_start_us;
    phase_start_us = phase_us;
    (void)sender.Pump();
    phase_us = clock.NowUs();
    metrics.load_sender_us += phase_us - phase_start_us;
    phase_start_us = phase_us;
    (void)load_queue.Pump();
    phase_us = clock.NowUs();
    metrics.load_queue_us += phase_us - phase_start_us;
    phase_start_us = phase_us;
    drain_frames(&load_frames);
    metrics.load_drain_us += clock.NowUs() - phase_start_us;
    metrics.load_inflight_max_bytes =
        (std::max)(metrics.load_inflight_max_bytes, channel->stats().send_queue_bytes);
    const std::uint64_t now_ms = NowMs();
    if (now_ms >= next_input_ms) {
      inject_input(load_queue);
      next_input_ms = now_ms + kInterferenceInputMs;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (channel->state() == nycdesk::transport::ChannelState::Closed) {
      break;
    }
  }
  metrics.load_seconds = (NowMs() - load_start_ms) / 1000u;
  metrics.cancelled = metrics.file_done && run.cancel_at_end;
  if (run.cancel_at_end && !metrics.file_done) {
    sender.Cancel("window_done");
    metrics.cancelled = true;
  }
  {
    std::vector<std::uint64_t> periods;
    for (std::size_t index = 1; index < load_iter_starts.size(); ++index) {
      periods.push_back(load_iter_starts[index] - load_iter_starts[index - 1]);
    }
    metrics.load_iter_period_p95_us = Percentile95(periods);
    // 窗口对半分：判据里"不随传输量增长"那一半就靠这两个数，别只报全窗口 P95。
    const std::size_t half = periods.size() / 2;
    metrics.load_iter_period_first_p95_us = Percentile95(std::vector<std::uint64_t>(
        periods.begin(), periods.begin() + static_cast<std::ptrdiff_t>(half)));
    metrics.load_iter_period_second_p95_us = Percentile95(std::vector<std::uint64_t>(
        periods.begin() + static_cast<std::ptrdiff_t>(half), periods.end()));
  }
  metrics.load_rate_bps = load_queue.link_bytes_per_second();
  // 取消之后 .part 必须消失。慢链路上取消消息自己也要排队（Reliable 优先，但通道里
  // 已经压在途文件块），所以按有界等待量测"多久清掉"：等不到就是真失败，不是没测到。
  if (metrics.cancelled || run.cancel_at_end) {
    const std::uint64_t drain_start_us = clock.NowUs();
    for (;;) {
      std::size_t parts = 0;
      std::error_code part_error;
      for (const auto& entry : fs::directory_iterator(fs::u8path(run.part_dir), part_error)) {
        if (!part_error && entry.path().extension() == ".part") {
          ++parts;
        }
      }
      if (parts == 0 || clock.NowUs() - drain_start_us > 30000000ull) {
        metrics.cancel_parts = parts;
        break;
      }
      (void)session.Pump();
      (void)load_queue.Pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    metrics.cancel_drain_ms = (clock.NowUs() - drain_start_us) / 1000u;
  }
  metrics.load_input_p95_us = load_queue.stats().reliable.delay_p95_us;
  metrics.load_inputs = load_queue.stats().reliable.messages_sent;
  metrics.load_inputs_enqueued = load_queue.stats().reliable.messages_enqueued;
  metrics.load_file_p95_us = load_queue.stats().file.delay_p95_us;
  metrics.load_frames = load_frames.size();
  {
    std::vector<std::uint64_t> intervals;
    for (std::size_t index = 1; index < load_frames.size(); ++index) {
      intervals.push_back(load_frames[index] - load_frames[index - 1]);
    }
    metrics.load_frame_p95_ms = Percentile95(intervals);
  }

  // 收尾说 Bye 再排空 300 ms：TCP 在接收缓冲非空时 close 会发 RST，把在途消息冲掉，
  // 宿主会把正常收工记成错误（视频路径踩过同一个坑，这里照抄它的收尾）。
  nycdesk::protocol::Bye bye;
  bye.code = "interference_done";
  (void)session.SendBye(bye);
  const std::uint64_t bye_ms = NowMs();
  std::vector<std::uint8_t> leftover;
  while (NowMs() - bye_ms < 300) {
    (void)session.Pump();
    (void)load_queue.Pump();
    while (channel->PollMessage(&leftover) == Status::Ok) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  channel->Close();
  return metrics;
}

void RunFileInterferenceCase() {
  std::error_code error;
  const fs::path root =
      fs::temp_directory_path(error) / "nycdesk-ft-interference" /
      std::to_string(static_cast<unsigned long long>(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "recv", error);
  const std::string source = (root / "source.bin").u8string();
  WritePatternFile(source, kInterferenceFileBytes);

  CaptureScript script;
  ScriptedCapture capture(script);  // 会动的桌面：静止会被跳帧，测不出视频负载
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    fs::remove_all(root, error);
    return;
  }
  auto host = StartHost(&capture, port, 30, [&](nycdesk::session::HostConfig& config) {
    config.allow_file_transfer = true;
    config.file_recv_dir = (root / "recv").u8string();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  const LoadMetrics metrics = RunLoadedClient(port, source, LoadRun{});
  StopHost(host);
  fs::remove_all(root, error);

  CHECK(metrics.file_done);
  CHECK(metrics.file_ok);
  if (!metrics.file_ok) {
    std::fprintf(stderr, "file transfer failed: %s\n", metrics.file_error.c_str());
  }
  // 空闲窗口里必须真的有输入消息走完 enqueue -> Channel（否则 p95 = 0 是"没测到"，
  // 不是"没有劣化"）——「没有坏东西」的断言必须配一条「好东西存在」的断言。
  CHECK(metrics.idle_inputs > 100);
  CHECK(metrics.load_inputs > 100);
  const std::uint64_t input_budget_us = (std::max<std::uint64_t>)(
      metrics.idle_input_p95_us * 12u / 10u, kInterferenceInputFloorUs);
  CHECK(metrics.load_input_p95_us <= input_budget_us);
  CHECK(metrics.idle_frames >= 10);
  CHECK(metrics.load_frames >= 10);
  std::printf(
      "[interference] file=%s seconds=%llu input_p95_us idle=%llu load=%llu budget=%llu "
      "file_p95_us=%llu inputs idle=%llu load=%llu frames idle=%llu load=%llu "
      "frame_p95_ms idle=%llu load=%llu\n",
      metrics.file_ok ? "ok" : "failed",
      static_cast<unsigned long long>(metrics.load_seconds),
      static_cast<unsigned long long>(metrics.idle_input_p95_us),
      static_cast<unsigned long long>(metrics.load_input_p95_us),
      static_cast<unsigned long long>(input_budget_us),
      static_cast<unsigned long long>(metrics.load_file_p95_us),
      static_cast<unsigned long long>(metrics.idle_inputs),
      static_cast<unsigned long long>(metrics.load_inputs),
      static_cast<unsigned long long>(metrics.idle_frames),
      static_cast<unsigned long long>(metrics.load_frames),
      static_cast<unsigned long long>(metrics.idle_frame_p95_ms),
      static_cast<unsigned long long>(metrics.load_frame_p95_ms));
}

// ---------------------------------------------------------------------------
// 限速链路：把真实链路速率压到 24 KB/s，验"传大文件时输入还跟得上"
// ---------------------------------------------------------------------------
//
// 为什么必须在这条链路上量：回环上清空几百 KB 是毫秒级，任何"让路粒度"都能过；
// 用户那条 24 KB/s 的链路差三个数量级，同样的字节数变成十几秒的队头延迟。
// 这里用一个进程内的令牌桶 TCP 代理，速率可注入、可复现，不拿真实 WiFi 凑数。
//
// 代理把两个方向都压到同一个速率（回执/信用也是真实链路的一部分），因此
// "发送端灌多快"完全由链路决定 —— 被测的是发送端的让路策略，不是内存带宽。

class ThrottledRelay {
 public:
  // rate_bytes_per_second：每个方向的令牌速率。
  bool Start(std::uint16_t target_port, std::uint64_t rate_bytes_per_second) {
    target_port_ = target_port;
    rate_ = rate_bytes_per_second == 0 ? 1 : rate_bytes_per_second;
    listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener_ == INVALID_SOCKET) {
      return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      return false;
    }
    int length = sizeof(address);
    if (::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      return false;
    }
    listen_port_ = ::ntohs(address.sin_port);
    if (::listen(listener_, 1) != 0) {
      return false;
    }
    thread_ = std::thread([this]() { AcceptLoop(); });
    return true;
  }

  std::uint16_t listen_port() const { return listen_port_; }

  void Stop() {
    stop_.store(true);
    if (listener_ != INVALID_SOCKET) {
      ::closesocket(listener_);
      listener_ = INVALID_SOCKET;
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    // 两个转发线程退出时**不关自己的 socket**（同一个 socket 两条线程，谁关都不对），
    // 所以这里统一关：关掉之后宿主才会看到 FIN 并收工 —— 不关就会卡在 StopHost 上
    // （第一版正是这样挂死的：用例做完了，宿主还在等一条永远不来的 FIN）。
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (client_ != INVALID_SOCKET) {
        ::closesocket(client_);
        client_ = INVALID_SOCKET;
      }
      if (host_ != INVALID_SOCKET) {
        ::closesocket(host_);
        host_ = INVALID_SOCKET;
      }
    }
    for (std::thread& worker : workers_) {
      if (worker.joinable()) {
        worker.join();
      }
    }
  }

 private:
  void AcceptLoop() {
    // 监听 socket 必须非阻塞：Stop() 要能从另一个线程把它收掉，而阻塞的 accept
    // 在 Windows 上不保证被 closesocket 唤醒（第一版就因此挂死过 15 分钟）。
    u_long nonblocking = 1;
    ::ioctlsocket(listener_, FIONBIO, &nonblocking);
    SOCKET client = INVALID_SOCKET;
    while (!stop_.load()) {
      client = ::accept(listener_, nullptr, nullptr);
      if (client != INVALID_SOCKET) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (client == INVALID_SOCKET) {
      return;
    }
    const SOCKET host = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    address.sin_port = ::htons(target_port_);
    if (host == INVALID_SOCKET ||
        ::connect(host, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      ::closesocket(client);
      if (host != INVALID_SOCKET) {
        ::closesocket(host);
      }
      return;
    }
    // 两个方向都设读超时：没有超时的阻塞 recv 会让 JoinWorker 永远等不到 stop_。
    // 收发都要超时：Stop() 要能 join 到这两个线程，而阻塞的 send 在对端不读时会永远不返回
    // （第一版就是卡在 join 一个卡死的 send 上，表现成"用例挂死"）。
    DWORD timeout_ms = 100;
    for (SOCKET socket : {client, host}) {
      ::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                   sizeof(timeout_ms));
      ::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                   sizeof(timeout_ms));
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      client_ = client;
      host_ = host;
    }
    workers_.push_back(std::thread([this, client, host]() { Forward(client, host); }));
    workers_.push_back(std::thread([this, host, client]() { Forward(host, client); }));
  }

  // 令牌桶转发：先按时间攒够令牌，再从源 socket 读、往目标 socket 写。
  // 读被限速 = TCP 窗口把压力一路传回发送端，这正是真实慢链路的行为。
  void Forward(SOCKET from, SOCKET to) {
    std::vector<char> buffer(4096);
    double tokens = 0.0;
    std::uint64_t last_us = NowMs() * 1000u;
    while (!stop_.load()) {
      const std::uint64_t now_us = NowMs() * 1000u;
      tokens += static_cast<double>(now_us - last_us) * static_cast<double>(rate_) / 1e6;
      last_us = now_us;
      if (tokens < 1.0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      const std::size_t want =
          static_cast<std::size_t>((std::min)(tokens, static_cast<double>(buffer.size())));
      const int got = ::recv(from, buffer.data(), static_cast<int>(want), 0);
      if (got < 0) {
        continue;  // 读超时：回到循环顶部检查 stop_（不是链路错误）
      }
      if (got == 0) {
        ::shutdown(to, SD_SEND);
        return;
      }
      tokens -= static_cast<double>(got);
      int offset = 0;
      while (offset < got && !stop_.load()) {
        const int written = ::send(to, buffer.data() + offset, got - offset, 0);
        if (written <= 0) {
          if (::WSAGetLastError() == WSAETIMEDOUT) {
            continue;  // 对方暂时不读：等下一轮，别把线程永远挂在这里
          }
          return;
        }
        offset += written;
      }
    }
  }

  SOCKET listener_{INVALID_SOCKET};
  SOCKET client_{INVALID_SOCKET};
  SOCKET host_{INVALID_SOCKET};
  std::mutex mutex_;
  std::uint16_t listen_port_{0};
  std::uint16_t target_port_{0};
  std::uint64_t rate_{24000};
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::vector<std::thread> workers_;
};

void RunLimitedLinkCase() {
  constexpr std::uint64_t kLimitedRateBytesPerSecond = 24000;  // 用户那条链路的实测速率
  constexpr std::uint64_t kLimitedLoadWindowMs = 20000;

  std::error_code error;
  const fs::path root =
      fs::temp_directory_path(error) / "nycdesk-ft-limited" /
      std::to_string(static_cast<unsigned long long>(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  const fs::path recv_dir = root / "recv";
  fs::create_directories(recv_dir, error);
  const std::string source = (root / "source.bin").u8string();
  WritePatternFile(source, kInterferenceFileBytes);

  CaptureScript script;
  ScriptedCapture capture(script);
  const std::uint16_t host_port = ReserveFreePort();
  CHECK(host_port != 0);
  if (host_port == 0) {
    fs::remove_all(root, error);
    return;
  }
  auto host = StartHost(&capture, host_port, 30, [&](nycdesk::session::HostConfig& config) {
    config.allow_file_transfer = true;
    config.file_recv_dir = recv_dir.u8string();
    // 24 KB/s 连一路 186 kbps 的视频都装不下（实测视频自己就吃掉整个链路），
    // 两者同时开就分不清"输入排在文件后面"还是"排在视频后面"。本用例只留文件。
    config.video = false;
  });
  ThrottledRelay relay;
  const bool relay_ok = relay.Start(host_port, kLimitedRateBytesPerSecond);
  CHECK(relay_ok);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  LoadRun run;
  run.load_window_ms = kLimitedLoadWindowMs;
  run.cancel_at_end = true;
  run.part_dir = recv_dir.u8string();
  const LoadMetrics metrics =
      relay_ok ? RunLoadedClient(relay.listen_port(), source, run) : LoadMetrics{};
  relay.Stop();
  StopHost(host);

  // 取消之后 .part 必须被删掉（这是"取消"与"进程被杀"的区别：前者清理，后者留半成品）。
  // 等待与量测在客户端窗口里做完（RunLoadedClient 的 cancel_drain_ms），这里只复核终态。
  const std::size_t leftover_parts = static_cast<std::size_t>(metrics.cancel_parts);
  fs::remove_all(root, error);

  CHECK(metrics.cancelled);
  CHECK(leftover_parts == 0);
  // 取消要**有界地**清干净：等不到就是失败，不是"没测到"（实测 24 KB/s 上要 8-11 s，
  // 因为取消消息排在内核/中继缓冲里那两三百 KB 之后）。
  CHECK(metrics.cancel_drain_ms <= 30000);
  // 判据（Captain 2026-12-01 定，甲口径 + 输入不丢）：输入的真实等待是**消费者回合周期**，
  // 不是队列自己的 enqueue->send 延迟 —— 注入方与消费者是同一拍时，后者恒为 1 us（假绿）。
  //   load 回合周期 P95 <= idle 回合周期 P95 + 一个最小区块的序列化时间，且不随传输量增长。
  // 为什么不是"劣化 <= 20%"：一块 kFileMinChunkBytes 编码后 ≈ payload*4/3 + 200 B，
  // 在 24 KB/s 上是 41 ms 量级，而 idle P95 只有 1 us —— 分母太小，任何"输入与文件共用
  // 一条 TCP 字节流"的设计都做不到 20%。这是判据错，不是实现妥协。
  const std::uint64_t chunk_wire_bytes =
      static_cast<std::uint64_t>(nycdesk::session::kFileMinChunkBytes) * 4u / 3u + 200u;
  const std::uint64_t rate = metrics.load_rate_bps != 0 ? metrics.load_rate_bps
                                                        : kLimitedRateBytesPerSecond;
  const std::uint64_t one_chunk_us = chunk_wire_bytes * 1000000u / rate;
  const std::uint64_t iter_budget_us = metrics.idle_iter_period_p95_us + one_chunk_us;
  CHECK(metrics.idle_inputs_enqueued > 50);
  CHECK(metrics.load_inputs_enqueued > 50);
  CHECK(metrics.load_iter_period_p95_us <= iter_budget_us);
  // "不随传输量增长"：后半窗口的 P95 不许比前半差出整整一个块的时间。
  CHECK(metrics.load_iter_period_second_p95_us <=
        metrics.load_iter_period_first_p95_us + one_chunk_us);
  // "输入不丢"：入队多少就该发出多少（Reliable 车道不设字节上限，丢了就是实现缺陷）。
  CHECK(metrics.load_inputs == metrics.load_inputs_enqueued);
  std::fprintf(stderr,
               "[limited-criterion] iter_period_p95_us idle=%llu load=%llu budget=%llu "
               "first=%llu second=%llu chunk_wire=%llu rate_bps=%llu inputs enq=%llu sent=%llu\n",
               static_cast<unsigned long long>(metrics.idle_iter_period_p95_us),
               static_cast<unsigned long long>(metrics.load_iter_period_p95_us),
               static_cast<unsigned long long>(iter_budget_us),
               static_cast<unsigned long long>(metrics.load_iter_period_first_p95_us),
               static_cast<unsigned long long>(metrics.load_iter_period_second_p95_us),
               static_cast<unsigned long long>(chunk_wire_bytes),
               static_cast<unsigned long long>(rate),
               static_cast<unsigned long long>(metrics.load_inputs_enqueued),
               static_cast<unsigned long long>(metrics.load_inputs));
  std::printf(
      "[limited] rate_bytes_per_s=%llu window_ms=%llu cancelled=%d parts_left=%llu "
      "input_p95_us idle=%llu load=%llu file_p95_us=%llu inputs idle=%llu load=%llu "
      "load_seconds=%llu inputs_enq id=%llu load=%llu iters=%llu "
      "phase_pump_us=%llu sender_us=%llu queue_us=%llu drain_us=%llu "
      "inflight_max=%llu rate_bps=%llu cancel_drain_ms=%llu iter_period_p95_us idle=%llu load=%llu\n",
      static_cast<unsigned long long>(kLimitedRateBytesPerSecond),
      static_cast<unsigned long long>(kLimitedLoadWindowMs), metrics.cancelled ? 1 : 0,
      static_cast<unsigned long long>(leftover_parts),
      static_cast<unsigned long long>(metrics.idle_input_p95_us),
      static_cast<unsigned long long>(metrics.load_input_p95_us),
      static_cast<unsigned long long>(metrics.load_file_p95_us),
      static_cast<unsigned long long>(metrics.idle_inputs),
      static_cast<unsigned long long>(metrics.load_inputs),
      static_cast<unsigned long long>(metrics.load_seconds),
      static_cast<unsigned long long>(metrics.idle_inputs_enqueued),
      static_cast<unsigned long long>(metrics.load_inputs_enqueued),
      static_cast<unsigned long long>(metrics.load_iters),
      static_cast<unsigned long long>(metrics.load_pump_us),
      static_cast<unsigned long long>(metrics.load_sender_us),
      static_cast<unsigned long long>(metrics.load_queue_us),
      static_cast<unsigned long long>(metrics.load_drain_us),
      static_cast<unsigned long long>(metrics.load_inflight_max_bytes),
      static_cast<unsigned long long>(metrics.load_rate_bps),
      static_cast<unsigned long long>(metrics.cancel_drain_ms),
      static_cast<unsigned long long>(metrics.idle_iter_period_p95_us),
      static_cast<unsigned long long>(metrics.load_iter_period_p95_us));
  std::fflush(stdout);
}

int main(int argc, char** argv) {
  WSADATA wsa{};
  if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::fprintf(stderr, "WSAStartup failed\n");
    return 1;
  }
  // --only=interference：让"传文件时的劣化"在 ctest 里是一条独立证据，
  // 而不是混在四个捕获恢复用例的输出里（默认跑前四条，与既有 ctest 的耗时一致）。
  bool only_interference = false;
  bool only_limited = false;
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--only=interference") == 0) {
      only_interference = true;
    }
    if (std::strcmp(argv[index], "--only=limited-link") == 0) {
      only_limited = true;
    }
  }
  if (only_interference) {
    RunFileInterferenceCase();
  } else if (only_limited) {
    RunLimitedLinkCase();
  } else {
    RunStickyCaptureCase();
    RunResizeCase();
    RunEncoderFaultCase();
    RunStaticHeartbeatCase();
  }
  ::WSACleanup();
  if (g_failures == 0) {
    std::printf("session_recovery: PASS\n");
    return 0;
  }
  std::fprintf(stderr, "session_recovery: %d assertions failed\n", g_failures);
  return 1;
}
