// 安全桌面上的取画面：DXGI Desktop Duplication。
//
// 为什么不能用 GDI：2026-12-21 窗口 4 的真机数据是
//
//     首帧 luma=0.0 frame=1920x1080 dc=1920x1080 screen=1920x1080 visible_windows=1
//
// dc 与 screen 尺寸一致（排除取错桌面）、visible_windows=1（排除显示器休眠），采出来却是
// 纯黑。根因不是我们代码写错，是**选错了 API**：DWM 不合成安全桌面，屏幕 DC 上根本没有
// 合成结果，BitBlt 只能拿到黑底。
//
// 权威结论（MS 文档 + 同名问题）：Desktop Duplication **能**采集安全桌面（UAC / 登录界面），
// 前提是从 SYSTEM 账户启动 —— 本助手正是 SYSTEM。所以锁屏态走 DDA，解锁态（Default 桌面）
// 仍走 GDI（那条路径一直是好的，换过去只会多一次失败重试）。
//
// 为什么自己写一份而不复用 `native/win_media/capture_dxgi.cpp`：那份绑在 win_media 的采集
// 框架上（CaptureRequest / 适配器选择 / 诊断上报），而 win_media 有行数红线（15972/16000）。
// 这里只需要「一帧 BGRA」，所以只做最小的一份。

#ifndef NYCDESK_UNLOCK_DESKTOP_DUP_HPP_
#define NYCDESK_UNLOCK_DESKTOP_DUP_HPP_

#include <cstdint>
#include <memory>
#include <string>

namespace nycdesk {
namespace unlock {

class DesktopDuplicator {
 public:
  DesktopDuplicator();
  ~DesktopDuplicator();
  DesktopDuplicator(const DesktopDuplicator&) = delete;
  DesktopDuplicator& operator=(const DesktopDuplicator&) = delete;

  // 在**当前线程桌面**上初始化（调用前必须已经 SetThreadDesktop 到目标桌面）。
  // 失败时 *detail 带 HRESULT 原文，调用方据此退回 PrintWindow / BitBlt。
  bool Init(std::string* detail);
  void Reset();
  bool ready() const;

  enum class Acquire {
    kFrame = 0,     // 拿到一帧，已拷进 out
    kNoFrame = 1,   // 这一拍没有新帧（桌面静止）：不是错误，下一拍再来
    kAccessLost = 2, // 桌面切换/分辨率变化：复制会话失效，必须重新 Init（MS 文档明列）
    kFailed = 3,    // 其它失败：调用方退回下一条路径
  };

  // 把一帧 BGRA 拷进 out（行宽 out_stride_pixels 个像素）。帧尺寸通过 frame_* 回报。
  // 帧比 out 大时按左上角裁剪（调用方按目标尺寸申请缓冲）。
  Acquire AcquireFrame(std::uint32_t* out, std::uint32_t out_stride_pixels,
                       std::uint32_t out_width, std::uint32_t out_height,
                       std::uint32_t* frame_width, std::uint32_t* frame_height,
                       std::string* detail);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_DESKTOP_DUP_HPP_
