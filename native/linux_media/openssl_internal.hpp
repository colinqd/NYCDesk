// OpenSSL 侧的摘要口径：pin 与设备指纹都必须是「DER 的 SHA-256，小写 hex」。
//
// 为什么单独一个头：证书路径（TLS 的 SPKI pin）与私钥路径（设备身份的指纹）如果各写一份
// 摘要代码，两处口径只要有一处不同，表现就是「日志里的指纹」与「服务端绑定的公钥」不是
// 同一串字节 —— 那是最难查的一类不一致（既不像网络故障，也不像证书故障）。

#ifndef NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_
#define NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_

#include <openssl/evp.h>
#include <openssl/sha.h>

#include <cstddef>
#include <string>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/hex.hpp"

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

}  // namespace openssl_detail
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_OPENSSL_INTERNAL_HPP_
