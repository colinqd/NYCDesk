// 摄像头会话状态机（schema_rev 21）：同意判定 + 设备表 + 起停 + 带宽从属策略。
//
// 为什么单独一层，而不是把逻辑写进 host_runner：
//   * 同意判定（默认拒绝）与状态迁移是**可离线验证的纯逻辑**，放进那个 1800 行的会话
//     循环里就只能靠端到端猜；
//   * 平台层（win_media）只做 OS 调用，协议错误码与状态名不该出现在那里；
//   * 带宽从属（桌面优先、摄像头先降）需要一组可被单测钉住的常量与迁移规则。
//
// 状态机（合法迁移只有这些，其余一律回到当前状态并如实回报）：
//   Stopped --start(允许)--> Starting --> Streaming
//   Stopped --start(未授权)--> Denied      （终态：重试同一请求不会成功）
//   Stopped --start(无设备)--> Error{no_device}
//   Stopped --start(被占用)--> Error{busy}
//   Streaming --stop--> Stopped           （设备句柄立即释放）
//   Streaming --start(另一台)--> Starting --> Streaming （旧设备先 Stop）

#ifndef NYCDESK_SESSION_CAMERA_SESSION_HPP_
#define NYCDESK_SESSION_CAMERA_SESSION_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/media/camera.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 媒体层的设备/格式类型在本层高频出现；用 using 而不是到处写 media::，与 peer_session
// 引入 protocol 类型的做法一致（不给本层再造一套平行的类型名）。
using media::CameraBackend;
using media::CameraDeviceInfo;
using media::CameraFormatInfo;
using media::CameraRequest;
using media::CameraStartOutcome;

// ---- 带宽从属常量（落成代码里的优先级，不只是注释）----
//
// 摄像头与桌面共用一条 TCP 通道。桌面流是用户操作的对象，摄像头是辅助画面，
// 所以任何时刻都按这个顺序取舍：
//   1. 桌面这一拍有帧要发 → 摄像头这一拍**不取帧**（不是「先发桌面再发摄像头」：
//      通道没有优先级队列，两帧同时压进去就是桌面跟着排队）；
//   2. 摄像头发送遇到 Busy/背压 → 丢这一帧，并降摄像头帧率（kCameraMinFps 为下限）；
//   3. 帧率已到下限仍拥塞 → 降一档分辨率（一次，最小 kCameraFloorWidth）；
//   4. 桌面流自身**不做任何改变**（它的自适应由 video_feedback 那条既有链路负责，
//      摄像头不得触碰桌面编码器的码率/帧率）。
// 这些数字是策略，不是设备能力：设备能力由 GetDeviceFormats 夹取。
inline constexpr std::uint16_t kCameraMinFps = 5;
inline constexpr std::uint16_t kCameraDefaultWidth = 640;
inline constexpr std::uint16_t kCameraDefaultHeight = 480;
inline constexpr std::uint16_t kCameraDefaultFps = 15;
inline constexpr std::uint32_t kCameraDefaultKbps = 800;
// 码率上限：摄像头是辅助流，任何客户端请求都不该拿到比桌面默认更高的一半以上。
// 4 Mbps 对 640x480@15 已有 20 倍余量，够用且能拦住把通道打满的错误请求。
inline constexpr std::uint32_t kCameraMaxKbps = 4000;
inline constexpr std::uint16_t kCameraFloorWidth = 320;
inline constexpr std::uint16_t kCameraFloorHeight = 240;

struct CameraSessionConfig {
  // 被控端是否已显式授权（--allow-camera）。false = 一切请求回 denied，且不枚举设备。
  bool allowed{false};
  // 平台后端（可空）。空 = 本平台没有摄像头实现（例如 Linux 当前的构建）。
  media::CameraBackend* backend{nullptr};
};

// 降档动作：调用方据此知道要不要重建编码器/重新起流。
enum class CameraAdjustment : std::uint8_t {
  None = 0,
  FpsChanged = 1,
  ResolutionChanged = 2,
};

class CameraSession {
 public:
  explicit CameraSession(CameraSessionConfig config);

  CameraSession(const CameraSession&) = delete;
  CameraSession& operator=(const CameraSession&) = delete;

  bool allowed() const noexcept { return config_.allowed; }
  bool streaming() const noexcept { return state_ == protocol::CameraStreamState::Streaming; }
  protocol::CameraStreamState state() const noexcept { return state_; }
  const std::string& active_camera_id() const noexcept { return active_camera_id_; }

  // 设备表。未授权时**不碰后端**并返回空表（设备表本身就是隐私：谁家有几台摄像头）。
  Status ListDevices(std::vector<media::CameraDeviceInfo>* out) const;

  // camera_start 的处理结果（含拒绝与错误），调用方原样发 camera_state。
  protocol::CameraState Start(const protocol::CameraStart& request);
  // camera_stop：设备立即释放（独占资源不能留在后台）。
  protocol::CameraState Stop(const std::string& reason);

  // 取帧：没在推流返回 NotFound（不是错误）。返回的帧必须用 Release 归还。
  Status Acquire(media::FrameBuffer* frame);
  void Release(media::FrameBuffer* frame);

  // 桌面这一拍有没有帧要发；true 时调用方**不得**取摄像头帧（优先级规则的落点）。
  bool DesktopHasPriorityThisTick(bool desktop_frame_pending) const noexcept {
    return desktop_frame_pending;
  }

  // 发送侧报告背压：按「帧率 → 分辨率」顺序降一档。返回这一档动了什么。
  // 分辨率降档会先停掉旧设备再按新高度重开（同一台设备），并返回 ResolutionChanged，
  // 调用方必须据此重建摄像头编码器：旧的参考链尺寸已经不存在了。
  CameraAdjustment NoteCongestion();
  // 发送恢复正常：把帧率按步长恢复，但**不**恢复已降的分辨率（重开设备一次就够贵了，
  // 而且频繁在两种分辨率之间来回会让客户端解码器反复重建）。上限是本次起流时的原值。
  CameraAdjustment NoteRecovered();

  // 会话结束/断开：停流并释放设备（幂等）。
  void Shutdown();

  std::uint16_t effective_fps() const noexcept { return fps_; }
  std::uint16_t effective_width() const noexcept { return width_; }
  std::uint16_t effective_height() const noexcept { return height_; }
  std::uint32_t effective_kbps() const noexcept { return kbps_; }

 private:
  protocol::CameraState MakeState(protocol::CameraStreamState state, protocol::ErrorCode error,
                                  std::string message) const;
  // reset_ceiling：新一次起流（camera_start）时按设备实际上限重设帧率天花板；
  // 拥塞降档重开设备时**保持**原天花板，否则「降下去就再也升不回来」。
  Status ApplyFormat(const media::CameraDeviceInfo& device, std::uint16_t want_width,
                     std::uint16_t want_height, std::uint16_t want_fps, bool reset_ceiling);
  void ResetToStopped();

  CameraSessionConfig config_;
  protocol::CameraStreamState state_{protocol::CameraStreamState::Stopped};
  std::string active_camera_id_;
  // 上一次失败的错误码（枚举，不是字符串）：字符串只在生成 CameraState 时拼一次，
  // 否则「同一件事有两份表示为字符串的地方」迟早漂移。
  protocol::ErrorCode last_error_{protocol::ErrorCode::Internal};
  std::string message_;
  // 本次起流的目标与实际值。fps_ 会被拥塞策略改，fps_ceiling_ 是起流时的原值（恢复上限）。
  std::uint16_t width_{kCameraDefaultWidth};
  std::uint16_t height_{kCameraDefaultHeight};
  std::uint16_t fps_{kCameraDefaultFps};
  std::uint16_t fps_ceiling_{kCameraDefaultFps};
  std::uint32_t kbps_{kCameraDefaultKbps};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CAMERA_SESSION_HPP_
