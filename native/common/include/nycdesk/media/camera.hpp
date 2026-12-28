// 摄像头采集接口（schema_rev 21，被控端 → 主控端第二路流）。
//
// 分层纪律与 CaptureBackend 完全一致：接口在 common，平台实现各一份
// （Windows：native/win_media/camera_mf.cpp，Media Foundation SourceReader）。
// 平台层只做 OS 调用，不认得协议枚举；「拒绝 / 无设备 / 被占用」这三种结果由本层报出，
// 翻译成 CAMERA_* 错误码是会话层（common/session）的事 —— 否则平台文件里就会长出
// 第二份错误码常量，而那是 protocol/errors.toml 的职责。
//
// 为什么摄像头不复用 CaptureBackend：桌面捕获的语义是「一块屏的内容」（display_id、
// 捕获阶梯、光标烘焙），摄像头的语义是「一台设备的帧流」（设备 id、格式表、独占）。
// 塞进同一个接口会让每个实现都要回答一半与自己无关的问题，而「静默返回空帧」这种
// 最坏错法正是从这种含糊里长出来的。
//
// 显式同意：本接口**不**负责同意判定。是否允许由会话层持有（HostConfig.allow_camera，
// 默认拒绝），未授权时连 Enumerate 都不会被调用 —— 设备表本身就是隐私（谁家有几台摄像头）。

#ifndef NYCDESK_MEDIA_CAMERA_HPP_
#define NYCDESK_MEDIA_CAMERA_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

// 设备支持的一种输出格式。width/height 必须是偶数（H.264 4:2:0 的要求，平台层负责取偶）。
struct CameraFormatInfo {
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint16_t max_fps{0};
};

struct CameraDeviceInfo {
  // 设备稳定标识：Windows 上是设备符号链接摘要（插拔顺序变了也不变）。
  // 它不是数组下标 —— 主控端会把它记进设置，下标会随枚举顺序漂移。
  std::string camera_id;
  std::string name;
  std::vector<CameraFormatInfo> formats;
};

// 一次起流请求（来自 session.camera_start 的期望值；平台层负责夹到设备能力内）。
struct CameraRequest {
  std::string camera_id;  // 空 = 任选第一台
  std::uint16_t width{640};
  std::uint16_t height{480};
  std::uint16_t fps{15};
};

// 起流结果的**分类**，不是错误字符串：会话层要按类翻译成 CAMERA_* 错误码，
// 平台层不该知道协议里有哪些码。Denied 由平台层给出只在「系统隐私设置禁止访问摄像头」
// 这一种情况下（Windows 的相机隐私开关），与被控端的 --allow-camera 是两件事：
// 后者在设备被打开之前就已判定，永远到不了这里。
enum class CameraStartOutcome : std::uint8_t {
  Started = 0,
  NoDevice = 1,
  Busy = 2,
  Denied = 3,
  Failed = 4,
};

// 把「请求的分辨率」夹进设备格式表：先找等尺寸，再找不小于请求且最接近的，最后退回最大。
//
// 为什么这份规则在 common 的接口头里而不是各后端一份：会话层必须先知道「这台设备最终会
// 给多大」（它要把结果写进 camera_state），合成后端也要用同一规则选档。两份实现迟早会在
// 「设备只有 1280x720、请求 640x480」这种最常见的形态上给出不同答案。
inline CameraFormatInfo ClampCameraFormat(const CameraDeviceInfo& device, std::uint16_t want_width,
                                          std::uint16_t want_height) {
  CameraFormatInfo request{};
  request.width = static_cast<std::uint16_t>(want_width & ~1u);
  request.height = static_cast<std::uint16_t>(want_height & ~1u);
  if (device.formats.empty()) {
    return request;
  }
  for (const CameraFormatInfo& format : device.formats) {
    if (format.width == request.width && format.height == request.height) {
      return format;
    }
  }
  const CameraFormatInfo* best = nullptr;
  for (const CameraFormatInfo& format : device.formats) {
    if (format.width < request.width || format.height < request.height) {
      continue;
    }
    if (best == nullptr || static_cast<std::uint32_t>(format.width) * format.height <
                               static_cast<std::uint32_t>(best->width) * best->height) {
      best = &format;
    }
  }
  if (best != nullptr) {
    return *best;
  }
  best = &device.formats.front();
  for (const CameraFormatInfo& format : device.formats) {
    if (static_cast<std::uint32_t>(format.width) * format.height >
        static_cast<std::uint32_t>(best->width) * best->height) {
      best = &format;
    }
  }
  return *best;
}

// 后端交出的一帧的公共填法（BGRA8、top-down、stride 由后端给）。两个实现各写一遍时，
// 漏一个字段的后果是上层拿到的帧尺寸/格式与像素不一致 —— 编码器不会报错，只会花屏。
inline FrameBuffer MakeCameraFrameBuffer(std::uint8_t* data, std::size_t size, std::uint16_t width,
                                         std::uint16_t height, std::uint32_t stride,
                                         std::uint64_t timestamp_us) {
  FrameBuffer frame{};
  frame.data = data;
  frame.capacity = size;
  frame.size = size;
  frame.width = width;
  frame.height = height;
  frame.stride = stride;
  frame.format = PixelFmt::BGRA8;
  frame.display_id = 0;
  frame.timestamp_us = timestamp_us;
  frame.cursor_baked = false;
  return frame;
}

class CameraBackend {
 public:
  virtual ~CameraBackend() = default;

  // 枚举设备。没有设备是 **Ok + 空表**，不是错误：主控端要能区分「这台机器没有摄像头」
  // （换一台机器）与「枚举失败」（看日志）。
  virtual Status Enumerate(std::vector<CameraDeviceInfo>* out) = 0;

  // 打开设备并开始出帧。成功时 actual 回填**实际**使用的格式（夹过之后的），
  // 上层据此回报 camera_state —— 不许拿请求值冒充实际值。
  // 已在运行：先用 Stop 再 Start（实现不做隐式重配，重配的语义由会话层定义）。
  virtual Status Start(const CameraRequest& request, CameraFormatInfo* actual,
                       CameraStartOutcome* outcome) = 0;

  // 取一帧。非阻塞：设备这一拍没有新帧返回 Status::NotFound（不是错误）。
  // 成功后 *out 指向后端内部缓冲，调用方必须成对调用 Release。
  // 输出格式必须是 BGRA8（与 VideoEncoder 的输入契约一致，见 media/encoder.hpp）：
  // 让平台层输出 NV12 就要给编码器加第二条输入路径，而那条路径只有摄像头会用，
  // 等于为一个可选功能改桌面流的核心契约。
  virtual Status Acquire(FrameBuffer* out) = 0;
  virtual void Release(FrameBuffer* frame) = 0;

  // 关闭设备并立即释放句柄（幂等）。断开连接/关窗/换设备都必须走它：
  // 摄像头是独占资源，留在后台等于让用户的会议软件打不开相机。
  virtual Status Stop() = 0;
  virtual bool running() const = 0;

  // 硬件遮挡信号（schema_rev 37，NYCD-446）：返回 true 表示本平台/本系统提供了该信号，
  // 并把当前是否遮挡写入 *occluded；返回 false 表示不可用（Win10 1809 / 合成后端），
  // 调用方应退回像素统计。默认实现返回 false，平台后端按需覆盖。
  virtual bool HardwareOcclusion(bool* occluded) const {
    if (occluded != nullptr) {
      *occluded = false;
    }
    return false;
  }
};

// 平台实现入口。**两个平台都必须给一份**：native/host/main.cpp 无条件调用它，
// 少一个平台就是链接期 undefined reference（不是运行期降级）。
//   * Windows：native/win_media/camera_mf.cpp（Media Foundation）；
//   * Linux  ：native/linux_media/camera_backend_linux.cpp（v4l2 未接，如实 NotSupported）。
// 没有可用摄像头时返回 Ok + nullptr，由调用方决定要不要把「本机没有摄像头」报给主控端
// （而不是让创建失败变成启动失败）；**平台根本没实现**这一层能力时返回 NotSupported，
// 两者语义不同，别拿空表混过去。
Status CreateCameraBackend(CameraBackend** out);

// 合成摄像头（common 内实现，native/common/src/media/camera_synthetic.cpp）。
//
// 为什么产品代码里允许一个合成后端：没有摄像头的机器（CI、服务器、临时机器）也要能
// 端到端验证「第二路流」这条链。它**只在宿主显式 --camera-synthetic 时**被创建，
// 且与真实设备共用同一份接口与同一条「默认拒绝」路径 —— 不是测试绕过产品逻辑的后门，
// 而是一台没有镜头的机器。画面内容按时间变化，静止检测/帧率测量才有意义。
Status CreateSyntheticCameraBackend(CameraBackend** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_CAMERA_HPP_
