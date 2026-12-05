// 信令连接 → 打洞交换接口的适配器（被控端与控制端共用一份）。
//
// 为什么单独成一层而不是让两个壳各自调 signaling::Client：两端要做的信令动作**逐条相同**
// —— 发 113 拿 114、把对端转推的 113 排队 —— 差别只在于一端"先等对端 offer"、另一端
// "先提交自己"。那段差别已经在 p2p_wiring 的 PunchRole 里表达了，这里不该再分叉一次。
//
// 与 session::PunchExchange 的契约一致：全部非阻塞可超时（Timeout = 这一刻没有，不是错误）。

#ifndef NYCDESK_SIGNALING_PUNCH_EXCHANGE_HPP_
#define NYCDESK_SIGNALING_PUNCH_EXCHANGE_HPP_

#include <cstdint>
#include <string>
#include <utility>

#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/signaling/signaling_client.hpp"

namespace nycdesk {
namespace signaling {

class ClientPunchExchange final : public session::PunchExchange {
 public:
  explicit ClientPunchExchange(Client* client, std::uint32_t rpc_timeout_ms = 2000)
      : client_(client), rpc_timeout_ms_(rpc_timeout_ms) {}

  // 被控端用：它已经先取到了一条 113（它不知道会话，直到有人想打洞），
  // 这里把那条当成本次交换的"对端 offer"，免得再等一轮转推。
  void SeedOffer(protocol::SignalingPunchOffer offer) {
    seeded_ = std::move(offer);
    has_seed_ = true;
  }

  Status WaitPeerOffer(protocol::SignalingPunchOffer* out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (has_seed_) {
      has_seed_ = false;
      *out = seeded_;
      return Status::Ok;
    }
    if (client_ == nullptr) {
      return Status::InvalidArgument;
    }
    return client_->WaitPunchOffer(out, timeout_ms);
  }

  Status SubmitSelf(const protocol::SignalingPunchOffer& self, protocol::SignalingPunchReply* reply,
                    std::uint32_t timeout_ms) override {
    if (client_ == nullptr || reply == nullptr) {
      return Status::InvalidArgument;
    }
    return client_->SubmitPunch(self, reply, timeout_ms == 0 ? rpc_timeout_ms_ : timeout_ms);
  }

 private:
  Client* client_{nullptr};
  std::uint32_t rpc_timeout_ms_{2000};
  protocol::SignalingPunchOffer seeded_{};
  bool has_seed_{false};
};

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_PUNCH_EXCHANGE_HPP_
