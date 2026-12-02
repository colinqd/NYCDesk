// 信令存活监护的实现。设计理由见头文件注释（心跳失败 = 重连，不是停机）。

#include "nycdesk/signaling/link_supervisor.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>
#include <utility>

namespace nycdesk {
namespace signaling {
namespace {

// xorshift64：只需要"别让所有被控端在同一毫秒重试"，不需要密码学质量。
std::uint64_t NextRandom() {
  static thread_local std::uint64_t state = [] {
    const auto ticks = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto tid = static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    std::uint64_t seed = ticks ^ (tid << 32) ^ 0x9e3779b97f4a7c15ull;
    return seed == 0 ? 0x2545f4914f6cdd1dull : seed;
  }();
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

// 退避序列：1s → 2s → 4s → … → 封顶。第 n 次失败（n 从 1 起）的基准等待。
std::uint32_t BackoffBaseMs(const SupervisorConfig& config, std::uint32_t attempt) {
  std::uint32_t value = config.backoff_first_ms == 0 ? 1 : config.backoff_first_ms;
  const std::uint32_t cap = config.backoff_max_ms < value ? value : config.backoff_max_ms;
  for (std::uint32_t index = 1; index < attempt && value < cap; ++index) {
    // 先比 cap/2 再乘 2：避免 32 位溢出把等待变成一个很小的值。
    value = (value > cap / 2) ? cap : value * 2;
  }
  return value > cap ? cap : value;
}

}  // namespace

const char* LinkStateName(LinkState state) noexcept {
  switch (state) {
    case LinkState::Online:
      return "online";
    case LinkState::Reconnecting:
      return "reconnecting";
    case LinkState::Stopped:
      return "stopped";
  }
  return "unknown";
}

std::uint32_t DefaultJitter(std::uint32_t base_ms, std::uint32_t percent) {
  if (percent == 0 || base_ms == 0) {
    return base_ms;
  }
  const std::uint64_t span = static_cast<std::uint64_t>(base_ms) * percent / 100u;
  if (span == 0) {
    return base_ms;
  }
  const std::uint64_t offset = NextRandom() % (span * 2u + 1u);
  const std::int64_t jittered = static_cast<std::int64_t>(base_ms) - static_cast<std::int64_t>(span) +
                                static_cast<std::int64_t>(offset);
  return jittered <= 0 ? 1 : static_cast<std::uint32_t>(jittered);
}

LinkSupervisor::LinkSupervisor(Link* link, SupervisorConfig config)
    : link_(link), config_(config) {
  // 病态配置（0 / 个位数）不许把调用方变成忙转：所有等待都 >= kMinStepMs。
  if (config_.heartbeat_ms < kMinStepMs) {
    config_.heartbeat_ms = kMinStepMs;
  }
  if (config_.jitter_fn == nullptr) {
    config_.jitter_fn = &DefaultJitter;
  }
  if (config_.backoff_first_ms < kMinStepMs) {
    config_.backoff_first_ms = kMinStepMs;
  }
  if (config_.backoff_max_ms < config_.backoff_first_ms) {
    config_.backoff_max_ms = config_.backoff_first_ms;
  }
}

void LinkSupervisor::MarkOnline(std::uint64_t now_ms) {
  snapshot_ = LinkSnapshot{};
  snapshot_.state = LinkState::Online;
  snapshot_.next_in_ms = config_.heartbeat_ms;
  next_step_at_ms_ = now_ms + config_.heartbeat_ms;
  Publish();
}

void LinkSupervisor::EnterReconnecting(std::uint64_t now_ms, Status status, std::string error_code) {
  snapshot_.state = LinkState::Reconnecting;
  snapshot_.attempts = 0;
  // 连接已经不可信：一次超时可能意味着半开 socket（写还成功、读永远没有回音），
  // 这是唯一能验证的状态 —— 重连之前先把旧连接拆干净。
  link_->Drop();
  NoteAttemptFailure(now_ms, status, std::move(error_code));
}

void LinkSupervisor::NoteAttemptFailure(std::uint64_t now_ms, Status status, std::string error_code) {
  ++snapshot_.attempts;
  snapshot_.last_status = status;
  snapshot_.last_error_code = std::move(error_code);
  // 第一次失败按「第 1 次」的基准等待，之后逐次翻倍。
  const std::uint32_t base = BackoffBaseMs(config_, snapshot_.attempts);
  snapshot_.next_in_ms = config_.jitter_fn(base, config_.jitter_percent);
  if (snapshot_.next_in_ms < kMinStepMs) {
    snapshot_.next_in_ms = kMinStepMs;
  }
  next_step_at_ms_ = now_ms + snapshot_.next_in_ms;
  Publish();
}

void LinkSupervisor::Publish() {
  if (observer_ != nullptr) {
    observer_->OnLinkState(snapshot_);
  }
}

std::uint32_t LinkSupervisor::Step(std::uint64_t now_ms) {
  if (snapshot_.state == LinkState::Stopped) {
    return kMinStepMs;
  }

  if (snapshot_.state == LinkState::Online) {
    if (now_ms >= next_step_at_ms_) {
      const Status beat = link_->Heartbeat();
      if (IsOk(beat)) {
        next_step_at_ms_ = now_ms + config_.heartbeat_ms;
        snapshot_.next_in_ms = config_.heartbeat_ms;
        return config_.heartbeat_ms;
      }
      // 失败原因要如实带着走：身份类错误（PinMismatch / ChainIncomplete）重试不会变好，
      // 但**必须让用户看见它**，不能被洗成一句"正在重连"（CREW：安全错误不许被重试洗掉）。
      EnterReconnecting(now_ms, beat, link_->LastErrorCode());
      return snapshot_.next_in_ms;
    }
    snapshot_.next_in_ms = static_cast<std::uint32_t>(next_step_at_ms_ - now_ms);
    return snapshot_.next_in_ms < kMinStepMs ? kMinStepMs : snapshot_.next_in_ms;
  }

  // Reconnecting：到点就试一次「建连 + 注册」。任何一步失败都只影响这一次尝试，
  // 绝不终止循环（旧实现就是在这里 break 掉的）。
  if (now_ms < next_step_at_ms_) {
    snapshot_.next_in_ms = static_cast<std::uint32_t>(next_step_at_ms_ - now_ms);
    return snapshot_.next_in_ms < kMinStepMs ? kMinStepMs : snapshot_.next_in_ms;
  }

  const Status connected = link_->Connect();
  if (!IsOk(connected)) {
    NoteAttemptFailure(now_ms, connected, link_->LastErrorCode());
    return snapshot_.next_in_ms;
  }
  const Status registered = link_->Register();
  if (!IsOk(registered)) {
    // 业务码要在拆连接之前取：Client::Register 的 last_error 跟着这条连接走。
    const std::string code = link_->LastErrorCode();
    link_->Drop();
    NoteAttemptFailure(now_ms, registered, code);
    return snapshot_.next_in_ms;
  }

  snapshot_.state = LinkState::Online;
  snapshot_.attempts = 0;
  snapshot_.last_status = Status::Ok;
  snapshot_.last_error_code.clear();
  snapshot_.next_in_ms = config_.heartbeat_ms;
  next_step_at_ms_ = now_ms + config_.heartbeat_ms;
  Publish();
  return config_.heartbeat_ms;
}

void LinkSupervisor::Stop() {
  if (snapshot_.state == LinkState::Stopped) {
    return;
  }
  snapshot_.state = LinkState::Stopped;
  snapshot_.next_in_ms = 0;
  Publish();
}

}  // namespace signaling
}  // namespace nycdesk
