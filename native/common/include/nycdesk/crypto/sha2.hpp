// SHA-256 / SHA-1 / HMAC 与常量时间比较。
//
// ⚠ 同为 vendored 原语的本地替身：上线安全评审前替换为审计库实现（BCrypt / mbedTLS）。
//   正确性由 NIST / RFC 4231 / RFC 2202 的 KAT 兜底（tests/native/crypto_sha2_test.cpp）。
//
// SHA-1 的位置：**只用于复现 RFC 5054 附录 B 的已知答案测试**（那批向量基于 SHA-1）。
// 生产路径是 SHA-256；不要在 SRP 之外使用 SHA-1（碰撞已破，禁止用于签名/证书）。
//
// HMAC 本文件只提供实现原语，SRP-6a 本身不使用 HMAC（RFC 5054 的 M1/M2 是纯哈希）。

#ifndef NYCDESK_CRYPTO_SHA2_HPP_
#define NYCDESK_CRYPTO_SHA2_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

#include "nycdesk/common/bytes.hpp"

namespace nycdesk {
namespace crypto {

using Sha256Digest = std::array<std::uint8_t, 32>;
using Sha1Digest = std::array<std::uint8_t, 20>;

Sha256Digest Sha256(ByteSpan input);

// 增量 SHA-256：文件传输必须边收边算（整文件一次读进内存正是大文件不能做的事）。
// 为什么不把内部流式实现搬到头文件：状态与分块逻辑属于实现细节，头文件只留四个操作。
// Finish 之后对象不可再用（用后即弃；再次 Update 属于调用方违约，不做额外保护）。
class Sha256Hasher {
 public:
  Sha256Hasher();
  ~Sha256Hasher();
  Sha256Hasher(Sha256Hasher&& other) noexcept;
  Sha256Hasher& operator=(Sha256Hasher&& other) noexcept;
  Sha256Hasher(const Sha256Hasher&) = delete;
  Sha256Hasher& operator=(const Sha256Hasher&) = delete;

  void Update(ByteSpan input);
  Sha256Digest Finish();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
Sha1Digest Sha1(ByteSpan input);

// HMAC 的块长：SHA-256 / SHA-1 都是 64 字节；超长 key 先做一次哈希（RFC 2104）。
Sha256Digest HmacSha256(ByteSpan key, ByteSpan message);
Sha1Digest HmacSha1(ByteSpan key, ByteSpan message);

// 长度不同直接返回 false（长度本身是公开信息）；长度相同时按字节累积 XOR，无提前返回。
bool ConstantTimeEqual(ByteSpan lhs, ByteSpan rhs) noexcept;

// 便捷视图：把 string_view 当只读字节（不拷贝）。仅用于常量字符串/测试向量。
inline ByteSpan AsByteSpan(std::string_view text) noexcept {
  return MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_SHA2_HPP_
