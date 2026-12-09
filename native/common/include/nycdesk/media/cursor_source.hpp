// 「本机指针现在在哪、可不可见、长什么样」的唯一入口（光标通道的采集侧）。
//
// 为什么需要它（NYCD-200 的归因）：用户报「鼠标指针不随主控端单指运行」，而输入链四跳
// 全通 —— 指针不动是因为它**只以视频像素存在**，视频在弱网上掉到 ~3 fps 后就跟着冻住。
// 要让指针独立于视频，被控端就必须能把指针状态**单独**读出来，而不是从编码好的帧里反推。
//
// 为什么是独立接口而不是挂在 CaptureBackend 上：WGC 把指针画在帧里，但它的会话对象不知道
// 坐标（IsCursorCaptureEnabled 只回答「画不画」）；GDI/DXGI 虽然在合成时读过一次坐标，
// 那份数据随帧一起被编码掉，取不回来。光标通道要的是**与帧解耦**的读数：一次调用拿到
// 状态，不产生帧、不改采集状态。
//
// 为什么放在 common：这里只有两个 POD 与一个纯虚函数，没有任何 OS 头；平台层实现它，
// 会话层（host_runner）按它采样。反过来把它放进平台层，会话层就得反向依赖平台。
//
// 纪律：实现方**只读**。这个接口没有任何写入/注入能力 —— 测试与产品路径都不得借它
// 移动真实指针（CREW.md「绝对禁止测试向用户真实桌面注入输入」）。

#ifndef NYCDESK_MEDIA_CURSOR_SOURCE_HPP_
#define NYCDESK_MEDIA_CURSOR_SOURCE_HPP_

#include <cstdint>

#include "nycdesk/media/cursor_bake.hpp"

namespace nycdesk {
namespace media {

// 指针的一次快照。screen_x/screen_y 是**热点在虚拟桌面里的位置**（副屏在主屏左侧/上方时
// 可为负），与 CursorShape 的 hotspot 合起来才能确定位图的左上角。
struct CursorSample {
  bool visible{false};
  std::int32_t screen_x{0};
  std::int32_t screen_y{0};
  CursorShape shape{};
};

class CursorSource {
 public:
  virtual ~CursorSource() = default;
  // false = 这一刻没有可读的指针（未显示 / 属主没给形状 / 读取失败），*out 未定义。
  //
  // 读失败必须返回 false，**不许**填一个 (0,0) 的假样本：假样本的后果是主控端把指针
  // 画到屏幕左上角，用户看到的是「指针自己在跳」，比不动更难归因。
  virtual bool ReadCursor(CursorSample* out) = 0;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_CURSOR_SOURCE_HPP_
