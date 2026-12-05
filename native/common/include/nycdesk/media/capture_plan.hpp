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
  // 这块输出的**父适配器** LUID（`IDXGIOutput::GetParent` → `IDXGIAdapter::GetDesc`
  // 的 AdapterLuid 高低两半拼成 u64）；0 = 取不到。（放在末尾，已有的按位置初始化不受影响。）
  //
  // 为什么要它：`adapter_index` 是「在哪块适配器下枚举到的」，那是**枚举序**，不是身份。
  // 混合显卡机器上输出被报在 A 而真正驱动它的适配器是 B 的形态是存在的（克隆投屏、
  // 驱动把内屏挂在独显的输出表上），此时按枚举序建设备 = 每帧跨适配器，而故障形态是
  // 「帧出得来、永远不变、没有错误码」。按 LUID 认身份才能问出「这块输出到底属于谁」。
  std::uint64_t owner_luid{0};
};

// 一次枚举里看到的一块适配器：枚举序 + 它的 LUID（同上，高低两半拼成 u64）。
struct AdapterRecord {
  int index{0};
  std::uint64_t luid{0};
};

// 选适配器的结论。`adapter_index` 是**建设备**要用的枚举序；其余字段是给日志与断言用的
// 事实，区分「按身份认出来的」与「只按枚举序猜的」——这两种在改前长得一模一样。
struct AdapterPick {
  int adapter_index{-1};
  unsigned output_index{0};
  int reported_adapter_index{-1};  // 命中的输出**自报**在哪块适配器下（枚举序）
  unsigned matches{0};             // 与目标矩形完全一致的输出个数（>1 = 同一矩形被多处上报）
  bool owner_verified{false};      // 父适配器 LUID 在适配器表里对上了（身份可信）
};

// 选出「设备该建在哪块适配器上」。没有匹配返回 adapter_index = -1。
//
// 四条刻意的取舍：
//   ① 只认完全一致。部分重叠/包含都落空 —— 按重叠猜一块适配器的代价是「画面出得来、
//      但每帧跨适配器」，这种故障看起来像性能问题，永远不会以错误形式浮出来；
//   ② **身份优先于枚举序**：命中输出的父适配器 LUID 一旦在适配器表里找到，就建在那块上，
//      即使它不是枚举出这块输出的那块（`reported_adapter_index` 会与 `adapter_index` 不同，
//      调用方据此打一行诊断）。这是「设备必须建在被采集输出所属的适配器上」的落地形态：
//      按身份认，不按位置认；
//   ③ LUID 取不到（老驱动/查询失败）时退回枚举序，并把 owner_verified 报成 false ——
//      不假装验证过；
//   ④ 同一矩形在多块适配器上各报一次时，取**第一个身份可验证**的候选（结果可复现、
//      不依赖 DXGI 枚举顺序抖动），并把 matches 如实报出去，让「这块屏归谁」在日志里有据可查。
AdapterPick PickCaptureAdapter(const OutputRect* outputs, std::size_t output_count,
                               const AdapterRecord* adapters, std::size_t adapter_count, long left,
                               long top, long right, long bottom) noexcept;

// 只要适配器枚举序的老入口（不关心 LUID 身份，等价于 PickCaptureAdapter 传空适配器表）。
// 留它是因为「按矩形找输出」这条规则本身有一条不依赖任何显卡事实的契约（被单测钉住）。
//
//   output_index 只在命中时写，未命中不动 —— 调用方拿它去 EnumOutputs，写个 0 进去
//   会静默变成「第一块输出」。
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
