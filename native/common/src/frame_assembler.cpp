// 帧分片重组实现。
//
// 多流（schema_rev 21 起 stream_id 1 = 摄像头）：每路流一份独立状态。桌面与摄像头共用
// 一条通道、帧交错到达，任何「最近一帧」式的单槽状态都会让两路互相当成串帧。
// 流号是协议的封闭小整数，所以状态是数组而不是 map —— 也是「未知流」在入口一次判掉的落点。

#include "nycdesk/common/frame_assembler.hpp"

#include <algorithm>

namespace nycdesk {
namespace {

// MediaFlags 里 Keyframe 是第 0 位（顺序由 protocol.toml 决定，不在这里写死数值语义）。
bool IsKeyframe(std::uint16_t flags) noexcept {
  const auto bit = static_cast<std::uint16_t>(1u << static_cast<std::uint16_t>(protocol::MediaFlags::Keyframe));
  return (flags & bit) != 0;
}

AssemblyResult MakeDropped(std::uint8_t stream_id, std::uint32_t frame_id, bool keyframe,
                          DropReason reason) {
  AssemblyResult result;
  result.status = AssemblyStatus::Dropped;
  result.stream_id = stream_id;
  result.frame_id = frame_id;
  result.keyframe = keyframe;
  result.reason = reason;
  return result;
}

// 四类丢弃各自搬进一份账本。传 nullptr 表示这次丢弃没有归属（未知流）。
void BumpDrop(AssemblyDropCounters* counters, DropReason reason) noexcept {
  if (counters == nullptr) {
    return;
  }
  switch (reason) {
    case DropReason::Overflow:
      ++counters->overflow;
      break;
    case DropReason::Timeout:
      ++counters->timeout;
      break;
    case DropReason::TotalMismatch:
      ++counters->mismatch;
      break;
    case DropReason::UnknownStream:
      ++counters->stream;
      break;
    default:
      break;
  }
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

FrameAssembler::FrameAssembler(AssemblerConfig config, Clock& clock) : config_(config), clock_(clock) {
  // 流号上限同时是状态数组大小的上限。夹到 255 是因为 stream_id 是 u8，一个被污染的上限
  // 不该让本对象分配 4 万个状态槽；超过 255 的部分本来就不可能出现在线上。
  const std::size_t streams =
      static_cast<std::size_t>(std::min<std::uint8_t>(config_.max_known_stream_id, 255)) + 1u;
  streams_.resize(streams);
}

std::uint64_t FrameAssembler::NackIntervalUs() const {
  const std::uint64_t quarter = config_.idle_timeout_us / 4u;
  return quarter == 0 ? 1u : quarter;
}

void FrameAssembler::RequestKeyframe(std::uint8_t stream_id, std::uint32_t frame_id) {
  // 同一路只保留一条待发请求：请求是「要一个 IDR」这个状态，不是事件流水。
  // 不同路各自保留 —— 摄像头断参考链时把桌面流的请求合并掉，会让摄像头永远等不到 IDR。
  for (const KeyframeRequest& pending : pending_keyframes_) {
    if (pending.stream_id == stream_id) {
      return;
    }
  }
  pending_keyframes_.push_back(KeyframeRequest{stream_id, frame_id});
}

bool FrameAssembler::HasOpenFrame() const noexcept {
  for (const StreamState& stream : streams_) {
    if (stream.current.has_value()) {
      return true;
    }
  }
  return false;
}

void FrameAssembler::ExpireIfStale(std::uint64_t now_us) {
  for (std::size_t index = 0; index < streams_.size(); ++index) {
    StreamState& stream = streams_[index];
    if (!stream.current.has_value()) {
      continue;
    }
    Frame& current = *stream.current;
    if (now_us < current.open_us || now_us < current.last_progress_us) {
      continue;  // 时钟被外部重置（FakeClock SetUs）时不误判超时
    }
    // 两条判据：**静默**（同一帧两片之间多久没动静）或**绝对寿命**（从首片算起）。
    // 只看寿命会把慢链路的大关键帧全部判死（169KB / 141 片要 0.5~1.5s）；只看静默挡不住
    // 「刚好不超时地挤牙膏」的对端 —— 它会永远卡在最后一两片，内存常驻。
    const std::uint64_t idle_us = now_us - current.last_progress_us;
    const std::uint64_t age_us = now_us - current.open_us;
    if (idle_us < config_.idle_timeout_us && age_us < config_.max_frame_age_us) {
      continue;
    }
    RequestKeyframe(static_cast<std::uint8_t>(index), current.frame_id);
    RecordDrop(DropReason::Timeout, &stream);
    stream.current.reset();
  }
}

std::uint64_t FrameAssembler::HeldBytes() const noexcept {
  std::uint64_t held = 0;
  for (const AssembledFrame& frame : ready_) {
    held += static_cast<std::uint64_t>(frame.payload.size());
  }
  for (const StreamState& stream : streams_) {
    if (stream.current.has_value()) {
      held += stream.current->bytes;
    }
  }
  return held;
}

// 在飞预算：手上最多「每路一帧已拼好未取走 + 每路一帧正在拼」，超了丢**最旧**的
// —— ready_ 比 current 旧，先丢它；还装不下就丢最早打开的那一路 current 并要关键帧。
// 为什么丢最旧而不是拒新的：新帧才是用户正在看的画面，留旧帧只会让画面更落后。
void FrameAssembler::EnforceBudget() {
  for (;;) {
    if (HeldBytes() <= config_.max_in_flight_bytes) {
      return;
    }
    if (!ready_.empty()) {
      // ready_ 里的帧带着自己的 stream_id，丢掉时能准确记到那一路的账上。
      const std::uint8_t dropped_stream = ready_.front().header.stream_id;
      RecordDrop(DropReason::Overflow, dropped_stream < streams_.size()
                                            ? &streams_[dropped_stream]
                                            : nullptr);
      ready_.pop_front();
      continue;
    }
    std::size_t oldest_index = streams_.size();
    for (std::size_t index = 0; index < streams_.size(); ++index) {
      if (!streams_[index].current.has_value()) {
        continue;
      }
      if (oldest_index == streams_.size() ||
          streams_[index].current->open_us < streams_[oldest_index].current->open_us) {
        oldest_index = index;
      }
    }
    if (oldest_index == streams_.size()) {
      return;
    }
    RequestKeyframe(static_cast<std::uint8_t>(oldest_index),
                    streams_[oldest_index].current->frame_id);
    RecordDrop(DropReason::Overflow, &streams_[oldest_index]);
    streams_[oldest_index].current.reset();
  }
}

void FrameAssembler::StartFrame(StreamState& stream, const protocol::MediaHeader& header,
                               std::uint64_t now_us) {
  Frame frame;
  frame.frame_id = header.frame_id;
  frame.keyframe = IsKeyframe(header.flags);
  frame.frag_total = header.frag_total;
  frame.received = 0;
  frame.open_us = now_us;
  frame.last_progress_us = now_us;
  frame.have.assign(header.frag_total, false);
  frame.parts.assign(header.frag_total, std::vector<std::uint8_t>{});
  frame.header = header;
  stream.current = std::move(frame);
  stream.next_nack_us = now_us + NackIntervalUs();
}

AssemblyResult FrameAssembler::OnPacket(const protocol::MediaHeader& header, ByteSpan payload) {
  const std::uint64_t now_us = clock_.NowUs();
  const bool keyframe = IsKeyframe(header.flags);

  // 先结算超时，避免僵尸帧继续吃内存/干扰后续判定。
  ExpireIfStale(now_us);

  if (payload.data == nullptr || payload.size == 0) {
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::NoData);
  }
  // 未知流：协议只定义 0/1（host→client）与 2（client→host）。放它进组帧状态，
  // 会让会话层为一个乱发的流号建出独立组帧器 —— 先拒，并把计数交给诊断行。
  if (header.stream_id > config_.max_known_stream_id ||
      header.stream_id >= streams_.size()) {
    RecordDrop(DropReason::UnknownStream, nullptr);
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::UnknownStream);
  }
  if (header.frag_total == 0 || header.frag_index >= header.frag_total) {
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::NoData);
  }
  if (header.frag_total > config_.max_fragments) {
    RequestKeyframe(header.stream_id, header.frame_id);
    RecordDrop(DropReason::Overflow, &StateFor(header.stream_id));
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::Overflow);
  }

  StreamState& stream = StateFor(header.stream_id);

  // 迟到的旧帧不许顶掉正在重组的新帧；已交付帧的迟到分片也不许重新拼一遍。
  if (stream.current.has_value() && header.frame_id < stream.current->frame_id) {
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::TooOld);
  }
  if (!stream.current.has_value() && stream.has_completed &&
      header.frame_id <= stream.last_completed_frame_id) {
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::TooOld);
  }

  // 新帧开始：必要时先把旧帧判掉。
  if (!stream.current.has_value() || header.frame_id > stream.current->frame_id) {
    if (stream.current.has_value()) {
      const std::uint32_t gap = header.frame_id - stream.current->frame_id;
      // 小跳跃（<= frame_gap_drop）当作可容忍的丢帧：旧帧丢掉了，但不强制关键帧；
      // 大跳跃说明链路断了很久，必须立刻要关键帧，否则对端会一直发 P 帧、画面永远不恢复。
      if (gap > config_.frame_gap_drop) {
        RequestKeyframe(header.stream_id, header.frame_id);
      }
      stream.current.reset();
    } else if (stream.has_completed && header.frame_id > stream.last_completed_frame_id) {
      // 整帧丢失：上一帧是**收齐交付**的，中间几帧一个分片都没到，所以没有「未收齐的帧」
      // 可供上面那段比较跳跃。跳过这个分支的后果是「每帧都收齐、中间整帧全丢」这条最常见
      // 的丢包形态永远不请求关键帧 —— 对端继续发引用丢失帧的 P 帧，画面永久花屏，
      // 而 dropped 计数也不涨（没有丢片可记）。
      // 口径与上一分支一致：比较的是 frame_id 差，不是「跳过了几帧」。
      if (header.frame_id - stream.last_completed_frame_id > config_.frame_gap_drop) {
        RequestKeyframe(header.stream_id, header.frame_id);
      }
    }
    StartFrame(stream, header, now_us);
  }

  // 同一帧内 total 变了：对端串帧/重编码，当前帧不可信。
  if (header.frag_total != stream.current->frag_total) {
    RequestKeyframe(header.stream_id, header.frame_id);
    RecordDrop(DropReason::TotalMismatch, &stream);
    stream.current.reset();
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::TotalMismatch);
  }

  // 收到分片就说明「对端还在为这一帧送数据」，重复分片也算 —— 静默超时判的是
  // 对端还动不动，不是「有没有新片」。
  stream.current->last_progress_us = now_us;

  // 重复分片：幂等返回 Incomplete（不重复计数、不重复拼接）。
  if (stream.current->have[header.frag_index]) {
    AssemblyResult duplicate;
    duplicate.status = AssemblyStatus::Incomplete;
    duplicate.frame_id = header.frame_id;
    duplicate.keyframe = stream.current->keyframe;
    return duplicate;
  }

  stream.current->parts[header.frag_index].assign(payload.data, payload.data + payload.size);
  stream.current->have[header.frag_index] = true;
  stream.current->bytes += payload.size;
  ++stream.current->received;

  // 单帧字节预算：真实关键帧 169KB 离 2MiB 有 12 倍余量，走到这里说明对端造了一帧
  // 不该存在的东西（或调用方把上限压小了），整帧丢并要关键帧。
  if (stream.current->bytes > config_.max_frame_bytes) {
    RequestKeyframe(header.stream_id, stream.current->frame_id);
    RecordDrop(DropReason::Overflow, &stream);
    stream.current.reset();
    return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::Overflow);
  }

  if (stream.current->received < stream.current->frag_total) {
    EnforceBudget();
    if (!stream.current.has_value()) {
      // 已在 EnforceBudget 计数（它知道被丢的是哪一路）
      return MakeDropped(header.stream_id, header.frame_id, keyframe, DropReason::Overflow);
    }
    AssemblyResult partial;
    partial.status = AssemblyStatus::Incomplete;
    partial.frame_id = header.frame_id;
    partial.keyframe = stream.current->keyframe;
    return partial;
  }

  // 收齐：按 index 顺序拼接（不是到达顺序）。
  AssembledFrame assembled;
  assembled.frame_id = stream.current->frame_id;
  assembled.keyframe = stream.current->keyframe;
  assembled.header = stream.current->header;
  std::size_t total_bytes = 0;
  for (const std::vector<std::uint8_t>& part : stream.current->parts) {
    total_bytes += part.size();
  }
  assembled.payload.reserve(total_bytes);
  for (const std::vector<std::uint8_t>& part : stream.current->parts) {
    assembled.payload.insert(assembled.payload.end(), part.begin(), part.end());
  }

  AssemblyResult result;
  result.status = AssemblyStatus::Complete;
  result.frame_id = assembled.frame_id;
  result.keyframe = assembled.keyframe;
  stream.last_completed_frame_id = assembled.frame_id;
  stream.has_completed = true;
  ready_.push_back(std::move(assembled));
  stream.current.reset();
  EnforceBudget();
  return result;
}

std::optional<std::vector<std::uint16_t>> FrameAssembler::PollNack(std::uint64_t now_us) {
  ExpireIfStale(now_us);
  for (StreamState& stream : streams_) {
    if (!stream.current.has_value()) {
      continue;
    }
    if (now_us < stream.next_nack_us) {
      continue;  // 限速：同一帧不要每帧都 NACK
    }
    std::vector<std::uint16_t> missing;
    for (std::uint16_t index = 0; index < stream.current->frag_total; ++index) {
      if (!stream.current->have[index]) {
        missing.push_back(index);
      }
    }
    if (missing.empty()) {
      continue;
    }
    stream.next_nack_us = now_us + NackIntervalUs();
    return missing;
  }
  return std::nullopt;
}

std::optional<KeyframeRequest> FrameAssembler::PollKeyframeRequest() {
  if (pending_keyframes_.empty()) {
    return std::nullopt;
  }
  const KeyframeRequest request = pending_keyframes_.front();
  pending_keyframes_.pop_front();
  return request;
}

std::optional<AssembledFrame> FrameAssembler::TakeFrame() {
  if (ready_.empty()) {
    return std::nullopt;
  }
  AssembledFrame frame = std::move(ready_.front());
  ready_.pop_front();
  return frame;
}

void FrameAssembler::RecordDrop(DropReason reason, StreamState* stream) {
  BumpDrop(&drop_counters_, reason);
  if (stream != nullptr) {
    BumpDrop(&stream->drops, reason);
  }
}

const AssemblyDropCounters& FrameAssembler::drop_counters(std::uint8_t stream_id) const noexcept {
  if (stream_id >= streams_.size()) {
    return drop_counters_;  // 未知流只记在总量里
  }
  return streams_[stream_id].drops;
}

void FrameAssembler::Reset(DropReason reason) {
  for (StreamState& stream : streams_) {
    stream.current.reset();
    stream.has_completed = false;
    stream.last_completed_frame_id = 0;
    stream.next_nack_us = 0;
  }
  ready_.clear();
  pending_keyframes_.clear();
  last_reset_reason_ = reason;
  if (reason != DropReason::None) {
    // 0 = 没有具体帧号，只表达「立刻要关键帧」。会话重连之后被推的只有桌面流
    // （摄像头要重新 camera_start），所以这条泛化请求记在 stream 0 上。
    pending_keyframes_.push_back(KeyframeRequest{0, 0});
  }
}

}  // namespace nycdesk
