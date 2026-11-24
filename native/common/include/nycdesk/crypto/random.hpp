// 平台 CSPRNG 门面（D-018）。
//
// SRP 的 a/b/salt（以及今后任何密钥材料）必须经本函数取样；**禁止**用
// std::random_device / std::mt19937_64 充当安全随机源——后者不是密码学安全的，
// 输出可预测会直接打掉会话密钥。
//
// 实现按平台分派（src/crypto/random.cpp 与 src/crypto/secure_file.cpp 是 native/common 里
// 仅有的两个含平台头的 TU——随机源与文件 ACL 没有平台中立的实现）：
//   Windows：BCryptGenRandom(BCRYPT_USE_SYSTEM_PREFERRED_RNG)（Vista+）
//   Linux  ：getrandom(2)（阻塞到熵池就绪）
//
// 失败返回非 Ok：调用方必须把它当致命错误，**不得**回退到弱随机数。

#ifndef NYCDESK_CRYPTO_RANDOM_HPP_
#define NYCDESK_CRYPTO_RANDOM_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

// 用平台 CSPRNG 填满 out[0, size)。size == 0 时直接返回 Ok。
Status RandomBytes(std::uint8_t* out, std::size_t size);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_RANDOM_HPP_
