// 控制端媒体契约（与 media/interfaces.hpp 的捕获/编码侧对称）：
// 捕获/编码在 host 侧，渲染/采集在 viewer 侧。
//
// 纪律（冻结契约，改签名要同步 Dart FFI 与两端实现）：
//   1. 平台层只暴露 VideoRenderer / LocalInputSource 两组接口，不许把 D3D11/Xlib/ANativeWindow
//      句柄漏给上层；帧**不得**进入 Dart/Flutter 图像管线（用原生纹理句柄或平台 surface）。
//   2. `Present` 必须在下一帧之前返回：解码与呈现可以分线程，但 Present 里不得做
//      「等 vsync / 等 UI 线程 / 阻塞式拷贝回读」。UI 线程调用它时阻塞就是卡顿。
//   3. `Shutdown` 之后不得再 Present；重复 Shutdown 返回 Ok。

#ifndef NYCDESK_MEDIA_VIEWER_HPP_
#define NYCDESK_MEDIA_VIEWER_HPP_

#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/input/local_input.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

// 渲染目标：由平台层决定具体形态（D3D11 共享纹理 / GL FBO / Android Surface）。
struct RenderTarget {
  std::uint64_t native_handle{0};  // Flutter/Android texture id 或平台 surface 指针
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint32_t stream_id{0};
  bool opaque{true};
};

class VideoRenderer {
 public:
  virtual ~VideoRenderer() = default;
  virtual Status Init(const RenderTarget& target) = 0;
  // 一帧解码结果（BGRA 或平台私有格式由实现声明）；必须在下一帧前返回。
  virtual Status Present(const FrameBuffer& decoded) = 0;
  virtual Status Resize(std::uint16_t width, std::uint16_t height) = 0;
  virtual void Shutdown() = 0;
};

// 平台唯一导出符号。
Status CreateVideoRenderer(VideoRenderer** out);
// 与 CreateVideoRenderer 成对：由平台层释放（跨模块 CRT 时调用方不能直接 delete）。
void DestroyVideoRenderer(VideoRenderer* renderer);

// 参考实现入口（**不属于平台导出契约**）：把每帧写成
// `<output_dir>/frame_<stream_id>_<frame_id>.bmp`（32bpp top-down BGRA8），
// frame_id 从 1 开始按 Present 顺序递增。用途：无 GPU/窗口的机器上做回放断言。
Status CreateOffscreenVideoRenderer(const std::string& output_dir, VideoRenderer** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_VIEWER_HPP_
