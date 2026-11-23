// 帧分片重组：把 UDP 上乱序/重复/丢失的分片拼回一帧，并明确告诉上层「要不要 NACK /
// 要不要关键帧」。
//
// 关键策略（P0 只做能离线验证的部分，实际重传在 P1 传输层）：
//   * 乱序：按 frag_index 归位，payload 顺序永远是原始顺序，不是到达顺序；
//   * 重复：幂等（不重复计数、不重复拼接）；
//   * frag_total 不一致：同帧内 total 变了说明对端重编码/串帧 —— 直接 Dropped{TotalMismatch} 并要关键帧；
//   * 跨帧跳跃 > frame_gap_drop：说明中间帧全丢，保留旧帧没有意义 —— 丢旧帧 + 要关键帧；
//   * 超时：reassembly_timeout_us 内没收齐就清掉（否则内存被僵尸帧占住）；
//   * TooOld：迟到的旧帧不许顶掉正在重组的新帧。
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
  std::uint16_t max_fragments{64};              // 单帧最大分片数（防对端造超大帧）
  std::uint32_t frame_gap_drop{2};              // 跳跃超过这么多帧就丢旧帧
  std::uint64_t reassembly_timeout_us{120000};  // 120ms 未收齐即超时
};

enum class AssemblyStatus : std::uint8_t {
  Incomplete = 0,
  Complete = 1,
  Dropped = 2,
};

enum class DropReason : std::uint8_t {
  None = 0,
  TooOld = 1,
  Overflow = 2,
  Timeout = 3,
  TotalMismatch = 4,
  NoData = 5,
};

const char* DropReasonName(DropReason reason) noexcept;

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

 private:
  struct Frame {
    std::uint32_t frame_id{0};
    bool keyframe{false};
    std::uint16_t frag_total{0};
    std::uint16_t received{0};
    std::uint64_t open_us{0};
    std::vector<bool> have;
    std::vector<std::vector<std::uint8_t>> parts;
  };

  void RequestKeyframe(std::uint32_t frame_id);
  void ExpireIfStale(std::uint64_t now_us);
  void StartFrame(const protocol::MediaHeader& header, std::uint64_t now_us);
  std::uint64_t NackIntervalUs() const;

  AssemblerConfig config_;
  Clock& clock_;
  std::optional<Frame> current_;
  std::optional<AssembledFrame> ready_;
  std::optional<std::uint32_t> pending_keyframe_;
  std::uint64_t next_nack_us_{0};
  DropReason last_reset_reason_{DropReason::None};
  // 记住已交付的最大 frame_id：帧已拼完但还有分片迟到时，必须能判 TooOld 而不是
  // 把它当成「新帧」重新拼一遍（否则同一帧会被交付两次，上层花屏）。
  std::uint32_t last_completed_frame_id_{0};
  bool has_completed_{false};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_FRAME_ASSEMBLER_HPP_
