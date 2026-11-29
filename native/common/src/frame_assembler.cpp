// 帧分片重组实现。

#include "nycdesk/common/frame_assembler.hpp"

#include <algorithm>

namespace nycdesk {
namespace {

// MediaFlags 里 Keyframe 是第 0 位（顺序由 protocol.toml 决定，不在这里写死数值语义）。
bool IsKeyframe(std::uint16_t flags) noexcept {
  const auto bit = static_cast<std::uint16_t>(1u << static_cast<std::uint16_t>(protocol::MediaFlags::Keyframe));
  return (flags & bit) != 0;
}

AssemblyResult MakeDropped(std::uint32_t frame_id, bool keyframe, DropReason reason) {
  AssemblyResult result;
  result.status = AssemblyStatus::Dropped;
  result.frame_id = frame_id;
  result.keyframe = keyframe;
  result.reason = reason;
  return result;
}

}  // namespace

const char* DropReasonName(DropReason reason) noexcept {
  switch (reason) {
    case DropReason::None:
      return "None";
    case DropReason::TooOld:
      return "TooOld";
    case DropReason::Overflow:
      return "Overflow";
    case DropReason::Timeout:
      return "Timeout";
    case DropReason::TotalMismatch:
      return "TotalMismatch";
    case DropReason::NoData:
      return "NoData";
    case DropReason::UnknownStream:
      return "UnknownStream";
  }
  return "Unknown";
}

FrameAssembler::FrameAssembler(AssemblerConfig config, Clock& clock) : config_(config), clock_(clock) {}

std::uint64_t FrameAssembler::NackIntervalUs() const {
  const std::uint64_t quarter = config_.idle_timeout_us / 4u;
  return quarter == 0 ? 1u : quarter;
}

void FrameAssembler::RequestKeyframe(std::uint32_t frame_id) {
  if (!pending_keyframe_.has_value()) {
    pending_keyframe_ = frame_id;
  }
}

void FrameAssembler::ExpireIfStale(std::uint64_t now_us) {
  if (!current_.has_value()) {
    return;
  }
  if (now_us < current_->open_us || now_us < current_->last_progress_us) {
    return;  // 时钟被外部重置（FakeClock SetUs）时不误判超时
  }
  // 两条判据：**静默**（同一帧两片之间多久没动静）或**绝对寿命**（从首片算起）。
  // 只看寿命会把慢链路的大关键帧全部判死（169KB / 141 片要 0.5~1.5s）；只看静默挡不住
  // 「刚好不超时地挤牙膏」的对端 —— 它会永远卡在最后一两片，内存常驻。
  const std::uint64_t idle_us = now_us - current_->last_progress_us;
  const std::uint64_t age_us = now_us - current_->open_us;
  if (idle_us < config_.idle_timeout_us && age_us < config_.max_frame_age_us) {
    return;
  }
  RequestKeyframe(current_->frame_id);
  ++drop_counters_.timeout;
  current_.reset();
}

std::uint64_t FrameAssembler::HeldBytes() const noexcept {
  std::uint64_t held = ready_.has_value() ? static_cast<std::uint64_t>(ready_->payload.size()) : 0u;
  if (current_.has_value()) {
    held += current_->bytes;
  }
  return held;
}

// 在飞预算：手上最多两帧（ready_ 已拼好未取走、current_ 正在拼）。超了丢**最旧**的
// —— ready_ 比 current_ 旧，先丢它；还装不下就丢 current_ 并要关键帧。
// 为什么丢最旧而不是拒新的：新帧才是用户正在看的画面，留旧帧只会让画面更落后。
void FrameAssembler::EnforceBudget() {
  for (;;) {
    if (HeldBytes() <= config_.max_in_flight_bytes) {
      return;
    }
    ++drop_counters_.overflow;
    if (ready_.has_value()) {
      ready_.reset();
      continue;
    }
    if (!current_.has_value()) {
      return;
    }
    RequestKeyframe(current_->frame_id);
    current_.reset();
  }
}

void FrameAssembler::StartFrame(const protocol::MediaHeader& header, std::uint64_t now_us) {
  Frame frame;
  frame.frame_id = header.frame_id;
  frame.keyframe = IsKeyframe(header.flags);
  frame.frag_total = header.frag_total;
  frame.received = 0;
  frame.open_us = now_us;
  frame.last_progress_us = now_us;
  frame.have.assign(header.frag_total, false);
  frame.parts.assign(header.frag_total, std::vector<std::uint8_t>{});
  current_ = std::move(frame);
  next_nack_us_ = now_us + NackIntervalUs();
}

AssemblyResult FrameAssembler::OnPacket(const protocol::MediaHeader& header, ByteSpan payload) {
  const std::uint64_t now_us = clock_.NowUs();
  const bool keyframe = IsKeyframe(header.flags);

  // 先结算超时，避免僵尸帧继续吃内存/干扰后续判定。
  ExpireIfStale(now_us);

  if (payload.data == nullptr || payload.size == 0) {
    return MakeDropped(header.frame_id, keyframe, DropReason::NoData);
  }
  // 未知流：协议只定义 0/1（host→client）与 2（client→host）。放它进组帧状态，
  // 会让会话层为一个乱发的流号建出独立组帧器 —— 先拒，并把计数交给诊断行。
  if (header.stream_id > config_.max_known_stream_id) {
    ++drop_counters_.stream;
    return MakeDropped(header.frame_id, keyframe, DropReason::UnknownStream);
  }
  if (header.frag_total == 0 || header.frag_index >= header.frag_total) {
    return MakeDropped(header.frame_id, keyframe, DropReason::NoData);
  }
  if (header.frag_total > config_.max_fragments) {
    RequestKeyframe(header.frame_id);
    ++drop_counters_.overflow;
    return MakeDropped(header.frame_id, keyframe, DropReason::Overflow);
  }

  // 迟到的旧帧不许顶掉正在重组的新帧；已交付帧的迟到分片也不许重新拼一遍。
  if (current_.has_value() && header.frame_id < current_->frame_id) {
    return MakeDropped(header.frame_id, keyframe, DropReason::TooOld);
  }
  if (!current_.has_value() && has_completed_ && header.frame_id <= last_completed_frame_id_) {
    return MakeDropped(header.frame_id, keyframe, DropReason::TooOld);
  }

  // 新帧开始：必要时先把旧帧判掉。
  if (!current_.has_value() || header.frame_id > current_->frame_id) {
    if (current_.has_value()) {
      const std::uint32_t gap = header.frame_id - current_->frame_id;
      // 小跳跃（<= frame_gap_drop）当作可容忍的丢帧：旧帧丢掉了，但不强制关键帧；
      // 大跳跃说明链路断了很久，必须立刻要关键帧，否则对端会一直发 P 帧、画面永远不恢复。
      if (gap > config_.frame_gap_drop) {
        RequestKeyframe(header.frame_id);
      }
      current_.reset();
    } else if (has_completed_ && header.frame_id > last_completed_frame_id_) {
      // 整帧丢失：上一帧是**收齐交付**的，中间几帧一个分片都没到，所以没有「未收齐的帧」
      // 可供上面那段比较跳跃。跳过这个分支的后果是「每帧都收齐、中间整帧全丢」这条最常见
      // 的丢包形态永远不请求关键帧 —— 对端继续发引用丢失帧的 P 帧，画面永久花屏，
      // 而 dropped 计数也不涨（没有丢片可记）。
      // 口径与上一分支一致：比较的是 frame_id 差，不是「跳过了几帧」。
      if (header.frame_id - last_completed_frame_id_ > config_.frame_gap_drop) {
        RequestKeyframe(header.frame_id);
      }
    }
    StartFrame(header, now_us);
  }

  // 同一帧内 total 变了：对端串帧/重编码，当前帧不可信。
  if (header.frag_total != current_->frag_total) {
    RequestKeyframe(header.frame_id);
    ++drop_counters_.mismatch;
    current_.reset();
    return MakeDropped(header.frame_id, keyframe, DropReason::TotalMismatch);
  }

  // 收到分片就说明「对端还在为这一帧送数据」，重复分片也算 —— 静默超时判的是
  // 对端还动不动，不是「有没有新片」。
  current_->last_progress_us = now_us;

  // 重复分片：幂等返回 Incomplete（不重复计数、不重复拼接）。
  if (current_->have[header.frag_index]) {
    AssemblyResult duplicate;
    duplicate.status = AssemblyStatus::Incomplete;
    duplicate.frame_id = header.frame_id;
    duplicate.keyframe = current_->keyframe;
    return duplicate;
  }

  current_->parts[header.frag_index].assign(payload.data, payload.data + payload.size);
  current_->have[header.frag_index] = true;
  current_->bytes += payload.size;
  ++current_->received;

  // 单帧字节预算：真实关键帧 169KB 离 2MiB 有 12 倍余量，走到这里说明对端造了一帧
  // 不该存在的东西（或调用方把上限压小了），整帧丢并要关键帧。
  if (current_->bytes > config_.max_frame_bytes) {
    RequestKeyframe(current_->frame_id);
    ++drop_counters_.overflow;
    current_.reset();
    return MakeDropped(header.frame_id, keyframe, DropReason::Overflow);
  }

  if (current_->received < current_->frag_total) {
    EnforceBudget();
    if (!current_.has_value()) {
      return MakeDropped(header.frame_id, keyframe, DropReason::Overflow);  // 已在 EnforceBudget 计数
    }
    AssemblyResult partial;
    partial.status = AssemblyStatus::Incomplete;
    partial.frame_id = header.frame_id;
    partial.keyframe = current_->keyframe;
    return partial;
  }

  // 收齐：按 index 顺序拼接（不是到达顺序）。
  AssembledFrame assembled;
  assembled.frame_id = current_->frame_id;
  assembled.keyframe = current_->keyframe;
  std::size_t total_bytes = 0;
  for (const std::vector<std::uint8_t>& part : current_->parts) {
    total_bytes += part.size();
  }
  assembled.payload.reserve(total_bytes);
  for (const std::vector<std::uint8_t>& part : current_->parts) {
    assembled.payload.insert(assembled.payload.end(), part.begin(), part.end());
  }

  AssemblyResult result;
  result.status = AssemblyStatus::Complete;
  result.frame_id = assembled.frame_id;
  result.keyframe = assembled.keyframe;
  last_completed_frame_id_ = assembled.frame_id;
  has_completed_ = true;
  ready_ = std::move(assembled);
  current_.reset();
  EnforceBudget();
  return result;
}

std::optional<std::vector<std::uint16_t>> FrameAssembler::PollNack(std::uint64_t now_us) {
  ExpireIfStale(now_us);
  if (!current_.has_value()) {
    return std::nullopt;
  }
  if (now_us < next_nack_us_) {
    return std::nullopt;  // 限速：同一帧不要每帧都 NACK
  }
  std::vector<std::uint16_t> missing;
  for (std::uint16_t index = 0; index < current_->frag_total; ++index) {
    if (!current_->have[index]) {
      missing.push_back(index);
    }
  }
  if (missing.empty()) {
    return std::nullopt;
  }
  next_nack_us_ = now_us + NackIntervalUs();
  return missing;
}

std::optional<std::uint32_t> FrameAssembler::PollKeyframeRequest() {
  if (!pending_keyframe_.has_value()) {
    return std::nullopt;
  }
  const std::uint32_t frame_id = *pending_keyframe_;
  pending_keyframe_.reset();
  return frame_id;
}

std::optional<AssembledFrame> FrameAssembler::TakeFrame() {
  if (!ready_.has_value()) {
    return std::nullopt;
  }
  AssembledFrame frame = std::move(*ready_);
  ready_.reset();
  return frame;
}

void FrameAssembler::Reset(DropReason reason) {
  current_.reset();
  ready_.reset();
  next_nack_us_ = 0;
  last_reset_reason_ = reason;
  has_completed_ = false;
  last_completed_frame_id_ = 0;
  if (reason != DropReason::None) {
    pending_keyframe_ = 0;  // 0 = 没有具体帧号，只表达「立刻要关键帧」
  }
}

}  // namespace nycdesk
