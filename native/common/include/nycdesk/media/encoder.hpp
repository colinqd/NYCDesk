// 视频编码器接口（P1 契约 v2-P1，additive：不动 interfaces.hpp 的 v1 三件套）。
//
// 分层纪律（决策 D5/D6）：
//   * **接口在 common**，平台实现各一份（P1 只有 Windows 的 MF 软件 MFT）；
//   * 码率/关键帧策略、丢帧与重发由上层决定，本接口只做「喂 BGRA、取 Annex-B 包」；
//   * 本接口不暴露任何 COM/MFT/DXGI 句柄，上层只能看到 POD 与本类。
//
// 线程与生命周期语义（实现必须逐条满足，否则上层队列会出悬垂/静默丢帧）：
//   * 一个 VideoEncoder 实例**不是线程安全的**：Encode / TakePacket / Configure 必须由同一线程串行调用。
//   * Encode 与 TakePacket 都是**非阻塞**的：
//       - Encode 在 MFT 输入队列满时返回 Status::Busy，调用方应先 TakePacket 排空再重试同一帧；
//       - TakePacket 在暂无输出时返回 Status::NotFound（「现在没有」不是错误）。
//   * TakePacket 返回的 EncodedPacket.data 指向**编码器内部缓冲**，只保证在**下一次 Encode 调用之前**
//     有效（下一次 Encode 可能复用该缓冲）。需要跨帧保留时必须自行拷贝。
//   * Configure 是**幂等**的：相同参数重复调用返回 Ok 且不重配 MFT；参数变化会重配（可能丢弃
//     尚未取出的输出）。Configure 之前调用 Encode/TakePacket 返回 Status::Internal。
//   * 关键帧**必须**携带 SPS/PPS（Annex-B 前置）：has_sps_pps 如实反映最终包内容，不允许「猜测 true」。
//     对 MF 输出类型的 `MF_MT_MPEG_SEQUENCE_HEADER` 的读取与前置规则见 encoder_mf.cpp 的注释。
//   * Shutdown 幂等；Shutdown 后除 Shutdown 外所有方法返回 Status::Internal，可安全重复 Shutdown。
//
// 输入约定：BGRA8（字节序 B,G,R,A），stride 为**字节数**且 >= width*4；实现只读，不持有调用方缓冲。
// 输出约定：Annex-B（00 00 01 / 00 00 00 01 起始码），每包可能含多个 NAL；VCL 类型为 1 或 5（IDR）。

#ifndef NYCDESK_MEDIA_ENCODER_HPP_
#define NYCDESK_MEDIA_ENCODER_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace media {

// 编码器实现种类。当前有生产者的是 MfSoftware（Windows MF 软件 MFT）、MfHardware（MF 枚举
// 出来的硬编）与 OpenH264（Linux OpenH264 库）；Nvenc / Amf / Qsv / Vaapi 是**保留值，
// 无生产者**（没有厂商 SDK 直连实现，也没有任何代码会产出它们）。
//
// 每个值都要对得起自己的名字：MfSoftware 是 Windows Media Foundation 的软件 MFT，
// OpenH264 是 Linux 侧的 OpenH264 库。品牌名会进日志与指标，运维照着它去查组件 ——
// 拿 mf_* 指代 Linux 的编码器等于让人去查一个本机不存在的组件（NYCD-47）。
// MfHardware 是 Media Foundation 报上来的硬件 MFT（厂商驱动挂进 MF 的那种）。它和 Nvenc/Amf/Qsv
// 的区别是「谁选的」：那三个是厂商 SDK 直连（当前未实现，仅保留枚举值），MfHardware 是 MF
// 枚举出来的硬编，能力要靠探测。
// 数值一旦发出去就是历史（日志/指标里存过），所以新值只许**追加在末尾**：
// 插在中间会让已经落盘的 encoder=5 从 vaapi 变成别的东西（caps_policy_test 钉住了这一点）。
enum class EncoderKind : std::uint8_t {
  None,
  MfSoftware,
  Nvenc,    // 保留值，无生产者
  Amf,      // 保留值，无生产者
  Qsv,      // 保留值，无生产者
  Vaapi,    // 保留值，无生产者（数值 5 被 caps_policy_test 钉住）
  OpenH264,
  MfHardware
};

// 日志/指标里的编码器品牌名。这是**唯一**一份名字表：平台层只报 EncoderKind，名字在这里拼。
// 为什么必须只有一份：两份名字表迟早有一份是旧的，而错的品牌名比没有品牌名更贵。
inline const char* EncoderKindName(EncoderKind kind) noexcept {
  switch (kind) {
    case EncoderKind::MfSoftware:
      return "mf_software";
    case EncoderKind::MfHardware:
      return "mf_hardware";
    case EncoderKind::Nvenc:
      return "nvenc";
    case EncoderKind::Amf:
      return "amf";
    case EncoderKind::Qsv:
      return "qsv";
    case EncoderKind::Vaapi:
      return "vaapi";
    case EncoderKind::OpenH264:
      return "openh264";
    case EncoderKind::None:
      break;
  }
  return "none";
}

struct EncoderConfig {
  std::uint16_t width{1920}, height{1080}, fps{30};
  std::uint32_t target_bitrate_kbps{8000}, max_bitrate_kbps{12000};
  std::uint8_t keyframe_interval{60};
  protocol::Chroma chroma{protocol::Chroma::Yuv420};
  protocol::Codec codec{protocol::Codec::H264};
  // 编码器选择的两个旋钮，语义必须分开：
  //   prefer_hardware = 「优先硬编」（拿不到就退回软编，这是 --encoder auto）
  //   require_hardware = 「必须是硬编」（拿不到就报错，这是 --encoder mf_hardware）
  // 合成一个布尔会让"用户明确要硬编"和"试试看"变成同一条路，失败时一个该报错、一个该回退。
  bool prefer_hardware{false};
  bool require_hardware{false};
};

// 配置合法性（P1 只交付 H.264 + 4:2:0）。放在 common 的策略层，
// 平台实现直接调用它，避免平台文件里出现 profile 派生字面量（boundary 规则 5）。
inline Status ValidateEncoderConfig(const EncoderConfig& config) {
  if (config.width < 2 || config.height < 2 || config.fps == 0 ||
      config.keyframe_interval == 0 || config.target_bitrate_kbps == 0) {
    return Status::InvalidArgument;
  }
  if (config.codec != protocol::Codec::H264 || config.chroma != protocol::Chroma::Yuv420) {
    return Status::NotSupported;
  }
  return Status::Ok;
}

// 用平台报回来的**真实**能力（MediaEngine::QueryCaps 的 EncoderCaps）判定一次
// session.config 请求能不能满足；不能满足时返回 NotSupported，会话层据此回
// CAPABILITY_UNSUPPORTED。
//
// 为什么这条判据在 common 而不在平台层：它比的是「协议里的请求 vs 能力位」，是纯逻辑。
// 三个平台各写一份必然漂移（典型事故：Windows 拒绝 H.265、Linux 接受，客户端看到的是
// 「同一台机器有时能连有时不能」）。平台层只负责把 caps 填成真值，判据只有这一份。
//
// 为什么 caps 全零时一律拒绝：QueryCaps 报 0/false 有两种含义——「探测失败」与
// 「确实什么都没有」。两者都**不能**解释成「无上限/全支持」。猜错的代价是上层把
// 4K/H.265 当成可用，然后在编码器创建那一跳才失败，错误点离原因很远。
inline Status ValidateConfigAgainstCaps(const EncoderCaps& caps, const protocol::Config& request) {
  if (caps.max_width == 0 || caps.max_height == 0) {
    return Status::NotSupported;  // 能力未知：不猜
  }
  bool codec_supported = false;
  switch (request.codec) {
    case protocol::Codec::H264:
      codec_supported = caps.h264;
      break;
    case protocol::Codec::H265:
      codec_supported = caps.h265;
      break;
    case protocol::Codec::Av1:
      codec_supported = caps.av1;
      break;
    case protocol::Codec::Raw:
      codec_supported = false;  // 本交付没有裸流编码器（与 ValidateEncoderConfig 同口径）
      break;
  }
  if (!codec_supported) {
    return Status::NotSupported;
  }
  if (request.chroma == protocol::Chroma::Yuv444) {
    return Status::NotSupported;
  }
  if (request.max_width > caps.max_width || request.max_height > caps.max_height) {
    return Status::NotSupported;
  }
  return Status::Ok;
}

// 一个 Annex-B 编码包（可能聚合多个 NAL）。
// 指针借用语义见文件头的 TakePacket 说明。
struct EncodedPacket {
  const std::uint8_t* data{nullptr};  // 编码器内部缓冲，下一次 Encode 前有效
  std::size_t size{0};
  bool keyframe{false};         // 含 IDR（NAL type 5）或 MFT 标记 CleanPoint
  std::uint64_t pts_us{0};      // 与送入 Encode 的时间戳一致
  // 自增序号（0 起），用于对账「喂进去的帧都出来了」。
  // 契约：**同一实例内单调递增，跨实例允许从 0 重来** —— 改分辨率/故障恢复会新建实例，
  // 新实例的号回到 0；会话层会用 frame_id_base 把它映射成线上续号（见 host_runner.cpp），
  // 任何"按序号判过期"的消费者都只能看线上号。
  std::uint32_t frame_id{0};
  std::uint8_t nals{0};         // 本包内 Annex-B 起始码个数
  bool has_sps_pps{false};      // 关键帧必须 true
};

class VideoEncoder {
 public:
  virtual ~VideoEncoder() = default;

  // 配置（可重入、幂等）。宽度/高度为奇数时实现向下取偶（与 color_convert 同规则），
  // 有效尺寸以 caps() / 实际输出为准。
  virtual Status Configure(const EncoderConfig& config) = 0;

  // 送入一帧 BGRA8。非阻塞；输入队列满返回 Status::Busy，参数非法返回 InvalidArgument。
  virtual Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) = 0;

  // 取一个已编码包。非阻塞；暂无输出返回 Status::NotFound。
  virtual Status TakePacket(EncodedPacket* out) = 0;

  // 运行中改目标码率。MF H.264 只能通过**重设输出类型**改码率，因此本调用可能触发
  // 一次微重配并请求关键帧（实现注释里说明）。失败返回具体 Status，不静默忽略。
  virtual Status SetTargetBitrate(std::uint32_t kbps) = 0;

  // 请求下一帧为关键帧。实现不支持时返回 Status::NotFound（caps() 不谎报能力）。
  virtual Status RequestKeyframe() = 0;

  // 本实现是哪种编码器（品牌真名）。为什么由编码器自己回答、而不是让调用方按平台写死：
  // 同一次构建里只有它知道自己链接的是 Media Foundation 还是 OpenH264，调用方那份字面量
  // 迟早与实现脱节（NYCD-47：Linux 的 host_state 一直打 encoder=mf_software）。
  // 默认 None = 「不声明」，不冒充任何品牌 —— 猜一个品牌名比留空更有害。
  virtual EncoderKind kind() const { return EncoderKind::None; }

  virtual EncoderCaps caps() const = 0;

  // 幂等释放。调用后实例仍可析构。
  virtual void Shutdown() = 0;

  // 后台是否还有一帧在编（异步包装用；同步实现恒 false）。宿主泵据此跳过本拍采集，
  // 而不是把第二帧塞进 Busy 的编码器再等 5×1ms —— 那 5ms 正是会话循环被拖慢的来源。
  virtual bool busy() const { return false; }
};

// 平台实现入口（P1：native/win_media/encoder_mf.cpp）。失败时 *out 保持 nullptr。
Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out);

// 把本机可用的编码器候选逐行打到 stdout（`encoder_cap name=… hardware=… gop_ctl=…`）。
// 为什么在平台层实现、由公共头声明：能回答"本机有哪些编码器"的只有 OS API，
// 但打日志的时机（启动时、--print-caps）是壳层的事。平台层只负责把探测结果说真话，
// 探测不到的字段一律不写，不猜。
void LogEncoderCandidates();

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_ENCODER_HPP_
