// 两个平台 `FrameScaler` 实现的公共基类：公开契约与参数校验只写一份。
//
// 为什么校验必须共享：`interfaces.hpp` 给 `Scale()` 定的契约是「参数非法必须返回错误，
// 静默返回原图会让"缩了但其实没缩"变成看不见的事实」。两个平台各写一份校验就会各自漂：
// 改前 CPU 版先查 region 再查 stride，GDI 版顺序相反，两边都"看起来对"，而 region 越界
// 该不该裁这种判据一旦有一边漏了，1:1 逐像素比对就会整体错位。
//
// 为什么 `Scale()` 在这里是**具体**函数而不是纯虚：C++ 要求派生类在类体里重新声明它实现的
// 每一个纯虚函数，所以「基类纯虚 + 派生声明」只会把同一份八参数签名再抄两遍（改前那两个
// 头文件就是这么互相重复的）。让基类给出 `Scale()`、派生只实现 `Render()`，签名才真的只有
// 一份。派生仍自己写 `Shutdown()`：析构在派生类里调用它，而在基类析构函数里虚派发已经
// 退化成基类版本，把清理放进基类会漏掉派生的 DIB 表面 / 缓冲释放。
//
// 这一层不含任何平台调用（不碰 GDI、不碰 X11），所以放在 common；`common_source_sync`
// 只对账 `.cpp`，本文件是纯头文件，不进任何 add_library 源清单。

#ifndef NYCDESK_MEDIA_FRAME_SCALER_HPP_
#define NYCDESK_MEDIA_FRAME_SCALER_HPP_

#include <cstdint>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

// 一次**已通过校验**的缩放请求。src 仍指向整帧左上角（GDI 的 StretchDIBits 需要
// region.x/region.y 与整帧的 BITMAPINFO），各实现自己按 region 取偏移。
struct ScaleJob {
  const std::uint8_t* src{nullptr};
  std::uint32_t src_width{0};
  std::uint32_t src_height{0};
  std::uint32_t src_stride{0};
  SourceRegion region;
  std::uint32_t out_width{0};
  std::uint32_t out_height{0};
  FrameBuffer* out{nullptr};
};

class FrameScalerBase : public FrameScaler {
 public:
  FrameScalerBase() = default;
  FrameScalerBase(const FrameScalerBase&) = delete;
  FrameScalerBase& operator=(const FrameScalerBase&) = delete;
  ~FrameScalerBase() override = default;

  // 契约见 interfaces.hpp：非法入参一律 InvalidArgument，不静默返回原图。
  Status Scale(const std::uint8_t* src, std::uint32_t src_width, std::uint32_t src_height,
               std::uint32_t src_stride, const SourceRegion& region, std::uint32_t out_width,
               std::uint32_t out_height, FrameBuffer* out) final {
    if (out == nullptr || src == nullptr) {
      return Status::InvalidArgument;
    }
    if (src_width == 0 || src_height == 0 || out_width == 0 || out_height == 0) {
      return Status::InvalidArgument;
    }
    if (src_stride < static_cast<std::uint32_t>(src_width) * 4u) {
      return Status::InvalidArgument;
    }
    // region 必须**完全**落在帧内：不能"裁到画面内"——调用方据此认为发出去的正是它要的
    // 那一块，而实际少了一列/一行会让 1:1 的逐像素比对整体错位。
    if (region.width == 0 || region.height == 0 || region.x >= src_width ||
        region.y >= src_height || region.width > src_width - region.x ||
        region.height > src_height - region.y) {
      return Status::InvalidArgument;
    }
    return Render(ScaleJob{src, src_width, src_height, src_stride, region, out_width, out_height, out});
  }

 protected:
  // 入参已全部校验通过。实现负责目标表面的准备/复用、1:1 直出与重采样、以及填充 *job.out。
  // 失败码由实现决定：CPU 的缓冲分配失败与 GDI 的 DIB 创建失败不是同一类错误，这里不替它们统一。
  virtual Status Render(const ScaleJob& job) = 0;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FRAME_SCALER_HPP_
