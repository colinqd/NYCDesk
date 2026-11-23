// 固定 2048 位无符号大整数 + 模运算。
//
// ⚠ 这是「vendored 原语的本地替身」，不是审计过的密码学实现。
//   上线安全评审前必须换成 mbedTLS 的 bignum（或等价审计库），**只改 bignum_vendor.cpp**，
//   本头文件的对外 API 保持不变即可平滑替换。理由与风险见 reports/stage-p1-security-srp.md。
//
// 设计边界（刻意做小，简单正确优先）：
//   * 位宽固定 2048 位（64 个 32 位 limb，limb[0] 最低位）。SRP 只用 RFC 5054 的
//     1024/2048 位组，1024 位组在内部按前导零处理，不引入变长分配。
//   * 对外序列化固定 big-endian（ToBytes 输出 256 字节，左侧补零）；FromBytes/FromHex
//     接受任意长度并去前导零，超过 2048 位返回 InvalidArgument。
//   * 所有 *Mod 运算要求输入**已规约**（a,b < mod），否则返回 InvalidArgument，
//     绝不静默取模——静默规约会把调用方的协议错误藏起来。
//   * 乘法/幂模用 Montgomery（R = 2^2048）。模数必须为奇数；偶数模数返回 NotSupported。
//     RFC 5054 的两个组都是奇数，生产路径不受影响。
//   * PowMod 指数按位从高到低扫描（平方-乘）。不做额外优化，简单正确优先。
//     注意：本实现**不是**常数时间（平方-乘按指数位分支、无 blinding），
//     侧信道风险见 reports/stage-p1-security-srp.md；换审计库时一并解决。

#ifndef NYCDESK_CRYPTO_BIGNUM_HPP_
#define NYCDESK_CRYPTO_BIGNUM_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

// 2048 位 = 256 字节 = 64 个 32 位 limb。
inline constexpr std::size_t kBigUintBytes = 256;
inline constexpr std::size_t kBigUintLimbs = kBigUintBytes / 4;

class BigUint {
 public:
  BigUint() = default;

  // 解析 big-endian 字节串（长度 0..256）。超长 / data 为空但 size>0 → InvalidArgument。
  static Status FromBytes(ByteSpan bytes, BigUint* out);
  // 解析十六进制（大小写均可，长度偶数，最多 512 个字符）。超长 / 奇数 / 非法字符 → InvalidArgument。
  static Status FromHex(std::string_view hex, BigUint* out);

  // 固定 256 字节 big-endian（左侧补零）。
  std::array<std::uint8_t, kBigUintBytes> ToBytes() const;
  // out 必须指向至少 kBigUintBytes 字节。
  void ToBytes(std::uint8_t* out) const;
  // 最短 big-endian 十六进制（小写，无前导零；0 输出 "0"）。
  std::string ToHex() const;

  // 返回 -1 / 0 / 1。
  int Compare(const BigUint& other) const;
  bool IsZero() const;
  std::size_t BitLength() const;

  // 不带模的加/乘；溢出 2048 位返回 Internal。
  static Status Add(const BigUint& a, const BigUint& b, BigUint* out);
  static Status Mul(const BigUint& a, const BigUint& b, BigUint* out);

  // 以下均要求 mod != 0 且 a,b < mod（PowMod 仅要求 base < mod，指数任意）。
  static Status AddMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out);
  // 负数按 mod 归一：a < b 时结果为 a + mod - b。
  static Status SubMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out);
  static Status MulMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out);
  static Status PowMod(const BigUint& base, const BigUint& exponent, const BigUint& mod, BigUint* out);

 private:
  std::array<std::uint32_t, kBigUintLimbs> limbs_{};
};

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_BIGNUM_HPP_
