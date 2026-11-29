// 帧分片重组：把 UDP 上乱序/重复/丢失的分片拼回一帧，并明确告诉上层「要不要 NACK /
// 要不要关键帧」。
//
// 关键策略（P0 只做能离线验证的部分，实际重传在 P1 传输层）：
//   * 乱序：按 frag_index 归位，payload 顺序永远是原始顺序，不是到达顺序；
//   * 重复：幂等（不重复计数、不重复拼接）；
//   * frag_total 不一致：同帧内 total 变了说明对端重编码/串帧 —— 直接 Dropped{TotalMismatch} 并要关键帧；
//   * 跨帧跳跃 > frame_gap_drop：说明中间帧全丢，保留旧帧没有意义 —— 丢旧帧 + 要关键帧；
//   * 超时：判据是**同一帧两片之间的静默**，不是「本帧活了多久」（见 AssemblerConfig::idle_timeout_us），
//     另有一条绝对寿命上限兜住「刚好不超时地挤牙膏」的对端；
//   * 上限：分片数上限由单帧字节上限**推导**（AssemblerConfig::max_fragments），
//     在飞字节超预算时丢最旧的那一帧（见 frame_assembler.cpp 的 EnforceBudget）；
//   * 未知流：stream_id 超出协议定义的流号，直接丢弃并计数 —— 否则一个乱发流号的对端
//     会在会话层造出无数组帧器；
//   * TooOld：迟到的旧帧不许顶掉正在重组的新帧；
//   * 丢弃按四类**累计计数**（AssemblyDropCounters），供诊断行直接读，不靠翻日志。
//
// 时间一律由注入的 Clock 提供，测试用 FakeClock 精确推进。

#ifndef NYCDESK_COMMON_FRAME_ASSEMBLER_HPP_
#define NYCDESK_COMMON_FRAME_ASSEMBLER_HPP_

#include <cstdint>
#include <optional>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {

struct AssemblerConfig {
  // 单帧字节上限：真实桌面 1080p 关键帧**实测 169KB / 141 片**（NYCD-61 2026-11-29 抓包），
  // 8Mbps、2s GOP 的理论上限约 2MB，取 2MiB —— 是真实关键帧的 12 倍，仍是防超大帧的硬边界。
  std::uint32_t max_frame_bytes{2u * 1024u * 1024u};

  // 单帧分片数上限**由帧长上限推导**，而不是写一个与真实帧长脱钩的魔数：
  // 2MiB / 1200B（protocol::kMaxFragmentPayload，发送端就按这个切片）= 1748 片，
  // 141 片的真实关键帧有 12 倍余量。保留成独立字段只为让调用方/测试能把上限压小。
  // 历史：这里曾是写死的 64（76.8KB），141 片的关键帧会被整帧判 Overflow。
  std::uint16_t max_fragments{
      static_cast<std::uint16_t>((max_frame_bytes + protocol::kMaxFragmentPayload - 1u) /
                                 protocol::kMaxFragmentPayload)};

  std::uint32_t frame_gap_drop{2};  // 跳跃超过这么多帧就丢旧帧

  // 同一帧两片之间允许的最大静默。判据必须是**观测事实**（还在不在收），不是对本帧
  // 能收多快的猜测：120ms 是局域网口径（同机/千兆）；公网/4G + 反向隧道上一个 169KB
  // 关键帧要 0.5~1.5s 才收齐，按帧龄判会把**每一个关键帧**都丢掉 —— 上层永远等不到
  // 关键帧，画面永久停在「等待远端 H.264 画面」（Android 侧 2026-11-29 现场就是这个症状）。
  std::uint64_t idle_timeout_us{120000};

  // 绝对寿命上限：兜住「刚好不超时地挤牙膏」的对端（每片都差一点超时 → 永远拼不完、
  // 内存常驻）。5s = 141 片真实关键帧（约 1.1s）的 4 倍余量。
  std::uint64_t max_frame_age_us{5000000};

  // 在飞字节预算：组帧器手上最多两帧 —— 已拼好但上层还没取走的 ready_ 与正在拼的
  // current_，所以预算就是两倍帧上限。超了丢最旧的（EnforceBudget）。
  // 这道闸只兜「上层长期不取帧」的意外，正常路径永远碰不到。
  std::uint32_t max_in_flight_bytes{2u * max_frame_bytes};

  // 已知媒体流的序号上限：协议只定义 0/1（host→client）与 2（client→host），见
  // session/peer_session.hpp:40。更大的 stream_id 属于未知流，丢弃并计数。
  std::uint8_t max_known_stream_id{2};
};

enum class AssemblyStatus : std::uint8_t {
  Incomplete = 0,
  Complete = 1,
  Dropped = 2,
};

enum class DropReason : std::uint8_t {
  None = 0,
  TooOld = 1,
  Overflow = 2,      // 分片数 / 单帧字节 / 在飞字节超上限
  Timeout = 3,       // 静默超时或绝对寿命到期
  TotalMismatch = 4, // 错片：同帧 frag_total 突变
  NoData = 5,
  UnknownStream = 6, // 未知流：stream_id 不在协议定义的范围内
};

const char* DropReasonName(DropReason reason) noexcept;

// 四类丢弃的**累计**计数，供上层诊断行直接读（不靠翻日志）：
//   overflow 超上限 · timeout 静默/寿命到期 · mismatch 错片 · stream 未知流。
// 为什么不合并成一个 dropped：上层必须能一眼分清「链路把片丢了」还是「我们拒收了」——
// 前者该降码率/等关键帧，后者说明对端或配置有问题，处置方向完全不同。
// DropReason 描述**一次**丢弃的结论，这里按类累计，两者用途不同，故并存。
struct AssemblyDropCounters {
  std::uint64_t overflow{0};
  std::uint64_t timeout{0};
  std::uint64_t mismatch{0};
  std::uint64_t stream{0};
};

struct AssemblyResult {
  AssemblyStatus status{AssemblyStatus::Incomplete};
  std::uint32_t frame_id{0};
  bool keyframe{false};
  DropReason reason{DropReason::None};
};

struct AssembledFrame {
  std::uint32_t frame_id{0};
  bool keyframe{false};
  std::vector<std::uint8_t> payload;
};

class FrameAssembler {
 public:
  explicit FrameAssembler(AssemblerConfig config, Clock& clock);

  AssemblyResult OnPacket(const protocol::MediaHeader& header, ByteSpan payload);

  // 缺片列表（同一帧内按 index 升序）；无需 NACK 时返回 nullopt。
  std::optional<std::vector<std::uint16_t>> PollNack(std::uint64_t now_us);

  // 上层应请求关键帧时返回 frame_id（随后清空）。
  std::optional<std::uint32_t> PollKeyframeRequest();

  // 取走已拼好的完整帧；没有则 nullopt。
  std::optional<AssembledFrame> TakeFrame();

  // 外部重置（会话重连 / 切换显示器）。非 None 的原因会触发一次关键帧请求。
  void Reset(DropReason reason);

  DropReason last_reset_reason() const noexcept { return last_reset_reason_; }
  bool has_open_frame() const noexcept { return current_.has_value(); }

  // 生命周期内累计的四类丢弃次数（Reset 不清零：这是诊断量，不是会话状态）。
  const AssemblyDropCounters& drop_counters() const noexcept { return drop_counters_; }

 private:
  struct Frame {
    std::uint32_t frame_id{0};
    bool keyframe{false};
    std::uint16_t frag_total{0};
    std::uint16_t received{0};
    std::uint64_t open_us{0};
    std::uint64_t last_progress_us{0};  // 最近一次收到该帧分片的时刻（静默超时按它算）
    std::uint64_t bytes{0};             // 已收分片的累计字节（单帧字节预算按它算）
    std::vector<bool> have;
    std::vector<std::vector<std::uint8_t>> parts;
  };

  void RequestKeyframe(std::uint32_t frame_id);
  void ExpireIfStale(std::uint64_t now_us);
  void StartFrame(const protocol::MediaHeader& header, std::uint64_t now_us);
  void EnforceBudget();
  std::uint64_t HeldBytes() const noexcept;
  std::uint64_t NackIntervalUs() const;

  AssemblerConfig config_;
  Clock& clock_;
  std::optional<Frame> current_;
  std::optional<AssembledFrame> ready_;
  std::optional<std::uint32_t> pending_keyframe_;
  std::uint64_t next_nack_us_{0};
  DropReason last_reset_reason_{DropReason::None};
  AssemblyDropCounters drop_counters_;
  // 记住已交付的最大 frame_id：帧已拼完但还有分片迟到时，必须能判 TooOld 而不是
  // 把它当成「新帧」重新拼一遍（否则同一帧会被交付两次，上层花屏）。
  std::uint32_t last_completed_frame_id_{0};
  bool has_completed_{false};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_FRAME_ASSEMBLER_HPP_
