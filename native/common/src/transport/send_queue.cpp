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
    case SendClass::Audio:
      return "audio";
    case SendClass::File:
      return "file";
    case SendClass::Video:
      return "video";
    case SendClass::Camera:
      return "camera";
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
    case SendClass::Audio:
      return audio_;
    case SendClass::Camera:
      return camera_;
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
    case SendClass::Audio:
      return audio_;
    case SendClass::Camera:
      return camera_;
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
    // 三类的上限各自回答一个不同的问题（见 SendQueueConfig），不能用三元表达式挤成两档 ——
    // 那样音频会拿到视频的 4 MB 上限，而它的"安全阀"语义是 256 KB。
    const std::size_t limit = cls == SendClass::Audio    ? config_.max_audio_queue_bytes
                              : cls == SendClass::Camera ? config_.max_camera_queue_bytes
                              : cls == SendClass::File   ? config_.max_file_queue_bytes
                                                         : config_.max_video_queue_bytes;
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

std::uint32_t SendQueue::link_kbps() const noexcept {
  const std::uint64_t kbps = rate_bytes_per_second_ * 8ull / 1000ull;
  return kbps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(kbps);
}

bool SendQueue::backpressured() const {
  if (channel_.stats().send_queue_bytes > 0) {
    return true;
  }
  const auto majority = [](const std::deque<bool>& samples) {
    if (samples.empty()) {
      return false;
    }
    std::size_t blocked_samples = 0;
    for (const bool sample : samples) {
      if (sample) {
        ++blocked_samples;
      }
    }
    return blocked_samples * 2u >= samples.size();
  };
  return majority(backlog_samples_) || majority(deferred_samples_);
}

std::size_t SendQueue::inflight_allowance() const {
  // 速率未知时用探测值起步：宁可先慢一点，也不要一上来就往慢链路里灌 256 KB。
  if (rate_bytes_per_second_ == 0) {
    return config_.channel_queue_min_bytes;
  }
  const std::uint64_t bytes = rate_bytes_per_second_ * config_.channel_queue_budget_ms / 1000u;
  // 速率已知之后下限换成 floor：这里如果继续用 16 KB，24 KB/s 的链路上预算恒等于
  // 683 ms，"时间预算"就只是个说法。
  if (bytes < config_.channel_queue_floor_bytes) {
    return config_.channel_queue_floor_bytes;
  }
  if (bytes > config_.channel_queue_limit_bytes) {
    return config_.channel_queue_limit_bytes;
  }
  return static_cast<std::size_t>(bytes);
}

void SendQueue::UpdateRateEstimate(std::uint64_t now_us) {
  const std::uint64_t sample_us = static_cast<std::uint64_t>(config_.rate_sample_ms) * 1000u;
  if (!rate_samples_.empty() && now_us - rate_samples_.back().first < sample_us) {
    return;
  }
  const ChannelStats channel_stats = channel_.stats();
  // 通道缓冲里还有没写出去的字节 = 链路真的没吞下（SendSome 部分写/非阻塞 would-block 后
  // 剩下的 tx_buf）。只有这种真实可发生的事件才能证明链路容量，静止桌面内容码率低时不能；
  // 不再用 tx_blocked_us 的时间阈值（NYCD-511 L1：非阻塞 SendSome 的等待是 0，不能用
  // 人工注入的阻塞时长当判据）。
  const bool blocked = channel_stats.send_queue_bytes > 0;
  const std::uint64_t deferred = stats_.deferred_for_backpressure;
  deferred_samples_.push_back(deferred > last_deferred_for_backpressure_);
  last_deferred_for_backpressure_ = deferred;
  rate_samples_.emplace_back(now_us, channel_stats.bytes_sent);
  backlog_samples_.push_back(blocked);
  const std::size_t keep = config_.rate_window_samples < 2u ? 2u : config_.rate_window_samples;
  while (rate_samples_.size() > keep) {
    rate_samples_.pop_front();
  }
  while (backlog_samples_.size() > keep) {
    backlog_samples_.pop_front();
  }
  while (deferred_samples_.size() > keep) {
    deferred_samples_.pop_front();
  }
  if (rate_samples_.size() < keep) {
    return;  // 窗口还没攒满：继续用探测值，别拿两个样本当结论
  }
  const std::uint64_t span_us = rate_samples_.back().first - rate_samples_.front().first;
  const std::uint64_t bytes = rate_samples_.back().second - rate_samples_.front().second;
  if (span_us == 0) {
    return;
  }
  const std::uint64_t candidate = bytes * 1000000ull / span_us;
  const std::uint64_t budget_ms =
      config_.channel_queue_budget_ms == 0 ? 1u : config_.channel_queue_budget_ms;
  const std::uint64_t probe_rate =
      static_cast<std::uint64_t>(config_.channel_queue_min_bytes) * 1000ull / budget_ms;
  const std::uint64_t effective =
      rate_bytes_per_second_ != 0 ? rate_bytes_per_second_ : probe_rate;
  std::size_t blocked_samples = 0;
  for (const bool sample : backlog_samples_) {
    if (sample) {
      ++blocked_samples;
    }
  }
  // 窗口里过半样本在背压 = 链路真的窄：窗口字节数就是链路吞吐，按实测值更新（可升可降）。
  // 24 KB/s 限速链路上窗口里混进内核缓冲的一次性突发时，单窗口 candidate 会偏高；
  // 下一个仍背压的窗口会把它拉回真实速率。
  if (blocked_samples * 2u >= backlog_samples_.size()) {
    if (candidate > 0) {
      rate_bytes_per_second_ = candidate;
    }
    return;
  }
  // 没有背压时才允许向上收敛（静止桌面内容码率低不会触发；大帧在快链路上瞬间发完
  // 时 candidate 会高于探测值，直接采纳，否则大帧被 1KB 预算钉成每拍一片 1200B，
  // 303KB 的瞬变 P 帧要 2.5s 才发完 → 反馈门判 400ms 积压）。
  if (blocked_samples == 0 && candidate > effective) {
    rate_bytes_per_second_ = candidate;
  }
}

bool SendQueue::ChannelBackedUp() const {
  return channel_.stats().send_queue_bytes >= inflight_allowance();
}

Status SendQueue::SendFront(Lane& lane) {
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
  // 背压时的"保底一条"**整拍只给一次**：Pump 内部会连跑多轮（每轮都发过东西就再来一轮），
  // 若在每轮里都给一次保底，一次 Pump 就能把整条摄像头队列灌进已经顶满的通道。
  bool camera_floor_taken = false;
  for (;;) {
    bool sent_any = false;
    ++stats_.rounds;

    // 1) Reliable：一轮内全部发掉（输入不能等下一轮）。受总预算约束，避免一条十 MB 的
    //    可靠消息把这一拍卡死——那本身就会让下一条输入晚到。
    while (!reliable_.queue.empty() && budget > 0) {
      const std::size_t size = reliable_.queue.front().payload.size();
      const Status sent = SendFront(reliable_);
      if (sent == Status::Busy) {
        ++stats_.deferred_for_backpressure;
        break;
      }
      if (!IsOk(sent)) {
        DropQueued(SendClass::Reliable);
        DropQueued(SendClass::Camera);
        DropQueued(SendClass::File);
        DropQueued(SendClass::Video);
        return sent;
      }
      sent_any = true;
      budget = size >= budget ? 0 : budget - size;
    }

    // 2) Audio：一轮内全部发掉（与 Reliable 同一条理由，但受通道背压约束）。
    //
    // 为什么必须在 File 之前：一条 21 ms 的音频帧排在 512 KB 的文件块后面，就是几秒钟
    // 静音。为什么受 ChannelBackedUp 约束而不是无条件放行：音频是无界流量，无条件写会让
    // 通道缓冲里堆满音频，反而把视频与文件全部挤成超时（那正是「音频把链路吃满」）。
    // 背压时丢弃由调用方负责（它有自己的丢帧账），这里不做"降质"。
    while (!audio_.queue.empty() && budget > 0) {
      if (ChannelBackedUp()) {
        ++stats_.deferred_for_backpressure;
        break;
      }
      const std::size_t size = audio_.queue.front().payload.size();
      const Status sent = SendFront(audio_);
      if (sent == Status::Busy) {
        ++stats_.deferred_for_backpressure;
        break;
      }
      if (!IsOk(sent)) {
        DropQueued(SendClass::Audio);
        DropQueued(SendClass::Camera);
        DropQueued(SendClass::File);
        DropQueued(SendClass::Video);
        return sent;
      }
      sent_any = true;
      budget = size >= budget ? 0 : budget - size;
    }

    // 3) Camera：**保底配额**，然后才是文件与桌面视频。
    //
    // 两条硬要求（2026-12-09 真机：摄像头已打开但没有帧）：
    //   * 通道背压时也至少放行**一条**摄像头分片 —— 否则桌面那一路（码率是摄像头的十倍）
    //     永远把 channel buffer 顶满，摄像头在这里被 `ChannelBackedUp` 判成"整段跳过"，
    //     用户看到的就是「已打开、0 帧」；
    //   * 一轮最多 `camera_burst_messages` 条，避免它把文件传输饿死。
    //
    // 为什么排在 File 之前：摄像头的时效性比一次文件传输强（用户在看的是一张脸/一个环境），
    // 而文件块本来就是后台任务，晚一轮没有可感知的差别。
    const bool backed_up = ChannelBackedUp();
    if (!backed_up || !camera_floor_taken) {
      camera_floor_taken = camera_floor_taken || backed_up;
      const std::size_t burst = backed_up ? 1 : config_.camera_burst_messages;
      for (std::size_t index = 0; index < burst && budget > 0 && !camera_.queue.empty(); ++index) {
        const std::size_t size = camera_.queue.front().payload.size();
        const Status sent = SendFront(camera_);
        if (sent == Status::Busy) {
          ++stats_.deferred_for_backpressure;
          break;
        }
        if (!IsOk(sent)) {
          DropQueued(SendClass::Camera);
          DropQueued(SendClass::File);
          DropQueued(SendClass::Video);
          return sent;
        }
        sent_any = true;
        budget = size >= budget ? 0 : budget - size;
      }
    }

    // 4) File：最多 file_burst_chunks 块，然后让出。通道缓冲已满就整段跳过（下一拍再来）。
    if (!ChannelBackedUp()) {
      // 每块之前都复核一次：一轮 8 个块是"让路粒度"，不是"可以超发的许可证"。
      // 只在循环外查一次，实测积压会冲到 allowance + 8 块（24 KB/s 上多压出 200 ms）。
      for (std::size_t index = 0; index < config_.file_burst_chunks && budget > 0 &&
                                  !file_.queue.empty() && !ChannelBackedUp();
           ++index) {
        const std::size_t size = file_.queue.front().payload.size();
        const Status sent = SendFront(file_);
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

    // 5) Video：让路一次 = 一条消息（一个分片）。分片本身不可再切（见 session-channels §2.2）。
    if (!video_.queue.empty()) {
      if (ChannelBackedUp()) {
        ++stats_.deferred_for_backpressure;
      } else {
        const std::size_t size = video_.queue.front().payload.size();
        const Status sent = SendFront(video_);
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
  RecomputeDelayStats(audio_);
  RecomputeDelayStats(camera_);
  RecomputeDelayStats(file_);
  RecomputeDelayStats(video_);
  stats_.reliable = reliable_.stats;
  stats_.audio = audio_.stats;
  stats_.camera = camera_.stats;
  stats_.file = file_.stats;
  stats_.video = video_.stats;
  stats_.reliable.queued_messages = reliable_.queue.size();
  stats_.audio.queued_messages = audio_.queue.size();
  stats_.camera.queued_messages = camera_.queue.size();
  stats_.file.queued_messages = file_.queue.size();
  stats_.video.queued_messages = video_.queue.size();
  stats_.reliable.queued_bytes = reliable_.queued_bytes;
  stats_.audio.queued_bytes = audio_.queued_bytes;
  stats_.camera.queued_bytes = camera_.queued_bytes;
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
