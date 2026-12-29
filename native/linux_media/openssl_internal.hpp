// OpenSSL 侧的摘要口径：pin 与设备指纹都必须是「DER 的 SHA-256，小写 hex」。
//
// 为什么单独一个头：证书路径（TLS 的 SPKI pin）与私钥路径（设备身份的指纹）如果各写一份
// 摘要代码，两处口径只要有一处不同，表现就是「日志里的指纹」与「服务端绑定的公钥」不是
// 同一串字节 —— 那是最难查的一类不一致（既不像网络故障，也不像证书故障）。

#ifndef NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_
#define NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_

#include <openssl/evp.h>
#include <openssl/sha.h>

#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace openssl_detail {

// 对任意 DER 片段算 SHA-256 并转小写 hex。失败（摘要长度异常）返回 false 且不改 out。
inline bool Sha256HexOfDer(ByteSpan der, std::string* out) {
  if (IsEmpty(der) || out == nullptr) {
    return false;
  }
  unsigned char digest[SHA256_DIGEST_LENGTH] = {0};
  unsigned int digest_len = 0;
  if (EVP_Digest(der.data, der.size, digest, &digest_len, EVP_sha256(), nullptr) != 1 ||
      digest_len != SHA256_DIGEST_LENGTH) {
    return false;
  }
  *out = HexLower(MakeSpan(digest, digest_len));
  return true;
}

// 私钥/身份文件的权限边界：0600，过宽就收窄，收不窄就失败。
// 设备身份（device_identity_linux.cpp）与持久身份（tls_openssl.cpp）同一口径（NYCD-352 F-06）；
// label 用于错误文案（"密钥文件" / "身份文件"），保持两处既有文案不变。
inline bool EnforceOwnerOnly0600(const std::string& path, const struct stat& info, const char* label,
                                 std::string* error) {
  if ((info.st_mode & 0777) == 0600) {
    return true;
  }
  if (::chmod(path.c_str(), 0600) != 0) {
    if (error != nullptr) {
      *error = std::string(label) + "权限过宽且无法收窄到 0600：" + path;
    }
    return false;
  }
  return true;
}

}  // namespace openssl_detail

namespace transport {

using DialFunction = Status (*)(const Endpoint&, std::uint32_t, Socket**);

// 与 DialTls 同语义，只把「建连」换成可注入的 dial。测试用它让建连先消耗一部分预算，
// 验证握手拿到的是**剩余**预算而不是重新计时（NYCD-352 F-05）。
Status DialTlsWithDialer(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex,
                         std::uint32_t timeout_ms, Socket** out, std::string* negotiated_version,
                         PeerPinSubject pin_subject, std::string* observed_peer_pin,
                         DialFunction dial);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_
