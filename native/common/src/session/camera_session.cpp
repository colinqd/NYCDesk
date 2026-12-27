// 摄像头会话状态机实现。

#include "nycdesk/session/camera_session.hpp"

#include <algorithm>
#include <utility>

#include "nycdesk/errors_gen.hpp"
#include "nycdesk/session/stream_backend.hpp"

namespace nycdesk {
namespace session {
namespace {

}  // namespace

CameraSession::CameraSession(CameraSessionConfig config) : config_(config) {}

Status CameraSession::ListDevices(std::vector<media::CameraDeviceInfo>* out) const {
  return ListGatedDevices(config_.allowed, config_.backend, out);
}

protocol::CameraState CameraSession::MakeState(protocol::CameraStreamState state,
                                               protocol::ErrorCode error,
                                               std::string message) const {
  protocol::CameraState out{};
  out.state = state;
  out.camera_id = active_camera_id_;
  out.width = width_;
  out.height = height_;
  out.fps = fps_;
  out.kbps = kbps_;
  // 只有失败态才带错误码：成功状态带一条 INTERNAL 会让客户端把它显示成失败。
  if (state == protocol::CameraStreamState::Error ||
      state == protocol::CameraStreamState::Denied) {
    out.error_code = std::string(protocol::ErrorCodeName(error));
  }
  out.message = std::move(message);
  return out;
}

void CameraSession::ResetToStopped() {
  state_ = protocol::CameraStreamState::Stopped;
  active_camera_id_.clear();
  last_error_ = protocol::ErrorCode::Internal;
  message_.clear();
}

Status CameraSession::ApplyFormat(const media::CameraDeviceInfo& device, std::uint16_t want_width,
                                 std::uint16_t want_height, std::uint16_t want_fps,
                                 bool reset_ceiling) {
  const media::CameraFormatInfo format =
      media::ClampCameraFormat(device, want_width, want_height);
  media::CameraRequest request{};
  request.camera_id = device.camera_id;
  request.width = format.width;
  request.height = format.height;
  request.fps = std::max<std::uint16_t>(1, std::min<std::uint16_t>(format.max_fps, want_fps));

  // 先停旧设备：摄像头是独占资源，同一进程里对同一台设备开两次在部分驱动上会直接失败。
  if (config_.backend->running()) {
    (void)config_.backend->Stop();
  }
  media::CameraFormatInfo actual{};
  media::CameraStartOutcome outcome = CameraStartOutcome::Failed;
  const Status started = config_.backend->Start(request, &actual, &outcome);
  if (!IsOk(started) || outcome != CameraStartOutcome::Started) {
    active_camera_id_ = device.camera_id;
    state_ = outcome == CameraStartOutcome::Denied ? protocol::CameraStreamState::Denied
                                                   : protocol::CameraStreamState::Error;
    if (outcome == CameraStartOutcome::NoDevice) {
      last_error_ = protocol::ErrorCode::CameraNoDevice;
    } else if (outcome == CameraStartOutcome::Busy) {
      last_error_ = protocol::ErrorCode::CameraBusy;
    } else if (outcome == CameraStartOutcome::Denied) {
      last_error_ = protocol::ErrorCode::CameraDenied;
    } else {
      last_error_ = protocol::ErrorCode::CaptureFailed;
    }
    return IsOk(started) ? Status::Internal : started;
  }
  active_camera_id_ = device.camera_id;
  width_ = actual.width != 0 ? actual.width : request.width;
  height_ = actual.height != 0 ? actual.height : request.height;
  if (reset_ceiling) {
    fps_ceiling_ = actual.max_fps != 0 ? actual.max_fps : request.fps;
  } else if (fps_ceiling_ < request.fps) {
    fps_ceiling_ = request.fps;
  }
  // 帧率取「请求值」与天花板中小的那个：降档重开设备时请求值就是当前的低帧率，
  // 不能再被拉回设备上限。
  fps_ = std::min<std::uint16_t>(request.fps, std::max<std::uint16_t>(1, fps_ceiling_));
  state_ = protocol::CameraStreamState::Streaming;
  last_error_ = protocol::ErrorCode::Internal;
  message_.clear();
  return Status::Ok;
}

protocol::CameraState CameraSession::Start(const protocol::CameraStart& request) {
  // 1) 同意：这是被控端的显式授权，与系统隐私开关、设备占用都不是一件事。
  if (!config_.allowed) {
    active_camera_id_ = request.camera_id;
    state_ = protocol::CameraStreamState::Denied;
    last_error_ = protocol::ErrorCode::CameraDenied;
    return MakeState(protocol::CameraStreamState::Denied, protocol::ErrorCode::CameraDenied,
                     "camera is not allowed on this host (start with --allow-camera)");
  }
  if (config_.backend == nullptr) {
    active_camera_id_ = request.camera_id;
    state_ = protocol::CameraStreamState::Error;
    return MakeState(protocol::CameraStreamState::Error, protocol::ErrorCode::CameraNoDevice,
                     "this platform build has no camera backend");
  }

  // 2) 已在推流：同一台设备就是幂等回当前状态；另一台则先停旧的（不隐式并存两路）。
  if (streaming()) {
    if (request.camera_id.empty() || request.camera_id == active_camera_id_) {
      return MakeState(protocol::CameraStreamState::Streaming, protocol::ErrorCode::Internal, "");
    }
    (void)config_.backend->Stop();
    state_ = protocol::CameraStreamState::Stopped;
  }

  // 3) 设备解析。空 id = 第一台；显式 id 必须存在 —— 猜一台别的设备比报错更坏
  //    （用户会看到别人的摄像头画面，而且没有任何提示）。
  std::vector<media::CameraDeviceInfo> devices;
  const Status listed = config_.backend->Enumerate(&devices);
  if (!IsOk(listed)) {
    state_ = protocol::CameraStreamState::Error;
    active_camera_id_ = request.camera_id;
    return MakeState(protocol::CameraStreamState::Error, protocol::ErrorCode::CaptureFailed,
                     "camera enumeration failed");
  }
  if (devices.empty()) {
    state_ = protocol::CameraStreamState::Error;
    active_camera_id_ = request.camera_id;
    return MakeState(protocol::CameraStreamState::Error, protocol::ErrorCode::CameraNoDevice,
                     "no camera device on this host");
  }
  const media::CameraDeviceInfo* device = &devices.front();
  if (!request.camera_id.empty()) {
    const auto match = std::find_if(devices.begin(), devices.end(),
                                    [&request](const media::CameraDeviceInfo& item) {
                                      return item.camera_id == request.camera_id;
                                    });
    if (match == devices.end()) {
      state_ = protocol::CameraStreamState::Error;
      active_camera_id_ = request.camera_id;
      return MakeState(protocol::CameraStreamState::Error, protocol::ErrorCode::CameraNoDevice,
                       "requested camera_id is not present");
    }
    device = &*match;
  }

  // 4) 请求值夹取：0 = 缺省；分辨率按设备格式表，帧率按格式上限，码率按策略上限。
  const std::uint16_t want_width =
      request.width == 0 ? kCameraDefaultWidth : std::min<std::uint16_t>(request.width, 1920);
  const std::uint16_t want_height =
      request.height == 0 ? kCameraDefaultHeight : std::min<std::uint16_t>(request.height, 1080);
  const std::uint16_t want_fps =
      request.fps == 0 ? kCameraDefaultFps : std::min<std::uint16_t>(request.fps, 30);
  kbps_ = request.kbps == 0 ? kCameraDefaultKbps : std::min<std::uint32_t>(request.kbps, kCameraMaxKbps);

  state_ = protocol::CameraStreamState::Starting;
  active_camera_id_ = device->camera_id;
  // ApplyFormat 内部会 Stop 旧流再 Start；它在失败时已经写好 state_/last_error_。
  const Status applied = ApplyFormat(*device, want_width, want_height, want_fps, true);
  if (!IsOk(applied)) {
    return MakeState(state_, last_error_,
                     state_ == protocol::CameraStreamState::Denied
                         ? "camera access is blocked on this host"
                         : "camera start failed");
  }
  return MakeState(protocol::CameraStreamState::Streaming, protocol::ErrorCode::Internal, "");
}

protocol::CameraState CameraSession::Stop(const std::string& reason) {
  // 幂等：没在推流也回 stopped（调用方据此确认设备已释放）。
  StopIfRunning(config_.backend);
  const std::string stopped_id = active_camera_id_;
  state_ = protocol::CameraStreamState::Stopped;
  protocol::CameraState out{};
  out.state = protocol::CameraStreamState::Stopped;
  out.camera_id = stopped_id;
  out.message = reason;
  active_camera_id_.clear();
  last_error_ = protocol::ErrorCode::Internal;
  return out;
}

Status CameraSession::Acquire(media::FrameBuffer* frame) {
  if (frame == nullptr) {
    return Status::InvalidArgument;
  }
  if (!streaming() || config_.backend == nullptr) {
    return Status::NotFound;
  }
  return config_.backend->Acquire(frame);
}

void CameraSession::Release(media::FrameBuffer* frame) {
  if (config_.backend != nullptr && frame != nullptr) {
    config_.backend->Release(frame);
  }
}

bool CameraSession::HardwareOcclusion(bool* occluded) const {
  if (occluded != nullptr) {
    *occluded = false;
  }
  if (!streaming() || config_.backend == nullptr) {
    return false;
  }
  return config_.backend->HardwareOcclusion(occluded);
}

CameraAdjustment CameraSession::NoteCongestion() {
  if (!streaming()) {
    return CameraAdjustment::None;
  }
  // 第一档：帧率减半（下限 kCameraMinFps）。帧率是最便宜的降法 —— 编码器不用重建，
  // 客户端解码器也不用重建参考链。
  if (fps_ > kCameraMinFps) {
    fps_ = std::max<std::uint16_t>(kCameraMinFps, static_cast<std::uint16_t>(fps_ / 2));
    return CameraAdjustment::FpsChanged;
  }
  // 第二档：分辨率减半（一次，下限 320x240）。需要重开设备与重建编码器，所以只走一次。
  if (width_ > kCameraFloorWidth && height_ > kCameraFloorHeight) {
    const std::uint16_t next_width =
        std::max<std::uint16_t>(kCameraFloorWidth, static_cast<std::uint16_t>(width_ / 2));
    const std::uint16_t next_height =
        std::max<std::uint16_t>(kCameraFloorHeight, static_cast<std::uint16_t>(height_ / 2));
    std::vector<media::CameraDeviceInfo> devices;
    if (IsOk(config_.backend->Enumerate(&devices))) {
      const auto match = std::find_if(devices.begin(), devices.end(),
                                      [this](const media::CameraDeviceInfo& item) {
                                        return item.camera_id == active_camera_id_;
                                      });
      if (match != devices.end() &&
          IsOk(ApplyFormat(*match, next_width, next_height, fps_, false))) {
        return CameraAdjustment::ResolutionChanged;
      }
    }
  }
  return CameraAdjustment::None;
}

CameraAdjustment CameraSession::NoteRecovered() {
  if (!streaming() || fps_ >= fps_ceiling_) {
    return CameraAdjustment::None;
  }
  // 恢复走加法而不是直接回到上限：一次拥塞窗口只该换来一档恢复，否则会立刻再次拥塞，
  // 用户看到的是帧率在两档之间反复跳。
  const std::uint16_t next = static_cast<std::uint16_t>(fps_ + fps_ / 2 + 1);
  fps_ = std::min<std::uint16_t>(fps_ceiling_, next);
  return CameraAdjustment::FpsChanged;
}

void CameraSession::Shutdown() {
  if (config_.backend != nullptr && config_.backend->running()) {
    (void)config_.backend->Stop();
  }
  ResetToStopped();
}

}  // namespace session
}  // namespace nycdesk
