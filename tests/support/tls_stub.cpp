// 见 tls_stub.hpp：RunHost 需要的 TLS 出口替身（只给测试可执行文件用）。

#include "tls_stub.hpp"

namespace nycdesk {
namespace transport {

Status CreateTlsProvider(TlsProvider** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

Status DialTls(const Endpoint& /*endpoint*/, std::string_view /*spki_pin_sha256_hex*/,
               std::uint32_t /*timeout_ms*/, Socket** out, std::string* /*negotiated_version*/,
               PeerPinSubject /*pin_subject*/, std::string* /*observed_peer_pin*/) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

}  // namespace transport
}  // namespace nycdesk
