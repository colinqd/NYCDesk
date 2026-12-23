// NYCD-331：TLS 记录层写路径用例（从 native/win_media/tests 挪到 tests/native，
// 避免测试代码计入平台层 LOC 预算；仍由 tls_loopback_test 包含并编译）。
//
// 用例 10：底层 SendSome 只收一部分（返回 Busy）时，TLS 记录层不得重发已收下的字节。

#ifndef NYCDESK_TESTS_TLS_LOOPBACK_WRITE_CASE_HPP_
#define NYCDESK_TESTS_TLS_LOOPBACK_WRITE_CASE_HPP_

// 解密读取客户端发来的明文，直到凑够 want 字节（或超时/出错）。
// ReadRecordSocket 每次恰好读一条完整 TLS 记录，所以这里不需要处理 SECBUFFER_EXTRA。
bool ReadClientPayload(SOCKET client, CtxtHandle* ctx, std::size_t want, std::string* out) {
  while (out->size() < want) {
    std::vector<char> record;
    if (!ReadRecordSocket(client, &record)) {
      return false;
    }
    SecBuffer buffers[4]{};
    buffers[0].BufferType = SECBUFFER_DATA;
    buffers[0].pvBuffer = record.data();
    buffers[0].cbBuffer = static_cast<unsigned long>(record.size());
    buffers[1].BufferType = SECBUFFER_EMPTY;
    buffers[2].BufferType = SECBUFFER_EMPTY;
    buffers[3].BufferType = SECBUFFER_EMPTY;
    SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};
    if (::DecryptMessage(ctx, &desc, 0, nullptr) != SEC_E_OK) {
      return false;
    }
    for (int index = 0; index < 4; ++index) {
      if (buffers[index].BufferType == SECBUFFER_DATA && buffers[index].pvBuffer != nullptr) {
        out->append(static_cast<const char*>(buffers[index].pvBuffer), buffers[index].cbBuffer);
      }
    }
  }
  return true;
}

// 每次 SendSome 最多收下 cap 字节；没收完就按 Socket 契约返回 Busy 并报告已收下的字节数。
// 用来确定性复现 UDP 流 tx_buffer 满时 SendSome 只写一部分的场景（NYCD-331）。
class PartialSendSomeSocket final : public nycdesk::test::ForwardingSocket {
 public:
  PartialSendSomeSocket(Socket* inner, std::size_t cap)
      : ForwardingSocket(inner), cap_(cap) {}

  Status SendSome(nycdesk::ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return Status::InvalidArgument;
    }
    *sent = 0;
    if (data.size == 0) {
      return Status::Ok;
    }
    const std::size_t cap = data.size < cap_ ? data.size : cap_;
    const Status status = inner_->SendSome(nycdesk::MakeSpan(data.data, cap), sent);
    if (!nycdesk::IsOk(status)) {
      return status;
    }
    return *sent < data.size ? Status::Busy : Status::Ok;
  }

 private:
  std::size_t cap_;
};

void RunPartialSendSomeCase(PCCERT_CONTEXT cert, const std::string& pin) {
  const std::string payload(4096, 'x');
  ServerScript script;
  script.expect_client_payload = payload;
  script.payloads = {"ack"};
  LoopbackServer server(cert, script);
  CHECK(server.Start());
  Endpoint endpoint{};
  std::memcpy(endpoint.host, "127.0.0.1", 10);
  endpoint.port = server.port();
  Socket* tcp = nullptr;
  CHECK(nycdesk::transport::Dial(endpoint, 3000, &tcp) == Status::Ok);
  if (tcp != nullptr) {
    std::unique_ptr<Socket> raw(tcp);
    auto partial = std::make_unique<PartialSendSomeSocket>(raw.release(), 100);
    TlsProvider* provider = nullptr;
    CHECK(nycdesk::transport::CreateTlsProvider(&provider) == Status::Ok);
    auto tls = std::make_unique<TlsSocket>(std::move(partial), std::unique_ptr<TlsProvider>(provider));
    CHECK(tls->Handshake("127.0.0.1", pin, 5000) == Status::Ok);
    std::size_t offset = 0;
    while (offset < payload.size()) {
      std::size_t written = 0;
      const Status status = tls->SendSome(
          nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(payload.data() + offset),
                            payload.size() - offset),
          &written);
      CHECK(status == Status::Ok);
      offset += written;
      if (written == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    // 明文已全部交给 TLS 层，但底层每次只收 100 字节：必须继续调 SendSome(空)
    // 把 out_pending_ 里剩下的记录尾巴推完，否则服务端永远凑不齐明文。
    const auto flush_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!server.client_payload_ok() && std::chrono::steady_clock::now() < flush_deadline) {
      std::size_t written = 0;
      const Status status = tls->SendSome(nycdesk::ByteSpan{}, &written);
      if (status != Status::Ok) {
        CHECK(status == Status::Ok);
        break;
      }
      if (server.client_payload_ok()) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool ok = false;
    const std::string ack = ReadExactly(tls.get(), 3, 16, &ok);
    CHECK(ok);
    CHECK(ack == "ack");
    tls->Close();
  }
  server.Join();
  CHECK(server.client_payload_ok());
}

#endif  // NYCDESK_TESTS_TLS_LOOPBACK_WRITE_CASE_HPP_
