// CPU 渲染器（Linux 主控端）：把解码帧留在内存里，供上层（Flutter FFI）按需取走。
//
// 为什么 Linux 不能像 Windows 那样给一个共享纹理句柄：Windows 的路径是
// 「D3D11 纹理 → Flutter TextureRegistrar 的 OpenSharedResource1」，而 Flutter 的 Linux
// embedder **没有**对外暴露 TextureRegistrar 的像素纹理接口（桌面端平台视图/外部纹理
// 在 Linux 上不可用）。所以 Linux 这条路径只能是 CPU：解码 → NV12→RGBA → 交给 Dart 侧
// 用 `decodeImageFromPixels` 上屏。
//
// 代价必须写清楚（不要假装等价）：
//   * 每帧一次整帧拷贝 + 一次 RGBA 转换，1080p 约 8MB/帧的内存带宽；
//   * 画面经过 Flutter 的图像管线，而不是原生纹理 —— 这与仓库里「帧不得经过 Flutter
//     图像管线」的 P1 纪律相冲突，是 Linux v1 的**已知偏离**，理由如上（平台能力缺失）。
//   两条都记进 docs/linux-desktop.md，等 Linux embedder 提供外部纹理再回到原生路径。
//
// 线程模型：Present 由会话线程调用，CopyLatestFrame 由 UI 线程调用，内部一把锁。
// 锁内只做 memcpy（不分配、不回调），因此 UI 线程最多被一帧拷贝挡住。

#ifndef NYCDESK_LINUX_MEDIA_RENDER_CPU_HPP_
#define NYCDESK_LINUX_MEDIA_RENDER_CPU_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/viewer.hpp"

namespace nycdesk {
namespace linux_media {

// 最近一帧的描述。sequence 每次 Present 递增：调用方记住上次读到的值，
// 相等就说明「没有新帧」，不必重复上屏（省掉一整帧的转换与纹理上传）。
struct CpuFrameInfo {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t stride{0};  // RGBA8 行字节数 = width * 4
  std::uint64_t sequence{0};
  std::uint64_t timestamp_us{0};
};

class CpuVideoRenderer final : public media::VideoRenderer {
 public:
  CpuVideoRenderer();
  ~CpuVideoRenderer() override;

  Status Init(const media::RenderTarget& target) override;
  Status Present(const media::FrameBuffer& decoded) override;
  Status Resize(std::uint16_t width, std::uint16_t height) override;
  void Shutdown() override;

  // 把最近一帧拷成 RGBA8 写进 out（容量 capacity 字节）。
  //   * out == nullptr 或 capacity == 0：只回填 info（让调用方先问尺寸再分配）；
  //   * 还没有帧：返回 NotFound；
  //   * 容量不足：返回 InvalidArgument，info 仍然回填真实尺寸（调用方据此扩容）。
  Status CopyLatestFrame(std::uint8_t* out, std::size_t capacity, CpuFrameInfo* info) const;

  // 已呈现的帧数（诊断/指标用）。
  std::uint64_t frames_presented() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_RENDER_CPU_HPP_
