// 内存管道 Socket 对：单测不碰网络、不 sleep、可确定性制造半包/断链。
//
// 为什么不用真实 loopback socket 做单测：
//   1. 真实 socket 的到达切分是**不可控**的 —— 想测"半包"只能靠运气或 sleep；
//   2. 端口抢占会让测试在 CI 上随机红（本机跑 100 次绿 ≠ CI 上稳定）；
//   3. 心跳/重连必须用 FakeClock 推进，真实 socket 会把测试变成"等 9 秒"。
//   真链路由 tools/test/smoke-transport.sh 覆盖（那是另一类证据，不替代这一类）。
//
// 能力：
//   * `Send` 把字节追加到**对端**的接收缓冲（模拟线缆）；
//   * `SendSome` 按 `SetSendBudget(k)` 每次最多收下 k 字节（模拟内核缓冲满的半写）；
//     预算为 0 时一个字节都不收、返回 Ok —— 那就是"慢链路上这一拍写不动"；
//   * `SetDeliverChunk(k)` 让 Recv 每次最多给 k 字节 —— 这就是**半包**；
//   * `Close` 后对端 Recv 返回 IoError（模拟对端进程被杀/RST）；
//   * `FailNextSend()` 让下一次写返回 IoError（模拟本地写失败）；
//   * `SetSendStalled(true)` 让写返回 Timeout（模拟**对端不读**导致发送缓冲满）。

#ifndef NYCDESK_TESTS_FAKE_SOCKET_HPP_
#define NYCDESK_TESTS_FAKE_SOCKET_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace test {

class FakeSocket;

// 一对互相连通的 socket 的共享状态（删掉任一端后，另一端进入"对端已关闭"）。
struct FakeLink {
  std::deque<std::uint8_t> a_to_b;
  std::deque<std::uint8_t> b_to_a;
  bool a_open{true};
  bool b_open{true};
  // 每次 Recv 最多交付多少字节（0 = 不限制）。用它制造半包。
  std::size_t deliver_chunk{0};
};

class FakeSocket final : public transport::Socket {
 public:
  FakeSocket(FakeLink* link, bool is_a) : link_(link), is_a_(is_a) {}

  Status Send(ByteSpan data) override {
    if (!open_) {
      return Status::IoError;
    }
    if (fail_next_send_) {
      fail_next_send_ = false;
      return Status::IoError;
    }
    if (send_stalled_) {
      // 对端不读：真实 socket 的发送缓冲写满后 send 会超时；这里不消耗任何字节。
      return Status::Timeout;
    }
    if (!PeerOpen()) {
      return Status::IoError;  // 对端已关：写不出去（真实 socket 上是 EPIPE/RST）
    }
    std::deque<std::uint8_t>* out = is_a_ ? &link_->a_to_b : &link_->b_to_a;
    for (std::size_t index = 0; index < data.size; ++index) {
      out->push_back(data.data[index]);
    }
    ++send_calls_;
    return Status::Ok;
  }

  // 半写替身：`send_budget_` > 0 时每次最多交出这么多字节，交不完就把预算清零 ——
  // 于是"下一次调用一个字节都不收"，和真实内核缓冲满完全同一个形状。
  Status SendSome(ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return Status::InvalidArgument;
    }
    *sent = 0;
    if (data.data != nullptr && data.size != 0) {
      // 记住这次交出的字节范围：通道单测用它断言「交出后发送缓冲里的副本已清零」。
      last_send_span_data_ = data.data;
      last_send_span_size_ = data.size;
    }
    if (send_stalled_) {
      return Status::Ok;   // 内核满了：不算错误，只是一个字节都没写出去
    }
    if (!open_) {
      return Status::IoError;
    }
    if (fail_next_send_) {
      fail_next_send_ = false;
      return Status::IoError;
    }
    if (!PeerOpen()) {
      return Status::IoError;
    }
    if (send_budget_set_) {
      if (send_budget_ == 0) {
        return Status::Ok;
      }
      if (data.size > send_budget_) {
        const Status status = Send(MakeSpan(data.data, send_budget_));
        if (!IsOk(status)) {
          return status;
        }
        *sent = send_budget_;
        send_budget_ = 0;   // 预算用完了：下一拍一个字节都收不下
        return Status::Ok;
      }
    }
    const Status status = Send(data);
    if (IsOk(status)) {
      *sent = data.size;
    }
    return status;
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr || out == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (!open_) {
      return Status::IoError;
    }
    if (!PeerOpen()) {
      return Status::IoError;  // 对端关闭 = 连接断开（不是"暂时没数据"）
    }
    std::deque<std::uint8_t>* in = is_a_ ? &link_->b_to_a : &link_->a_to_b;
    if (in->empty()) {
      return Status::Timeout;  // 空轮询：非阻塞语义
    }
    std::size_t limit = cap;
    if (link_->deliver_chunk != 0 && link_->deliver_chunk < limit) {
      limit = link_->deliver_chunk;
    }
    auto* bytes = static_cast<std::uint8_t*>(out);
    std::size_t count = 0;
    while (count < limit && !in->empty()) {
      bytes[count] = in->front();
      in->pop_front();
      ++count;
    }
    *got = count;
    return Status::Ok;
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms;
    return Status::Ok;
  }

  void Close() override {
    open_ = false;
    // 关闭必须反映到**共享链路**上：否则对端永远看不到断开，
    // 重连/心跳超时这两条路径就一条都测不到。
    if (is_a_) {
      link_->a_open = false;
    } else {
      link_->b_open = false;
    }
  }

  // ---- 测试控制面（不属于 Socket 接口）----
  void FailNextSend() { fail_next_send_ = true; }
  void SetSendStalled(bool stalled) { send_stalled_ = stalled; }
  // 每两次 SendSome 之间最多收下 k 字节（模拟内核发送缓冲的容量）。恢复时传一个很大的值。
  void SetSendBudget(std::size_t bytes) {
    send_budget_ = bytes;
    send_budget_set_ = true;
  }
  // 把预算补满（模拟"对端读走了一些，内核又有空间了"）。
  void RefillSendBudget(std::size_t bytes) { send_budget_ = bytes; }
  std::uint32_t recv_timeout_ms() const { return recv_timeout_ms_; }
  std::uint32_t send_timeout_ms() const { return send_timeout_ms_; }
  std::uint64_t send_calls() const { return send_calls_; }
  // 最近一次 SendSome 收到的非空字节视图（指向通道发送缓冲；测试只在其仍存活时读）。
  const std::uint8_t* last_send_span_data() const { return last_send_span_data_; }
  std::size_t last_send_span_size() const { return last_send_span_size_; }
  bool open() const { return open_; }
  // 对端视角的"进程被杀"：等价于 Close，但语义上强调不是优雅关闭。
  void Kill() { Close(); }
  // 链路搬移后重新指向新的共享状态（见 FakeSocketPair 的移动构造）。
  void Rebind(FakeLink* link) { link_ = link; }

 private:
  bool PeerOpen() const { return is_a_ ? link_->b_open : link_->a_open; }

  FakeLink* link_;
  bool is_a_;
  bool open_{true};
  bool fail_next_send_{false};
  bool send_stalled_{false};
  bool send_budget_set_{false};
  std::size_t send_budget_{0};
  std::uint32_t recv_timeout_ms_{0};
  std::uint32_t send_timeout_ms_{0};
  std::uint64_t send_calls_{0};
  const std::uint8_t* last_send_span_data_{nullptr};
  std::size_t last_send_span_size_{0};
};

// 一条链路的两端。调用方用 TakeA()/TakeB() 取走所有权（交给 Channel）。
class FakeSocketPair {
 public:
  FakeSocketPair() = default;
  FakeSocketPair(const FakeSocketPair&) = delete;
  FakeSocketPair& operator=(const FakeSocketPair&) = delete;
  // 可移动：测试里常把「一对链路 + 两个通道」整体返回（链路状态按值搬走，两端指针一起搬）。
  FakeSocketPair(FakeSocketPair&& other) noexcept
      : link_(std::move(other.link_)), a_(other.a_), b_(other.b_) {
    other.a_ = nullptr;
    other.b_ = nullptr;
    if (a_ != nullptr) {
      a_->Rebind(&link_);
    }
    if (b_ != nullptr) {
      b_->Rebind(&link_);
    }
  }
  FakeSocketPair& operator=(FakeSocketPair&&) = delete;

  FakeSocket* TakeA() {
    a_ = new FakeSocket(&link_, true);
    return a_;
  }
  FakeSocket* TakeB() {
    b_ = new FakeSocket(&link_, false);
    return b_;
  }
  FakeLink* link() { return &link_; }
  FakeSocket* a() { return a_; }
  FakeSocket* b() { return b_; }

 private:
  FakeLink link_;
  FakeSocket* a_{nullptr};
  FakeSocket* b_{nullptr};
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FAKE_SOCKET_HPP_
