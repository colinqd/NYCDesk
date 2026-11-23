// HKDF-SHA256（RFC 5869）。
//
// 用途：P1-4 后续把 SRP 会话密钥喂给 TLS/SecureChannel 之前做密钥派生。
// 本阶段只交付纯算法层，KAT 用 RFC 5869 附录 A 的 Test Case 1/2/3
// （tests/native/crypto_kdf_test.cpp）。
//
// 约束：out_len 上限 255*32 = 8160 字节（RFC 5869 的计数器是 1 字节）。
// salt / info 允许为空（RFC 5869：salt 为空等价于 32 字节零 salt）。

#ifndef NYCDESK_CRYPTO_KDF_HPP_
#define NYCDESK_CRYPTO_KDF_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

// 把 ikm 派生为 out_len 字节写入 out。out_len==0 时 out 可为空指针。
// out_len 超限 / out 为空但 out_len>0 → InvalidArgument。
Status HkdfSha256(ByteSpan ikm, ByteSpan salt, ByteSpan info, std::uint8_t* out,
                  std::size_t out_len);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_KDF_HPP_
