// 宿主侧锁屏画面通道：命名管道请求服务起共享 → 打开共享段/事件 → 交给媒体与输入管线。
//
// 为什么捕获/输入是两个轻量适配器而不是另造一条媒体管线：宿主已有的会话循环、编码器、
// 缩放与输入策略全都在 `CaptureBackend` / `InputBackend` 后面。把锁屏帧伪装成「另一个
// 采集后端」、把锁屏输入伪装成「另一个输入后端」，会话层就只需要在锁状态变化时换指针。

#include "nycdesk/unlock/lock_screen.hpp"

#include "win_detail.hpp"

#include "nycdesk/common/zeroize.hpp"
#include "nycdesk/media/scancode.hpp"
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/lock_share.hpp"
#include "nycdesk/unlock/lock_stop_event_win.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {
namespace {

constexpr DWORD kAcquireWaitMs = 30;
// 助手心跳多久没跳才算「真的没了」。助手每拍（≤ kFrameIntervalMs）写一次，
// 1.5s 覆盖「切桌面 + 首帧 BitBlt」那一段忙期，又不会让真死掉的助手拖住宿主。
constexpr std::uint64_t kHelperAliveWindowMs = 1500;
// 共享刚起来时助手还没写第一拍心跳的宽限期（见 Acquire 里的理由）。
constexpr std::uint64_t kHelperStartGraceMs = 5000;
constexpr DWORD kStartTimeoutMs = 15000;

class LockScreenCapture final : public media::CaptureBackend {
 public:
  LockScreenCapture(HANDLE mapping, LockShareHeader* header, std::uint8_t* base, HANDLE frame_event,
                    const LockShareLayout& layout, const session::LockScreenTarget& target)
      : mapping_(mapping),
        header_(header),
        base_(base),
        frame_event_(frame_event),
        layout_(layout),
        target_(target),
        created_ms_(::GetTickCount64()) {}

  CaptureLevel level() const override { return CaptureLevel::LockScreen; }

  Status Init(const media::CaptureRequest& /*request*/) override {
    if (header_ == nullptr || header_->magic != kLockShareMagic ||
        header_->version != kLockShareVersion || header_->header_bytes != sizeof(LockShareHeader)) {
      return Status::InvalidArgument;
    }
    if (header_->width == 0 || header_->height == 0 || header_->stride != header_->width * 4u) {
      return Status::InvalidArgument;
    }
    last_seq_ = 0;
    buffer_.clear();
    return Status::Ok;
  }

  // 哪一条分支交出的 IoError。宿主只会打 `share=lost reason=IoError`，而这条通道有四个
  // 完全不同的 IoError 出口（事件等待失败 / 助手已退出 / 几何非法 / 字节数越界），
  // 2026-12-21 现场因此只能靠猜。只在**进入**故障时打一行，不逐帧刷屏。
  void ReportFault(const char* branch, DWORD value) {
    if (fault_reported_) {
      return;
    }
    fault_reported_ = true;
    const unsigned long capture_alive =
        static_cast<unsigned long>(header_ != nullptr ? header_->capture_alive : 0UL);
    const unsigned long long seq =
        static_cast<unsigned long long>(header_ != nullptr ? header_->frame_seq : 0ULL);
    const unsigned long index =
        static_cast<unsigned long>(header_ != nullptr ? header_->latest_index : 0UL);
    const unsigned long width = static_cast<unsigned long>(header_ != nullptr ? header_->width : 0u);
    const unsigned long height =
        static_cast<unsigned long>(header_ != nullptr ? header_->height : 0u);
    const unsigned long stride =
        static_cast<unsigned long>(header_ != nullptr ? header_->stride : 0UL);
    const unsigned long long frame_bytes = static_cast<unsigned long long>(layout_.frame_bytes);
    std::fprintf(stderr,
                 "lock_share acquire_fault branch=%s value=%lu capture_alive=%lu seq=%llu "
                 "index=%lu size=%lux%lu stride=%lu frame_bytes=%llu\n",
                 branch, static_cast<unsigned long>(value), capture_alive, seq, index, width,
                 height, stride, frame_bytes);
  }

  Status Acquire(media::FrameBuffer* out) override {
    if (out == nullptr || header_ == nullptr || frame_event_ == nullptr) {
      return Status::InvalidArgument;
    }
    header_->heartbeat_ms = ::GetTickCount64();
    const DWORD waited = ::WaitForSingleObject(frame_event_, kAcquireWaitMs);
    if (waited == WAIT_TIMEOUT) {
      return Status::Timeout;
    }
    if (waited != WAIT_OBJECT_0) {
      ReportFault("wait_failed", waited);
      return Status::IoError;
    }
    if (header_->capture_alive == 0) {
      // 判「助手没了」之前先核实它是否还在跳：锁屏切换窗口期助手正忙于切桌面 + BitBlt，
      // 这一拍没等到不等于它死了。只凭一次 capture_alive==0 就收掉整条共享，会把
      // 「这一拍没等到」升级成「共享断了」（2026-12-21 两轮现场的鸡生蛋）。
      const std::uint64_t now = ::GetTickCount64();
      const std::uint64_t heartbeat = header_->helper_heartbeat_ms;
      // 心跳从没写过（0）有两种含义：老助手不写心跳，或者**新助手还没跑到第一拍**。
      // 后者在共享刚起来时是常态 —— 2026-12-22 12:09 现场 `share=on` 6 秒内起了两次、
      // `capture` 标签还停在 wgc，就是「刚起就被判死、收掉、再起」的抖动。
      // 所以给一个宽限期：共享起来不到窗口时间，心跳为 0 一律当「还没开始」。
      if (heartbeat == 0 && now >= created_ms_ && now - created_ms_ <= kHelperStartGraceMs) {
        return Status::Timeout;
      }
      const std::uint64_t age = (heartbeat != 0 && now >= heartbeat) ? now - heartbeat : 0;
      if (DecideHelperLiveness(header_->capture_alive, age, kHelperAliveWindowMs) ==
          HelperLiveness::kAlive) {
        return Status::Timeout;  // 助手还活着，这一拍只是没等到帧
      }
      ReportFault("helper_gone", static_cast<DWORD>(age));
      return Status::IoError;
    }
    const std::uint64_t seq = header_->frame_seq;
    ::MemoryBarrier();
    if (seq == 0 || seq == last_seq_) {
      return Status::Timeout;
    }
    const std::uint32_t index = header_->latest_index;
    const std::uint32_t width = header_->width;
    const std::uint32_t height = header_->height;
    const std::uint32_t stride = header_->stride;
    if (index >= kLockFrameBuffers || width == 0 || height == 0 || stride != width * 4u ||
        width > layout_.frame_bytes / 4u / std::max<std::uint32_t>(height, 1u)) {
      ReportFault("bad_geometry", index);
      return Status::IoError;
    }
    const std::size_t bytes = static_cast<std::size_t>(stride) * height;
    if (bytes == 0 || bytes > layout_.frame_bytes) {
      ReportFault("bad_bytes", static_cast<DWORD>(bytes));
      return Status::IoError;
    }
    if (buffer_.size() != bytes) {
      buffer_.assign(bytes, 0);
    }
    std::memcpy(buffer_.data(), base_ + layout_.frames_offset + layout_.frame_bytes * index, bytes);
    ::MemoryBarrier();
    if (header_->frame_seq != seq || header_->latest_index != index) {
      // 拷贝期间助手又写了一帧（四缓冲 + 15fps 下几乎不可能）：丢掉这一帧，下一拍照常取。
      return Status::Timeout;
    }
    last_seq_ = seq;
    out->data = buffer_.data();
    out->capacity = buffer_.size();
    out->size = bytes;
    out->width = static_cast<std::uint16_t>(width);
    out->height = static_cast<std::uint16_t>(height);
    out->stride = stride;
    out->format = PixelFmt::BGRA8;
    out->display_id = 0;
    out->timestamp_us = ::GetTickCount64() * 1000ull;
    out->cursor_baked = false;
    return Status::Ok;
  }

  void Release(media::FrameBuffer* /*frame*/) override {}

  std::vector<DisplayInfo> EnumerateDisplays() const override {
    DisplayInfo display;
    display.id = 0;
    display.name = "lock screen";
    display.x = target_.x;
    display.y = target_.y;
    display.width = target_.width;
    display.height = target_.height;
    display.primary = true;
    return {display};
  }

  void Shutdown() override {}

  bool cursor_baked() const override { return false; }

 private:
  HANDLE mapping_{nullptr};
  LockShareHeader* header_{nullptr};
  std::uint8_t* base_{nullptr};
  HANDLE frame_event_{nullptr};
  LockShareLayout layout_{};
  session::LockScreenTarget target_{};
  std::vector<std::uint8_t> buffer_;
  bool fault_reported_{false};
  std::uint64_t last_seq_{0};
  std::uint64_t created_ms_{0};
};

class LockScreenInput final : public media::InputBackend {
 public:
  LockScreenInput(LockShareHeader* header, LockInputRecord* ring, HANDLE input_event)
      : header_(header), ring_(ring), input_event_(input_event) {}

  Status MouseAbsolute(NormPoint point, std::uint32_t /*display_id*/) override {
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::MouseAbsolute);
    record.x_norm = Normalise(point.u);
    record.y_norm = Normalise(point.v);
    return Append(record);
  }

  Status MouseRelative(RelDelta delta) override {
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::MouseRelative);
    record.dx = static_cast<std::int16_t>(std::clamp<std::int32_t>(delta.dx, -32768, 32767));
    record.dy = static_cast<std::int16_t>(std::clamp<std::int32_t>(delta.dy, -32768, 32767));
    return Append(record);
  }

  Status MouseButton(protocol::MouseButton button, bool down) override {
    std::uint8_t mapped = 0;
    switch (button) {
      case protocol::MouseButton::Left:
        mapped = 0;
        break;
      case protocol::MouseButton::Right:
        mapped = 1;
        break;
      case protocol::MouseButton::Middle:
        mapped = 2;
        break;
      case protocol::MouseButton::X1:
        mapped = 3;
        break;
      case protocol::MouseButton::X2:
        mapped = 4;
        break;
      default:
        return Status::InvalidArgument;
    }
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::MouseButton);
    record.button = mapped;
    record.flags = down ? kLockInputDown : 0;
    return Append(record);
  }

  Status MouseWheel(std::int16_t delta) override {
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::MouseWheel);
    record.wheel = delta;
    return Append(record);
  }

  Status MouseWheelX(std::int16_t delta) override {
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::MouseWheel);
    record.wheel = delta;
    record.flags = kLockInputHorizontal;
    return Append(record);
  }

  Status Key(ScanCode code, bool down, Modifiers modifiers) override {
    if (!IsValidScanCode(code)) {
      return Status::InvalidArgument;
    }
    LockInputRecord record;
    record.kind = static_cast<std::uint8_t>(LockInputKind::Key);
    record.scan_code = static_cast<std::uint16_t>(ScanCodeByte(code));
    record.flags = static_cast<std::uint8_t>((down ? kLockInputDown : 0) |
                                             (IsExtendedScanCode(code) ? kLockInputExtended : 0));
    if (modifiers.ctrl) record.mods |= 0x0001;
    if (modifiers.alt) record.mods |= 0x0002;
    if (modifiers.shift) record.mods |= 0x0004;
    if (modifiers.meta) record.mods |= 0x0008;
    return Append(record);
  }

  bool KeyProducesCharacter(ScanCode /*code*/, Modifiers /*modifiers*/) override { return false; }

  Status ReleaseAll() override { return Status::Ok; }

  Status Text(std::string_view utf8) override {
    if (utf8.empty()) {
      return Status::Ok;
    }
    std::vector<wchar_t> wide;
    if (!detail::Utf8ToWide(utf8, &wide)) {
      return Status::InvalidArgument;
    }
    // 一条输入记录的 text 只有 kLockTextUnits 个 UTF-16 码元；更长的文本必须拆成多条，
    // 截断会让用户少打几个字符（锁屏口令里少一个字符就是一次失败尝试）。
    Status status = Status::Ok;
    for (std::size_t offset = 0; offset < wide.size(); offset += kLockTextUnits) {
      const std::size_t copied = std::min<std::size_t>(kLockTextUnits, wide.size() - offset);
      LockInputRecord record;
      record.kind = static_cast<std::uint8_t>(LockInputKind::Text);
      record.text_len = static_cast<std::uint16_t>(copied);
      for (std::size_t index = 0; index < copied; ++index) {
        record.text[index] = static_cast<std::uint16_t>(wide[offset + index]);
      }
      status = Append(record);
      if (!IsOk(status)) {
        break;
      }
    }
    SecureZero(wide.data(), wide.size() * sizeof(wchar_t));
    return status;
  }

 private:
  static std::int32_t Normalise(float value) {
    const float clamped = Clamp01(value);
    return static_cast<std::int32_t>(clamped * 10000.0f + 0.5f);
  }

  Status Append(const LockInputRecord& record) {
    if (header_ == nullptr || ring_ == nullptr || header_->input_capacity == 0) {
      return Status::NotSupported;
    }
    const std::uint32_t head = header_->input_head;
    const std::uint32_t tail = header_->input_tail;
    if (head - tail >= header_->input_capacity) {
      return Status::Busy;
    }
    ring_[head % header_->input_capacity] = record;
    ::MemoryBarrier();
    header_->input_head = head + 1;
    ::SetEvent(input_event_);
    return Status::Ok;
  }

  LockShareHeader* header_{nullptr};
  LockInputRecord* ring_{nullptr};
  HANDLE input_event_{nullptr};
};


class ChannelImpl final : public session::LockScreenChannel {
 public:
  ~ChannelImpl() override { Stop(); }

  Status Start(const session::LockScreenTarget& target, session::LockShareStart* result) override {
    session::LockShareStart local;
    session::LockShareStart* out = result != nullptr ? result : &local;
    *out = session::LockShareStart{};
    failure_ = session::LockShareFailure::None;
    const Status status = StartImpl(target);
    out->status = status;
    out->failure = IsOk(status) ? session::LockShareFailure::None : failure_;
    if (!IsOk(status)) {
      out->detail = last_error_;
      std::fprintf(stderr, "lock_screen start failed status=%s failure=%s detail=%s\n",
                   StatusName(status), session::LockShareFailureName(out->failure),
                   last_error_.empty() ? "-" : last_error_.c_str());
    }
    return status;
  }

  Status StartImpl(const session::LockScreenTarget& target) {
    last_error_.clear();
    if (active_) {
      Stop();
    }
    if (target.width == 0 || target.height == 0) {
      return Fail(Status::InvalidArgument, session::LockShareFailure::Local,
                  "共享目标矩形为空（显示器没有报出尺寸）");
    }
    const int session_id = UnlockTargetSession();
    if (session_id < 0) {
      return Fail(Status::NotSupported, session::LockShareFailure::Local,
                  "当前没有可共享的交互会话（无人登录）");
    }
    std::string detail;
    if (LoadOrCreateSessionKey(session_id, &key_, &detail) != Status::Ok) {
      return Fail(Status::NotSupported, session::LockShareFailure::Local, detail);
    }
    LockScreenStart request;
    request.x = target.x;
    request.y = target.y;
    request.width = target.width;
    request.height = target.height;
    request.max_fps = 15;
    std::unique_ptr<PipeTransport> transport = CreateNamedPipeTransport(session_id);
    UnlockClient client(transport.get(), key_);
    // 先问能力再发请求：旧服务（2026-12-05 那份）不认识 StartLockScreen，会直接断链，
    // 现场只能看到黑屏 + 一句 IoError。
    //
    // 三种失败必须说三句话（服务没装/没起、服务忙、能力位真缺）；判据在
    // ClassifyLockShareCaps 里，用纯逻辑单测钉住 —— 这段只在真锁屏时才走，
    // 不抽出来就只能靠真机才能发现它写错。
    std::uint32_t caps = 0;
    const ClientResult caps_result = client.Caps(&caps, 3000);
    const Status caps_status = ClassifyLockShareCaps(caps_result, caps, &failure_, &last_error_);
    if (!IsOk(caps_status)) {
      return caps_status;
    }
    const ClientResult result = client.StartLockScreen(request, kStartTimeoutMs);
    if (result.outcome != ClientOutcome::Ok) {
      // 服务回了 ack 但拒绝了 StartLockScreen：把 ack 的类别原样带出去
      // （Busy = 它正在处理别的；UnsupportedDesktop = 这套组件不该接这条请求）。
      session::LockShareFailure kind = session::LockShareFailure::Local;
      if (result.outcome == ClientOutcome::ServiceUnavailable) {
        kind = session::LockShareFailure::ServiceUnavailable;
      } else if (result.ack == AckStatus::Busy) {
        kind = session::LockShareFailure::ServiceBusy;
      } else if (result.ack == AckStatus::UnsupportedDesktop) {
        kind = session::LockShareFailure::ServiceTooOld;
      }
      return Fail(result.outcome == ClientOutcome::ServiceUnavailable ? Status::NotSupported
                                                                     : Status::IoError,
                  kind, result.detail);
    }
    const std::string token = result.detail;
    if (!IsValidLockShareToken(token)) {
      return Fail(Status::IoError, session::LockShareFailure::Local, "服务返回的共享令牌非法");
    }
    const std::wstring mem_name = Widen(LockShareObjectName(token, "mem"));
    const std::wstring frame_name = Widen(LockShareObjectName(token, "frame"));
    const std::wstring input_name = Widen(LockShareObjectName(token, "input"));
    const std::wstring stop_name = Widen(LockShareObjectName(token, "stop"));
    mapping_ = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mem_name.c_str());
    frame_event_ = ::OpenEventW(EVENT_ALL_ACCESS, FALSE, frame_name.c_str());
    input_event_ = ::OpenEventW(EVENT_ALL_ACCESS, FALSE, input_name.c_str());
    stop_event_ = ::OpenEventW(EVENT_ALL_ACCESS, FALSE, stop_name.c_str());
    if (mapping_ == nullptr || frame_event_ == nullptr || input_event_ == nullptr ||
        stop_event_ == nullptr) {
      CloseHostSide();
      return Fail(Status::IoError, session::LockShareFailure::Local, "打开锁屏共享对象失败");
    }
    // 宿主侧也清一次：stop 是手动复位的命名事件，上一轮 Stop 置位之后会永远保持置位，
    // 助手第一拍就会看到它并退出（2026-12-21 的根因，见 lock_stop_event_win.hpp）。
    (void)ResetLockShareStopEvent(stop_event_);
    LockShareLayout layout{};
    const std::uint32_t max_width = std::min<std::uint32_t>(request.width, kLockCaptureMaxWidth);
    const std::uint32_t max_height = std::min<std::uint32_t>(request.height, kLockCaptureMaxHeight);
    if (!IsOk(ComputeLockShareLayout(max_width, max_height, &layout))) {
      CloseHostSide();
      return Fail(Status::InvalidArgument, session::LockShareFailure::Local, "锁屏共享段尺寸非法");
    }
    view_ = ::MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, layout.total_bytes);
    if (view_ == nullptr) {
      CloseHostSide();
      return Fail(Status::IoError, session::LockShareFailure::Local, "映射锁屏共享段失败");
    }
    auto* header = static_cast<LockShareHeader*>(view_);
    if (header->magic != kLockShareMagic || header->version != kLockShareVersion ||
        header->header_bytes != sizeof(LockShareHeader) || header->width == 0 ||
        header->height == 0) {
      CloseHostSide();
      return Fail(Status::IoError, session::LockShareFailure::Local, "锁屏共享段头非法");
    }
    session_id_ = session_id;
    token_ = token;
    layout_ = layout;
    target_ = target;
    header->heartbeat_ms = ::GetTickCount64();
    capture_.reset(new LockScreenCapture(
        mapping_, header, static_cast<std::uint8_t*>(view_), frame_event_, layout_, target_));
    input_.reset(new LockScreenInput(
        header, reinterpret_cast<LockInputRecord*>(static_cast<std::uint8_t*>(view_) +
                                                   layout_.ring_offset),
        input_event_));
    active_ = true;
    started_ms_ = ::GetTickCount64();
    return Status::Ok;
  }

  void Stop() override {
    if (!active_) {
      CloseHostSide();
      return;
    }
    if (view_ != nullptr) {
      auto* header = static_cast<LockShareHeader*>(view_);
      header->host_alive = 0;
      ::MemoryBarrier();
    }
    if (stop_event_ != nullptr) {
      ::SetEvent(stop_event_);
    }
    capture_.reset();
    input_.reset();
    CloseHostSide();
    active_ = false;
    if (!token_.empty()) {
      std::string detail;
      std::unique_ptr<PipeTransport> transport = CreateNamedPipeTransport(session_id_);
      UnlockClient client(transport.get(), key_);
      (void)client.StopLockScreen(2000);
      token_.clear();
    }
  }

  bool active() const override { return active_; }
  media::CaptureBackend* capture() override { return capture_.get(); }
  media::InputBackend* input() override { return input_.get(); }
  // 助手心跳超过窗口没更新 = 那个进程已经没了。`active_` 只说明我们这边认为在共享，
  // 助手死掉之后它仍然是 true，而 `Acquire` 会一直返回 Timeout（静止画面与死通道
  // 在接口上长得一样）—— 2026-12-22 `share=on` 但 `frame_id` 卡死就是这个形态。
  bool HelperAlive() override {
    if (view_ == nullptr) {
      return false;
    }
    const auto* header = static_cast<const LockShareHeader*>(view_);
    const std::uint64_t now = ::GetTickCount64();
    const std::uint64_t share_age = now >= started_ms_ ? now - started_ms_ : 0;
    return HelperHeartbeatAlive(header->helper_heartbeat_ms, now, share_age,
                                kHelperStartGraceMs, kHelperAliveWindowMs);
  }

  const std::string& last_error() const { return last_error_; }

 private:
  // 失败一律从这里出去：分类与给人看的那一句必须一起写，漏一处就是主控端收到一条
  // 「失败但不知道为什么」。
  Status Fail(Status status, session::LockShareFailure failure, std::string detail) {
    last_error_ = std::move(detail);
    failure_ = failure;
    return status;
  }

  void CloseHostSide() {
    capture_.reset();
    input_.reset();
    if (view_ != nullptr) {
      ::UnmapViewOfFile(view_);
      view_ = nullptr;
    }
    if (stop_event_ != nullptr) {
      ::CloseHandle(stop_event_);
      stop_event_ = nullptr;
    }
    if (input_event_ != nullptr) {
      ::CloseHandle(input_event_);
      input_event_ = nullptr;
    }
    if (frame_event_ != nullptr) {
      ::CloseHandle(frame_event_);
      frame_event_ = nullptr;
    }
    if (mapping_ != nullptr) {
      ::CloseHandle(mapping_);
      mapping_ = nullptr;
    }
    active_ = false;
  }

  HmacKey key_{};
  int session_id_{-1};
  std::string token_;
  HANDLE mapping_{nullptr};
  void* view_{nullptr};
  HANDLE frame_event_{nullptr};
  HANDLE input_event_{nullptr};
  HANDLE stop_event_{nullptr};
  LockShareLayout layout_{};
  session::LockScreenTarget target_{};
  std::unique_ptr<LockScreenCapture> capture_;
  std::unique_ptr<LockScreenInput> input_;
  std::string last_error_;
  session::LockShareFailure failure_{session::LockShareFailure::None};
  bool active_{false};
  // 共享起来的时刻（`active_ = true` 那一拍）。`HelperAlive` 的宽限期要用它：
  // 共享段是复用的，刚起来时 header 里可能还留着**上一个助手**的心跳。
  std::uint64_t started_ms_{0};
};

}  // namespace

session::LockScreenChannel* LockScreenChannelInstance() {
  static ChannelImpl* instance = new ChannelImpl();
  return instance;
}

}  // namespace unlock
}  // namespace nycdesk
