// 测试替身：每次 SendSome 只肯收下一部分，并按 Socket 契约返回 Busy + 已收下的字节数。
//
// 为什么抽：tls_loopback（Windows Schannel）与 tls_openssl（Linux OpenSSL）都要确定性
// 复现「UDP 流 tx_buffer 满时 SendSome 只写一部分」的场景（NYCD-331）；各抄一份会被
// dup 门禁量到，也会让两端的假链路行为慢慢分叉。

#ifndef NYCDESK_TESTS_PARTIAL_SEND_SOCKET_HPP_
#define NYCDESK_TESTS_PARTIAL_SEND_SOCKET_HPP_

#include <chrono>
#include <cstddef>
#include <memory>
#include <thread>

#include "forwarding_socket.hpp"

class PartialSendSocket final : public nycdesk::test::ForwardingSocket {
 public:
  PartialSendSocket(std::unique_ptr<nycdesk::transport::Socket> inner, std::size_t cap)
      : ForwardingSocket(std::move(inner)), cap_(cap == 0 ? 1 : cap) {}
  PartialSendSocket(nycdesk::transport::Socket* inner, std::size_t cap)
      : ForwardingSocket(inner), cap_(cap == 0 ? 1 : cap) {}

  nycdesk::Status Send(nycdesk::ByteSpan data) override {
    std::size_t done = 0;
    while (done < data.size) {
      std::size_t sent = 0;
      const nycdesk::Status status =
          SendSome(nycdesk::MakeSpan(data.data + done, data.size - done), &sent);
      if (!nycdesk::IsOk(status) && status != nycdesk::Status::Busy) {
        return status;
      }
      if (sent > 0) {
        done += sent;
        continue;
      }
      // 内核一个字节都吞不下：真实调用方这时候会走下一拍，这里等一小会儿再来。
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return nycdesk::Status::Ok;
  }

  nycdesk::Status SendSome(nycdesk::ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return nycdesk::Status::InvalidArgument;
    }
    *sent = 0;
    if (data.size == 0) {
      return nycdesk::Status::Ok;
    }
    const std::size_t allowed = data.size < cap_ ? data.size : cap_;
    const nycdesk::Status status = inner_->SendSome(nycdesk::MakeSpan(data.data, allowed), sent);
    if (!nycdesk::IsOk(status)) {
      return status;
    }
    return *sent < data.size ? nycdesk::Status::Busy : nycdesk::Status::Ok;
  }

 private:
  std::size_t cap_;
};

#endif  // NYCDESK_TESTS_PARTIAL_SEND_SOCKET_HPP_
