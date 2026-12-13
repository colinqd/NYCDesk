// 测试替身共用的「原样转发」基类。
//
// 为什么抽：tls_loopback / tls_openssl / p2p_tls 三个用例都要在真流上包一层
// （分片、翻字节、重放），每个替身都抄一遍 Send/Recv/SetTimeout/SetNoDelay/
// SetKeepAlive/Close 的转发，dup 门禁量到的正是这几段。替身只该覆写它真正改变
// 的那一两个方法，其余语义原样交给内层。
//
// 这里只做转发，不含任何测试判据；内层所有权归派生类，派生类可以读 inner_。

#ifndef NYCDESK_TESTS_FORWARDING_SOCKET_HPP_
#define NYCDESK_TESTS_FORWARDING_SOCKET_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace test {

class ForwardingSocket : public transport::Socket {
 public:
  explicit ForwardingSocket(std::unique_ptr<transport::Socket> inner)
      : owned_(std::move(inner)), inner_(owned_.get()) {}
  // 非拥有形态：调用方自己管内层生命周期（tls_loopback 的 FragmentingSocket 就是这种）。
  explicit ForwardingSocket(transport::Socket* inner) : inner_(inner) {}

  Status Send(ByteSpan data) override { return inner_->Send(data); }
  Status SendSome(ByteSpan data, std::size_t* sent) override {
    return inner_->SendSome(data, sent);
  }
  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    return inner_->Recv(out, cap, got);
  }
  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return inner_->SetTimeout(recv_ms, send_ms);
  }
  Status SetNoDelay(bool enabled) override { return inner_->SetNoDelay(enabled); }
  Status SetKeepAlive(bool enabled) override { return inner_->SetKeepAlive(enabled); }
  void Close() override { inner_->Close(); }

 protected:
  std::unique_ptr<transport::Socket> owned_;
  transport::Socket* inner_{nullptr};
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FORWARDING_SOCKET_HPP_
