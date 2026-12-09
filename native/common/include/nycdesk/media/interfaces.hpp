// 冻结接口：平台媒体层（Windows / Linux 各一份实现）。
//
// 纪律（P0 契约 v1）：
//   * 平台层**只能**通过这三个接口暴露能力，不许让上层碰图形 API 句柄（Direct3D / Xlib）；
//   * 每平台只允许导出 `CreateMediaEngine` 一个符号，其余全部是内部实现；
//   * 本文件只有接口与 POD 结构，没有 .cpp —— common 库不提供实现，
//     谁提供实现谁就是平台层（本机 BLOCKED：无 MSVC/Windows SDK、无 Linux 图形栈）。
//   * Dart↔原生 IPC（P1）不得读 MediaEngine 内部状态，只能走这几个方法。
//
// 改动成本提示：这是五份「冻结契约」之一，改签名要同步 Dart FFI 与两个平台实现。

#ifndef NYCDESK_MEDIA_INTERFACES_HPP_
#define NYCDESK_MEDIA_INTERFACES_HPP_

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/common/capture_ladder.hpp"
#include "nycdesk/media/cursor_source.hpp"
#include "nycdesk/common/display_map.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace media {

// 协议枚举直接复用生成物，禁止在媒体层再造一套（否则就是第二份协议定义）。
using protocol::KeyframeReason;
using protocol::MouseButton;

// 一次捕获请求。preferred 只是「建议级别」；实际级别由**平台**决定：Windows 走
// CaptureLadder 的降级链（那个类是 Windows 专属，见 common/capture_ladder.hpp 文件头），
// Linux 只有 X11Shm 一档。
struct CaptureRequest {
  CaptureLevel preferred{CaptureLevel::WgcDisplay};
  std::uint32_t display_id{0};  // 0 = 当前主屏
  std::uint32_t max_width{0};   // 0 = 不限制
  std::uint32_t max_height{0};
  std::uint16_t max_fps{30};
  bool allow_cursor{true};
};

// 平台层持有的帧缓冲（引用语义）。data/capacity 由后端分配并复用，Release 后仍归后端所有。
struct FrameBuffer {
  std::uint8_t* data{nullptr};
  std::size_t capacity{0};
  std::size_t size{0};
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint32_t stride{0};
  PixelFmt format{PixelFmt::BGRA8};
  std::uint32_t display_id{0};
  std::uint64_t timestamp_us{0};
  bool cursor_baked{false};
};

struct MediaConfig {
  std::string_view profile{"office"};
  std::uint16_t max_width{1920};
  std::uint16_t max_height{1080};
  std::uint16_t max_fps{30};
  std::uint32_t max_bitrate_kbps{8000};
  bool prefer_hardware{true};
  bool use_udp{true};
};

struct EncoderCaps {
  bool h264{false};
  bool h265{false};
  bool av1{false};
  bool hardware{false};
  std::uint32_t max_width{0};
  std::uint32_t max_height{0};
};

struct MediaStats {
  std::uint32_t fps{0};
  std::uint32_t bitrate_kbps{0};
  std::uint32_t rtt_ms{0};
  std::uint32_t dropped_frames{0};
  CaptureLevel level{CaptureLevel::WgcDisplay};
  std::uint64_t frames_captured{0};
  std::uint64_t frames_encoded{0};
};

// 源矩形（采集帧像素）。schema_rev 22 起缩放是**先 crop 后 scale** 两步：放大时只把
// 可视区那一块重采样到原生像素，而不是把整帧缩小之后再放大回去（后者在第一次降采样时
// 就把信息丢了，这正是改前"放大必糊"的成因）。
//
// 为什么是显式结构体而不是四个散参数：Region 为空（宽或高为 0）= 整帧，这个约定要让
// 每个调用点都能看见；散参数里少传一个就会静默变成"裁 0×0"。
struct SourceRegion {
  std::uint32_t x{0};
  std::uint32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};

  static SourceRegion Full(std::uint32_t width, std::uint32_t height) {
    return SourceRegion{0, 0, width, height};
  }
  bool IsFull(std::uint32_t src_width, std::uint32_t src_height) const {
    return x == 0 && y == 0 && width == src_width && height == src_height;
  }
};

// 一次「让捕获后端直接交出裁剪+缩放后的帧」的请求（与 FrameScaler 的 job 同语义，只是
// 把工作留在 GPU 上做完再读回）。
//
// 为什么要把几何下推给捕获层：WGC 的帧本来就在 D3D11 表面上，缩到目标尺寸只需一次 GPU
// 采样，读回 2.6MB；而今天的路径是读回 8.3MB 再用 CPU 的 HALFTONE 重采样（NYCD-113 实测
// 15–19ms，占掉半个 33.3ms 帧预算）。捕获层是**唯一**还看得见那块表面的地方。
//
// out_width/out_height 为 0 = 只裁剪不缩放（输出尺寸 = region 尺寸）。
struct FrameGeometry {
  SourceRegion region;
  std::uint32_t out_width{0};
  std::uint32_t out_height{0};
};

class CaptureBackend {
 public:
  virtual ~CaptureBackend() = default;
  virtual CaptureLevel level() const = 0;
  virtual Status Init(const CaptureRequest& request) = 0;
  // 取一帧：成功后 *out 指向后端内部缓冲，调用方必须成对调用 Release。
  virtual Status Acquire(FrameBuffer* out) = 0;
  virtual void Release(FrameBuffer* frame) = 0;
  virtual std::vector<DisplayInfo> EnumerateDisplays() const = 0;
  virtual void Shutdown() = 0;

  // 本后端会不会把**光标**画进帧（schema_rev 7 的 session.start.cursor_baked）。
  //
  // 为什么必须在接口上回答，而不是让上层按 level 猜：能画光标的是「WGC 且
  // IsCursorCaptureEnabled 设置成功」，同是 WGC 的老系统（拿不到 session2）照样画不进去。
  // 猜错的代价在锁定态最大：主控端藏了本地光标、画面里又没有光标 —— 用户一个光标都看不见。
  //
  // 默认 false = 「不确定/不画」：上层据此**不隐藏**本地光标。宁可多一个本地光标，
  // 也不能让用户失去唯一的视觉反馈。
  virtual bool cursor_baked() const { return false; }

  // 请求后续 Acquire 直接交出 geometry 指定的「裁剪 + 缩放」结果（GPU 上做完再读回）。
  //
  // 返回码是**承诺**，不是尽力而为：Ok = 之后的每一帧都已经是 out_width×out_height，
  // 调用方可以跳过自己的 FrameScaler；NotSupported = 本后端一点都没变（调用方保持原路径）。
  // 为什么必须这么严格：调用方判断「缩没缩」的唯一依据是拿到手的 frame.width/height，
  // 而"裁了没缩"这种中间态会让上层把两件事混成一件 —— NYCD-105 的假 out_* 就是这么来的。
  // 后端做不到时**什么都不许改**：半个请求比拒绝更难查。
  //
  // 为什么是每帧可调的 setter 而不是 CaptureRequest 里的字段：缩放目标随码率自适应与
  // 可视区手势变化，而 CaptureRequest 只在 Init 时给一次；走 Init 就意味着每改一次缩放
  // 都要重建帧池（丢帧 + 阶梯重爬）。裁剪矩形只做参数、重建只发生在**输出尺寸**变化时。
  //
  // 默认 NotSupported 而不是纯虚：CaptureBackend 有两个平台与一批测试夹具/假后端，
  // 一次能力扩展不该变成"所有实现都得改一遍"的编译中断（与 cursor_baked 同一条理由）。
  virtual Status SetFrameGeometry(const FrameGeometry& geometry) {
    (void)geometry;
    return Status::NotSupported;
  }

  // 运行期开关「把光标合进帧」（schema_rev 26 的光标通道）。
  //
  // 为什么必须是运行期开关而不是 CaptureRequest 里的一个字段：要不要烘焙取决于**主控端
  // 支不支持光标通道**，而那件事只在会话建立之后才知道（客户端第一条
  // cursor_shape_request 就是它的声明）。Init 时定死只有两条路，两条都错：先烘后不烘
  // （要重建整条捕获会话，丢帧 + 关键帧 + 阶梯重爬），或者干脆永不烘焙（老客户端就会
  // 一个指针都看不到 —— 那正是「宁可两个也不能一个都没有」要防的）。
  //
  // 返回 Ok = 之后的帧按请求执行，cursor_baked() 随之更新；NotSupported = 本后端没有这条
  // 开关（WGC 拿不到 session2 的老系统），调用方**必须**保持 cursor_baked 的旧值并放弃
  // 光标通道 —— 假装关掉了就会画出两个指针。
  virtual Status SetCursorBaking(bool enabled) {
    (void)enabled;
    return Status::NotSupported;
  }
};

// 帧缩放后端（降规格）：把采集/激励图的一帧缩到更小的分辨率再送编码器。
//
// 为什么需要它：2026-11-30 用户的家里 WiFi 只给出约 24 KB/s，而被控端在推 1080p
// （关键帧 169 KB）。链路带宽是外部事实、改不了；能改的只有"发多少像素"。
// 缩小分辨率是唯一能把关键帧塞进这条链路的办法——降码率只能让关键帧更糊，不能让它更小。
//
// 为什么尺寸决策不在这里：`ComputeScaledSize`（common/media/frame_scale.hpp）负责
// "缩到多大"，这里只管"把字节缩过去"。平台层只认识 OS 调用（Windows 是 StretchBlt），
// 让它去判宽高比与偶数对齐，两个平台迟早会得出不同的答案。
class FrameScaler {
 public:
  virtual ~FrameScaler() = default;
  // 把一张 top-down BGRA8 图像的 region 区域采样成 out_width×out_height。
  // *out 指向后端**自己持有**的缓冲，下一次 Scale 之前有效（不转移所有权，不要求调用方释放）。
  // 参数非法或后端失败必须返回错误：静默返回原图会让"缩了但其实没缩"变成看不见的事实。
  // out 尺寸 == region 尺寸时必须**逐像素拷贝、不做任何重采样** —— 1:1 模式下主控端
  // 逐像素比对源桌面，任何一次滤波都会让 SSIM 掉到 0.98 以下。
  virtual Status Scale(const std::uint8_t* src, std::uint32_t src_width, std::uint32_t src_height,
                       std::uint32_t src_stride, const SourceRegion& region,
                       std::uint32_t out_width, std::uint32_t out_height, FrameBuffer* out) = 0;
  virtual void Shutdown() = 0;
};

class InputBackend {
 public:
  virtual ~InputBackend() = default;
  // point 是**目标屏内**的归一化位置（0..1），display_id 说明是哪一块屏。
  // 为什么必须带屏标识：同一对 (0.5,0.5) 在单屏和双屏上指的是不同物理位置，
  // 只给归一坐标时平台层只能猜——猜错就是「被控端选第 2 块屏、光标落到第 1 块屏」。
  // display_id 与协议 session.input.display_id 同口径：0 = 主屏，其余为屏表里的 id。
  // 默认值 0 只为兼容既有调用点（探针/测试夹具），产品路径一律显式传。
  virtual Status MouseAbsolute(NormPoint point, std::uint32_t display_id = 0) = 0;
  virtual Status MouseRelative(RelDelta delta) = 0;
  virtual Status MouseButton(MouseButton button, bool down) = 0;
  virtual Status MouseWheel(std::int16_t delta) = 0;
  // 横向滚轮（schema_rev 11 的 session.input.hwheel）。
  //
  // delta 的口径与 MouseWheel 的**含义**一致：正值 = 内容向右移动（跟手），
  // 平台把它换算成自己的约定（Windows 的 MOUSEEVENTF_HWHEEL 正值是「向右滚」= 内容左移，
  // 所以那里要取反，见 native/win_media/wheel_axis.hpp）。
  //
  // 为什么给默认实现而不是纯虚：理由与下面 Text() 完全相同 —— InputBackend 有多个实现
  // （WinInput / 各测试 Fake / host_runner 的 mock），一次协议扩展不该把「这个平台会不会
  // 横向滚」变成「所有实现都得改一遍」的编译中断。默认 NotSupported = 该平台没有横向注入，
  // 调用方据此如实上报，而不是静默丢掉。
  virtual Status MouseWheelX(std::int16_t delta) {
    (void)delta;
    return Status::NotSupported;
  }
  // code 是平台无关的 **PC 扫描码（set 1）**，低字节为扫描码、bit 0x0100 为 E0 扩展位
  // （例：A=0x001E、左方向键=0x014B、小键盘回车=0x011C）。编码约定与理由见
  // `docs/contracts.md` §4「输入编码约定」—— 那是唯一权威，本处只做指针。
  // 校验/拆位请用 `nycdesk/media/scancode.hpp` 的 IsValidScanCode / IsExtendedScanCode /
  // ScanCodeByte，**不要**再写 `code & 0xFF` 或 `code & 0xE000` 这类位运算：
  // 0xE04B 是错误写法（把 E0 前缀当高字节），实现必须拒收，不能静默注入成小键盘 4。
  // modifiers 描述**事件发生时**的修饰键状态，平台层只能抬起自己按下的修饰键。
  virtual Status Key(ScanCode code, bool down, Modifiers modifiers) = 0;
  // 注入这条键，**这台机器当前的键盘布局会不会真的产出一个字符**。
  //
  // 为什么需要它：`SendInput` 的返回值只说明「系统收下了这批 INPUT」。死键（在等第二个键）、
  // 无字符键（方向键 / F 键 / 小键盘锁住时的数字键）、以及前台窗口挂着输入法（注入的键进了
  // IME 的组合缓冲，此刻不出 `WM_CHAR`）都会让「收下了」与「产出了字符」分成两件事。
  // 被控端拿它判「这条上屏文本是不是那条按键的重复投递」——判错了要么远端多一个字符，
  // 要么把用户真正打的字吞掉，所以判据必须是这个事实，不能是时间窗口。
  //
  // 默认实现返回 false（= 本平台说不准），这是**有意的方向**：调用方拿到 false 时保留文本
  // 那一份，最坏结果是多一个字符；反过来才会吞掉用户输入。未适配的平台因此与改动前逐字节
  // 一致（去重不发生），不会因为一次接口扩展把一个「能力探测」变成「所有实现都得改」。
  virtual bool KeyProducesCharacter(ScanCode code, Modifiers modifiers) {
    (void)code;
    (void)modifiers;
    return false;
  }
  virtual Status ReleaseAll() = 0;

  // 文本注入（session.text 消费）：把一段**已上屏确定**的 UTF-8 文本注入当前焦点窗口。
  //
  // 为什么不能复用 Key()：扫描码只能表达「某个物理键」，注入结果受被控端键盘布局约束，
  // 物理上无法产生中文等非 ASCII 字符。文本通道必须走平台的原生文本路径
  // （Windows 为 KEYEVENTF_UNICODE 逐 UTF-16 码元），与扫描码是两条不相交的通道。
  //
  // 为什么默认实现返回 NotSupported 而不是纯虚函数：
  //   InputBackend 有多个实现（WinInput / 各测试 Fake / host_runner 的 mock）。
  //   若设为纯虚，一次协议扩展就要同步改所有实现（含测试夹具），
  //   把一个「能力探测」问题变成「编译中断」问题。默认返回 NotSupported 让
  //   未适配的平台显式暴露「不支持文本注入」，调用方据此回退或提示，语义更准确。
  //
  // force = false：常规行为，遵循「不留残留状态」——不改变修饰键、不改剪贴板。
  virtual Status Text(std::string_view utf8) {
    (void)utf8;
    return Status::NotSupported;
  }
};

class MediaEngine {
 public:
  virtual ~MediaEngine() = default;
  virtual Status Init(const MediaConfig& config) = 0;
  virtual Status Start() = 0;
  virtual Status Stop() = 0;
  virtual CaptureBackend& capture() = 0;
  virtual InputBackend& input() = 0;
  // 光标来源（schema_rev 26 的光标通道）；nullptr = 本平台没有只读指针来源。
  //
  // 为什么挂在引擎上而不是另开一个平台导出符号：每个平台只允许导出 CreateMediaEngine
  // 一个符号（四层归属表的硬规则）。宿主壳已经持有 MediaEngine*，多一个虚函数就能拿到它，
  // 而另开工厂函数会让「这个平台的指针能不能单独读」变成第二个 ABI 面。
  // 默认 nullptr 而不是纯虚：测试夹具与其他平台的实现不该因为一次能力扩展而编译中断
  // （与 scaler()/SetCursorBaking 同一条理由）。
  virtual CursorSource* cursor_source() { return nullptr; }

  // 帧缩放后端；nullptr = 本平台没有实现（Linux 目前如此）。
  // 调用方必须如实报"没有缩放"（`video_scale available=0`），不许假装缩了：
  // 弱网下用户看到的仍然是 1080p 的关键帧，而日志里写着 640 —— 这类谎最难查。
  // 给默认实现而不是纯虚：MediaEngine 有多个实现（两个平台 + 各测试夹具），
  // 一次能力扩展不该把"这个平台会不会缩放"变成"所有实现都得改一遍"的编译中断。
  virtual FrameScaler* scaler() { return nullptr; }
  virtual EncoderCaps QueryCaps() const = 0;
  virtual Status RequestKeyframe(KeyframeReason reason) = 0;
  virtual MediaStats Stats() const = 0;
};

// 平台层唯一导出符号。实现分别在 native/win_media 与 native/linux_media（本机 BLOCKED）。
// common 库**不提供**定义：有意如此，避免有人误以为 common 里已经有一个「通用实现」。
Status CreateMediaEngine(MediaEngine** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_INTERFACES_HPP_
