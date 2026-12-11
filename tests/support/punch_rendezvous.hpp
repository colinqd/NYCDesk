// 信令撮合的替身：两端各一个实例，共享同一个 Rendezvous（打洞交换的全部线上语义）。
//
// 为什么用替身而不是起真信令服务：要钉的是"谁在什么顺序上做什么"（被控端等 offer、
// 控制端先提交、两端都拿到对端端点才动手），而不是 NDJSON 编解码 —— 后者由 Go 侧
// registry/punch_test.go 与 codec 用例覆盖。替身换来的是确定性：没有真端口、没有 TLS、没有等待。
//
// 位置：p2p_wiring_test 与 p2p_host_link_test 都要用（一条测状态机，一条测真 RunHost），
// 复制第二份正是 dup 门禁要挡的事（CREW 2026-12-01）。

#ifndef NYCDESK_TESTS_PUNCH_RENDEZVOUS_HPP_
#define NYCDESK_TESTS_PUNCH_RENDEZVOUS_HPP_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/p2p_wiring.hpp"

namespace nycdesk {
namespace test {

struct Rendezvous {
  std::mutex mu;
  std::condition_variable cv;
  protocol::PunchEndpoint endpoints[2];
  bool submitted[2]{false, false};
  std::atomic<int> socket_opens{0};
};

/**
 * 两端的"可以开打了"栅栏（COL-257）。
 *
 * 为什么需要：探测循环的成败不该取决于两个线程谁先被调度上。旧用例两端各自带着 2.5s
 * 预算开打，2 核 runner 上出现过"一端跑满 16 轮、另一端一个探测包都没收到"的假红
 * （reports/COL-257.md 的红原文）。这里让两端**都到了** open 之后那一步才放行探测：
 * 成功判据变成"两端真的交换到包"这个事件，而不是"它在 2.5 秒内被调度上"。
 *
 * [timeout_ms] 只是卡死护栏：另一端根本没走到这一步时返回 false，由调用方把原因打出来。
 */
struct PunchBarrier {
  std::mutex mu;
  std::condition_variable cv;
  int arrived{0};

  bool ArriveAndWait(std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mu);
    ++arrived;
    cv.notify_all();
    return cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return arrived >= 2; });
  }
};

class RendezvousExchange final : public session::PunchExchange {
 public:
  RendezvousExchange(std::shared_ptr<Rendezvous> rv, int side, const char* session_id = "sess-158")
      : rv_(std::move(rv)), side_(side), session_id_(session_id) {}

  Status WaitPeerOffer(protocol::SignalingPunchOffer* out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    std::unique_lock<std::mutex> lock(rv_->mu);
    const int other = 1 - side_;
    if (!rv_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                          [&] { return rv_->submitted[other]; })) {
      return Status::Timeout;
    }
    out->session_id = session_id_;
    out->endpoint = rv_->endpoints[other];
    return Status::Ok;
  }

  Status SubmitSelf(const protocol::SignalingPunchOffer& self, protocol::SignalingPunchReply* reply,
                    std::uint32_t /*timeout_ms*/) override {
    if (reply == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> lock(rv_->mu);
    rv_->endpoints[side_] = self.endpoint;
    rv_->submitted[side_] = true;
    const int other = 1 - side_;
    reply->session_id = self.session_id;
    reply->matched = rv_->submitted[other];
    if (reply->matched) {
      reply->peer = rv_->endpoints[other];
    }
    rv_->cv.notify_all();
    return Status::Ok;
  }

 private:
  std::shared_ptr<Rendezvous> rv_;
  int side_;
  const char* session_id_;
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_PUNCH_RENDEZVOUS_HPP_
