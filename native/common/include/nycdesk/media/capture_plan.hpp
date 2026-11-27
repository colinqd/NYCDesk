// 捕获后端的「选哪块适配器」与「一帧等多久」两条规则 —— 纯数据、零平台头，因此能被单测钉住。
//
// 为什么必须放进 common 而不是平台层：这两个决定都**不会**以错误码的形式暴露。
// 选错适配器时画面照样出得来，只是每一帧要多走一次跨适配器共享拷贝（WGC）或直接失败（DXGI
// 的 DuplicateOutput 返回 DXGI_ERROR_UNSUPPORTED）；等待预算算错时也不报错，只在
// 「桌面静止」的那些拍上把调用方多卡几十毫秒。两条都只能靠真机 fps 观测，而真机观测
// 不能进 CI —— 所以规则本身在这里被单测固定，平台层只负责喂数据。

#ifndef NYCDESK_COMMON_MEDIA_CAPTURE_PLAN_HPP_
#define NYCDESK_COMMON_MEDIA_CAPTURE_PLAN_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {

// 一次枚举里看到的一个输出：扫出它的适配器（枚举序）、该适配器内的输出序、虚拟桌面矩形。
// 坐标用 long 而不是 RECT：本头文件被 MinGW 单测直接包含，不能拖进 windows.h。
struct OutputRect {
  int adapter_index{0};
  unsigned output_index{0};
  long left{0};
  long top{0};
  long right{0};
  long bottom{0};
};

// 找出与给定矩形**完全一致**的输出，返回它的适配器枚举序；没有匹配返回 -1。
//
// 三条刻意的取舍：
//   ① 只认完全一致。部分重叠/包含都退回 -1 —— 按重叠猜一块适配器的代价是「画面出得来、
//      但每帧跨适配器」，这种故障看起来像性能问题，永远不会以错误形式浮出来；
//   ② 克隆显示时同一矩形会在多块适配器上各出现一次：按传入顺序取第一条，结果可复现，
//      不依赖 DXGI 的枚举顺序抖动；
//   ③ output_index 只在命中时写，未命中不动 —— 调用方拿它去 EnumOutputs，写个 0 进去
//      会静默变成「第一块输出」。
int MatchOutputAdapter(const OutputRect* outputs, std::size_t count, long left, long top, long right,
                       long bottom, unsigned* output_index) noexcept;

// 单帧等待预算（微秒）：**一个上层帧间隔**，夹在 [15ms, 100ms]。
//
// 为什么是一个间隔、而不是原来的三个：这个等待发生在**会话主循环**里（采集、发包、注入
// 输入同一条线程）。主机按 video_fps 每拍取一帧，桌面静止时（打字、看文档 —— WGC 只在新内容
// 产生时才给帧）每拍都会把整个预算等满，于是输入事件最多被推迟「预算」那么久。
// 测得（本机 2026-11-27，NYCDESK_CAPTURE_TRACE=1，静态桌面）：30fps 档每一拍等满 100ms。
// 等超过一个间隔也换不来更多帧：下一个取帧时刻本来就在一个间隔之后，晚到的帧留在帧池里
// 下一拍照样拿得到（上层用「排干到最新」取它）。所以上限压到一个间隔。
//
// 下限 15ms：高刷屏（144Hz）下 1e6/fps 只有 6.9ms，比一次 Sleep 的粒度还小，
// 等不到任何东西却每拍多一次失败；15ms 大约是一帧 60Hz 的量级。
// 上限 100ms：1fps 这种极端配置会推出 1 秒，那等于把主循环卡死。
// max_fps == 0 按 30fps 处理（与 CaptureRequest 的默认一致）。
std::uint64_t FrameAcquireBudgetUs(std::uint32_t max_fps) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_COMMON_MEDIA_CAPTURE_PLAN_HPP_
