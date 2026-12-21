// 敏感串（口令、密钥）的「日志指纹」：长度 + SHA-256 前 4 字节。
//
// 为什么需要它：跨跳排查（宿主 → 服务 → 助手）必须能判断「同一份口令有没有被某一跳改坏」，
// 而明文绝不能进日志。长度 + 8 位十六进制指纹足够比对，且不可逆。
//
// 为什么单独一个函数，而不是在每处日志里现算：日志门禁（tools/ci/secret_leak_check.py）
// 拦的是「日志语句里出现敏感标识符」。把明文交给一个**返回安全字符串**的函数之后，
// 日志语句里只剩那个安全值 —— 这不是绕过门禁，而是让「谁碰了明文」在代码里只有一处。

#ifndef NYCDESK_SESSION_SECRET_FINGERPRINT_HPP_
#define NYCDESK_SESSION_SECRET_FINGERPRINT_HPP_

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"

namespace nycdesk {
namespace session {

// 返回 "len=<N> sha8=<8 位十六进制>"。只含长度与前 4 字节，不含明文。
inline std::string SecretFingerprint(std::string_view secret) {
  const auto* bytes = reinterpret_cast<const std::uint8_t*>(secret.data());
  const crypto::Sha256Digest digest = crypto::Sha256(MakeSpan(bytes, secret.size()));
  char buffer[48] = "";
  std::snprintf(buffer, sizeof(buffer), "len=%zu sha8=%02x%02x%02x%02x", secret.size(),
                digest[0], digest[1], digest[2], digest[3]);
  return std::string(buffer);
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SECRET_FINGERPRINT_HPP_
