// X11 捕获后端（XShm 优先，XGetImage 直读兜底）。
//
// 只做一件事：把**一块屏**的根窗口矩形读成 BGRA8 帧。跨屏拼接、缩放、光标合成都不做 ——
// 拼接与坐标语义属于 common（DisplayMap / 上层会话），缩放在编码前那一段，光标要 XFixes 才能画进帧。
//
// 为什么 XShm 优先：XGetImage 每次都要经 X 协议把整块像素拷一遍，且服务端要额外分配一份；
// XShm 让服务端直接写进客户端已经 mmap 的内存，省一次拷贝（1080p BGRA 是 8MB）。
// 但 SHM 不是所有 X server 都给（远程 X、部分容器、--no-shm 配置），所以做成运行期探测 +
// 失败即退回直读，**而不是**让 Init 失败：能抓一块屏的能力不该因为少了优化路径就没有。
//
// 失败必须是明确的 Status，不能是静默黑帧：
//   IoError        —— 连不上 X（DISPLAY 未设置/被拒）、XGetImage/XShmGetImage 返回空
//   NotFound       —— 请求的 display_id 在屏表里不存在，或还没 Init 就 Acquire
//   InvalidArgument—— out 为空、目标矩形为 0 尺寸
//   NotSupported   —— 屏宽高超过 GetImage 请求的 INT16 上限、或像素格式不是 32bpp TrueColor
//
// 线程模型：一个实例持有自己的 X 连接，只允许在创建它的线程里用（Xlib 默认非线程安全）。
// 换屏（会话中途 session.start 换 display_id）就是再调一次 Init —— 与 WGC/DXGI 的语义一致。
//
// CaptureRequest.max_width/max_height 不做缩放：X11 这条路径给的是**目标屏的原生像素**，
// 缩放属于编码前那一段（与 GDI 后端同口径）。在这里偷偷缩放一次，帧尺寸就有了第二处来源。
//
// 为什么成员放在 Impl 里：本头文件不 include <X11/Xlib.h>，只暴露 Impl 指针。
// X11 的宏（`None`/`Bool`）与 typedef（`Display`）会和生成物 protocol_gen.hpp 里的
// `MouseButton::None`、`protocol::Display` 直接冲突，而 x11_capture.hpp 必然与 interfaces.hpp
// 同处一个翻译单元 —— 隔离在这一层，谁 include 这个头都不会被宏污染。

#ifndef NYCDESK_LINUX_MEDIA_X11_CAPTURE_HPP_
#define NYCDESK_LINUX_MEDIA_X11_CAPTURE_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace linux_media {

class X11CaptureBackend final : public media::CaptureBackend {
 public:
  // allow_shm=false 强制走 XGetImage 直读：测试用它证明「退路真的被走到了」，
  // 生产路径永远让后端自己探。
  explicit X11CaptureBackend(bool allow_shm = true);
  ~X11CaptureBackend() override;

  X11CaptureBackend(const X11CaptureBackend&) = delete;
  X11CaptureBackend& operator=(const X11CaptureBackend&) = delete;

  CaptureLevel level() const override;
  Status Init(const media::CaptureRequest& request) override;
  Status Acquire(media::FrameBuffer* out) override;
  void Release(media::FrameBuffer* frame) override;
  std::vector<DisplayInfo> EnumerateDisplays() const override;
  void Shutdown() override;
  bool cursor_baked() const override;

  // 本实例当前是否真的走 MIT-SHM。为什么要暴露：不做成可断言的事实，
  // 「关掉 SHM 的用例」与「开着 SHM 的用例」跑的就是同一段代码，退化路径等于没测。
  bool shm_active() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_X11_CAPTURE_HPP_
