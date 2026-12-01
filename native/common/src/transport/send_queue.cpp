// 分级发送队列实现。设计理由见头文件。

#include "nycdesk/transport/send_queue.hpp"

#include <algorithm>

namespace nycdesk {
namespace transport {
namespace {

std::uint64_t Percentile(const std::deque<std::uint64_t>& samples, double ratio) {
  if (samples.empty()) {
    return 0;
  }
  std::vector<std::uint64_t> sorted(samples.begin(), samples.end());
  std::sort(sorted.begin(), sorted.end());
  // 最近秩法（nearest-rank）：P95 = 第 ceil(0.95·N) 个（1 起）。样本少时它给的是实测值，
  // 不是插值出来的漂亮数字——报告里的 P95 必须是真发出去过的某一条的延迟。
  const double position = ratio * static_cast<double>(sorted.size());
  std::size_t index = static_cast<std::size_t>(position);
  if (static_cast<double>(index) < position) {
    ++index;
  }
  if (index == 0) {
    index = 1;
  }
  if (index > sorted.size()) {
    index = sorted.size();
  }
  return sorted[index - 1];
}

}  // namespace

const char* SendClassName(SendClass cls) noexcept {
  switch (cls) {
    case SendClass::Reliable:
      return "reliable";
    case SendClass::File:
      return "file";
    case SendClass::Video:
      return "video";
  }
  return "unknown";
}

SendQueue::SendQueue(Channel& channel, Clock& clock, SendQueueConfig config)
    : channel_(channel), clock_(clock), config_(config) {
  if (config_.delay_samples == 0) {
    config_.delay_samples = 1;
  }
  if (config_.file_burst_chunks == 0) {
    config_.file_burst_chunks = 1;
  }
  if (config_.max_bytes_per_pump == 0) {
    config_.max_bytes_per_pump = 1;
  }
}

SendQueue::Lane& SendQueue::LaneFor(SendClass cls) noexcept {
  switch (cls) {
    case SendClass::File:
      return file_;
    case SendClass::Video:
      return video_;
    case SendClass::Reliable:
      break;
  }
  return reliable_;
}

const SendQueue::Lane& SendQueue::LaneFor(SendClass cls) const noexcept {
  switch (cls) {
    case SendClass::File:
      return file_;
    case SendClass::Video:
      return video_;
    case SendClass::Reliable:
      break;
  }
  return reliable_;
}

Status SendQueue::Send(SendClass cls, ByteSpan payload) {
  if (IsEmpty(payload)) {
    return Status::InvalidArgument;
  }
  if (payload.size > static_cast<std::size_t>(kMaxMessageBytes)) {
    return Status::InvalidArgument;
  }
  if (channel_.state() == ChannelState::Closed) {
    return Status::InvalidArgument;
  }
  Lane& lane = LaneFor(cls);
  if (cls != SendClass::Reliable) {
    const std::size_t limit =
        cls == SendClass::File ? config_.max_file_queue_bytes : config_.max_video_queue_bytes;
    if (lane.queued_bytes + payload.size > limit) {
      ++stats_.enqueue_rejected;
      return Status::Busy;
    }
  }
  Queued item;
  item.payload.assign(payload.data, payload.data + payload.size);
  item.enqueued_us = clock_.NowUs();
  lane.queued_bytes += item.payload.size();
  lane.queue.push_back(std::move(item));
  ++lane.stats.messages_enqueued;
  lane.stats.bytes_enqueued += payload.size;
  return Status::Ok;
}

std::uint64_t SendQueue::link_bytes_per_second() const { return rate_bytes_per_second_; }

std::size_t SendQueue::inflight_allowance() const {
  // 速率未知时用最小值起步：宁可先慢一点，也不要一上来就往慢链路里灌 256 KB。
  if (rate_bytes_per_second_ == 0) {
    return config_.channel_queue_min_bytes;
  }
  const std::uint64_t bytes = rate_bytes_per_second_ * config_.channel_queue_budget_ms / 1000u;
  if (bytes < config_.channel_queue_min_bytes) {
    return config_.channel_queue_min_bytes;
  }
  if (bytes > config_.channel_queue_limit_bytes) {
    return config_.channel_queue_limit_bytes;
  }
  return static_cast<std::size_t>(bytes);
}

void SendQueue::UpdateRateEstimate(std::uint64_t now_us) {
  const std::uint64_t sent_bytes = channel_.stats().bytes_sent;
  if (rate_sample_us_ == 0) {
    rate_sample_us_ = now_us;
    rate_sample_bytes_ = sent_bytes;
    return;
  }
  const std::uint64_t elapsed_us = now_us - rate_sample_us_;
  const std::uint64_t sample_us = static_cast<std::uint64_t>(config_.rate_sample_ms) * 1000u;
  if (elapsed_us < sample_us) {
    return;
  }
  const std::uint64_t delta = sent_bytes >= rate_sample_bytes_ ? sent_bytes - rate_sample_bytes_ : 0;
  rate_sample_us_ = now_us;
  rate_sample_bytes_ = sent_bytes;
  const std::uint64_t sample = delta * 1000000ull / elapsed_us;
  // EMA 0.7/0.3：既跟上链路变化（拥塞、限速），又不被单个样本的抖动带偏。
  rate_bytes_per_second_ = rate_bytes_per_second_ == 0 ? sample
                                                       : (rate_bytes_per_second_ * 7u + sample * 3u) / 10u;
}

bool SendQueue::ChannelBackedUp() const {
  return channel_.stats().send_queue_bytes >= inflight_allowance();
}

Status SendQueue::SendFront(Lane& lane, SendClass cls) {
  Queued& front = lane.queue.front();
  const Status sent = channel_.SendMessage(MakeSpan(front.payload.data(), front.payload.size()));
  if (!IsOk(sent)) {
    return sent;
  }
  const std::uint64_t now_us = clock_.NowUs();
  const std::uint64_t delay_us = now_us >= front.enqueued_us ? now_us - front.enqueued_us : 0;
  RecordDelay(lane, delay_us);
  ++lane.stats.messages_sent;
  lane.stats.bytes_sent += front.payload.size();
  lane.queued_bytes -= front.payload.size();
  lane.queue.pop_front();
  (void)cls;
  return Status::Ok;
}

void SendQueue::RecordDelay(Lane& lane, std::uint64_t delay_us) {
  lane.delays.push_back(delay_us);
  while (lane.delays.size() > config_.delay_samples) {
    lane.delays.pop_front();
  }
}

void SendQueue::RecomputeDelayStats(Lane& lane) const {
  lane.stats.delay_p50_us = Percentile(lane.delays, 0.50);
  lane.stats.delay_p95_us = Percentile(lane.delays, 0.95);
  lane.stats.delay_max_us = 0;
  for (const std::uint64_t value : lane.delays) {
    lane.stats.delay_max_us = std::max(lane.stats.delay_max_us, value);
  }
}

Status SendQueue::Pump() {
  ++stats_.pumps;
  UpdateRateEstimate(clock_.NowUs());
  std::size_t budget = config_.max_bytes_per_pump;
  for (;;) {
    bool sent_any = false;
    ++stats_.rounds;

    // 1) Reliable：一轮内全部发掉（输入不能等下一轮）。受总预算约束，避免一条十 MB 的
    //    可靠消息把这一拍卡死——那本身就会让下一条输入晚到。
    while (!reliable_.queue.empty() && budget > 0) {
      const std::size_t size = reliable_.queue.front().payload.size();
      const Status sent = SendFront(reliable_, SendClass::Reliable);
      if (sent == Status::Busy) {
        ++stats_.deferred_for_backpressure;
        break;
      }
      if (!IsOk(sent)) {
        DropQueued(SendClass::Reliable);
        DropQueued(SendClass::File);
        DropQueued(SendClass::Video);
        return sent;
      }
      sent_any = true;
      budget = size >= budget ? 0 : budget - size;
    }

    // 2) File：最多 file_burst_chunks 块，然后让出。通道缓冲已满就整段跳过（下一拍再来）。
    if (!ChannelBackedUp()) {
      for (std::size_t index = 0; index < config_.file_burst_chunks && budget > 0 &&
                                  !file_.queue.empty();
           ++index) {
        const std::size_t size = file_.queue.front().payload.size();
        const Status sent = SendFront(file_, SendClass::File);
        if (sent == Status::Busy) {
          ++stats_.deferred_for_backpressure;
          break;
        }
        if (!IsOk(sent)) {
          DropQueued(SendClass::File);
          DropQueued(SendClass::Video);
          return sent;
        }
        sent_any = true;
        budget = size >= budget ? 0 : budget - size;
      }
    } else if (!file_.queue.empty()) {
      ++stats_.deferred_for_backpressure;
    }

    // 3) Video：让路一次 = 一条消息（一个分片）。分片本身不可再切（见 session-channels §2.2）。
    if (!video_.queue.empty()) {
      if (ChannelBackedUp()) {
        ++stats_.deferred_for_backpressure;
      } else {
        const std::size_t size = video_.queue.front().payload.size();
        const Status sent = SendFront(video_, SendClass::Video);
        if (sent == Status::Busy) {
          ++stats_.deferred_for_backpressure;
        } else if (!IsOk(sent)) {
          DropQueued(SendClass::Video);
          return sent;
        } else {
          sent_any = true;
          budget = size >= budget ? 0 : budget - size;
        }
      }
    }

    if (!sent_any || budget == 0) {
      break;
    }
  }

  RecomputeDelayStats(reliable_);
  RecomputeDelayStats(file_);
  RecomputeDelayStats(video_);
  stats_.reliable = reliable_.stats;
  stats_.file = file_.stats;
  stats_.video = video_.stats;
  stats_.reliable.queued_messages = reliable_.queue.size();
  stats_.file.queued_messages = file_.queue.size();
  stats_.video.queued_messages = video_.queue.size();
  stats_.reliable.queued_bytes = reliable_.queued_bytes;
  stats_.file.queued_bytes = file_.queued_bytes;
  stats_.video.queued_bytes = video_.queued_bytes;
  return Status::Ok;
}

void SendQueue::DropQueued(SendClass cls) {
  Lane& lane = LaneFor(cls);
  lane.queue.clear();
  lane.queued_bytes = 0;
  lane.stats.queued_messages = 0;
  lane.stats.queued_bytes = 0;
}

const SendQueueStats& SendQueue::stats() const noexcept { return stats_; }

}  // namespace transport
}  // namespace nycdesk
