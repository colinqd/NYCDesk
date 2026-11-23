// vendored 原语的本地替身：固定 2048 位大整数与 Montgomery 模运算实现。
//
// 上线安全评审前，本文件整体替换为 mbedTLS bignum（或等价审计库）的实现，
// bignum.hpp 的对外 API 不变。当前实现的正确性由 RFC 5054 附录 B 的逐位 KAT 兜底
// （tests/native/srp6a_test.cpp）。
//
// 实现取舍：
//   * 64 个 uint32 limb 小端排列；所有宽度运算用显式 carry/borrow，不依赖编译器行为。
//   * MulMod/PowMod 走 Montgomery（R = 2^2048），因为二进制长除法的逐位规约在 4096 位
//     乘积上太慢（~4096 次 64-limb 操作），而握手期一次 PowMod 要调用几百次模乘。
//   * Montgomery 要求模数为奇数；偶数模数返回 NotSupported（RFC 5054 的组都是奇数）。
//   * 指数位扫描为「平方-乘」。本实现不做常数时间加固（按指数位分支、无 blinding），
//     只保证简单正确；侧信道风险与换库计划见 reports/stage-p1-security-srp.md。

#include "nycdesk/crypto/bignum.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace nycdesk {
namespace crypto {
namespace {

using Limbs = std::array<std::uint32_t, kBigUintLimbs>;
using WideLimbs = std::array<std::uint32_t, kBigUintLimbs + 1>;

bool IsZeroLimbs(const Limbs& value) {
  for (const std::uint32_t limb : value) {
    if (limb != 0) {
      return false;
    }
  }
  return true;
}

int CompareLimbs(const Limbs& lhs, const Limbs& rhs) {
  for (std::size_t index = kBigUintLimbs; index-- > 0;) {
    if (lhs[index] != rhs[index]) {
      return lhs[index] < rhs[index] ? -1 : 1;
    }
  }
  return 0;
}

// wide >= mod ?
bool WideGreaterEqual(const WideLimbs& wide, const Limbs& mod) {
  if (wide[kBigUintLimbs] != 0) {
    return true;
  }
  for (std::size_t index = kBigUintLimbs; index-- > 0;) {
    if (wide[index] != mod[index]) {
      return wide[index] > mod[index];
    }
  }
  return true;
}

// 前提：wide >= mod。结果留在 wide 的低 65 limb。
void WideSubtract(WideLimbs* wide, const Limbs& mod) {
  std::uint64_t borrow = 0;
  for (std::size_t index = 0; index < kBigUintLimbs; ++index) {
    const std::uint64_t lhs = (*wide)[index];
    const std::uint64_t rhs = static_cast<std::uint64_t>(mod[index]) + borrow;
    (*wide)[index] = static_cast<std::uint32_t>(lhs - rhs);
    borrow = lhs < rhs ? 1u : 0u;
  }
  (*wide)[kBigUintLimbs] =
      static_cast<std::uint32_t>((*wide)[kBigUintLimbs] - borrow);
}

// x = 2x mod mod（x < mod）。
void DoubleMod(const Limbs& mod, Limbs* value) {
  WideLimbs wide{};
  std::uint32_t carry = 0;
  for (std::size_t index = 0; index < kBigUintLimbs; ++index) {
    wide[index] = ((*value)[index] << 1) | carry;
    carry = (*value)[index] >> 31;
  }
  wide[kBigUintLimbs] = carry;
  if (WideGreaterEqual(wide, mod)) {
    WideSubtract(&wide, mod);
  }
  std::copy(wide.begin(), wide.begin() + static_cast<std::ptrdiff_t>(kBigUintLimbs),
            value->begin());
}

struct MontContext {
  Limbs mod{};
  std::uint32_t neg_inv{0};
  Limbs r2{};  // R^2 mod mod，R = 2^2048
};

// 预计算 Montgomery 上下文。模数为 0 或偶数时失败。
bool InitMont(const Limbs& mod, MontContext* context) {
  if (IsZeroLimbs(mod) || (mod[0] & 1u) == 0u) {
    return false;
  }
  context->mod = mod;

  // 2-adic 逆：inv 初值 1 对 mod 2 正确，每次迭代把正确位数翻倍，5 次到 32 位。
  std::uint32_t inv = 1;
  for (int round = 0; round < 5; ++round) {
    inv *= 2u - mod[0] * inv;
  }
  context->neg_inv = 0u - inv;  // -mod^{-1} mod 2^32

  // R^2 = 2^4096 mod mod：从 1 连续倍增 4096 次。
  Limbs accumulator{};
  accumulator[0] = 1;
  for (std::size_t round = 0; round < 4096; ++round) {
    DoubleMod(mod, &accumulator);
  }
  context->r2 = accumulator;
  return true;
}

// Montgomery 乘法：a*b*R^{-1} mod mod。要求 a,b < mod。
Limbs MontMul(const MontContext& context, const Limbs& a, const Limbs& b) {
  constexpr std::size_t kN = kBigUintLimbs;
  std::array<std::uint32_t, kN + 2> acc{};

  for (std::size_t i = 0; i < kN; ++i) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < kN; ++j) {
      const std::uint64_t current = static_cast<std::uint64_t>(acc[j]) +
                                    static_cast<std::uint64_t>(a[i]) * b[j] + carry;
      acc[j] = static_cast<std::uint32_t>(current);
      carry = current >> 32;
    }
    std::uint64_t sum = static_cast<std::uint64_t>(acc[kN]) + carry;
    acc[kN] = static_cast<std::uint32_t>(sum);
    acc[kN + 1] = static_cast<std::uint32_t>(acc[kN + 1] + (sum >> 32));

    const std::uint32_t multiplier =
        static_cast<std::uint32_t>(static_cast<std::uint64_t>(acc[0]) * context.neg_inv);
    carry = 0;
    for (std::size_t j = 0; j < kN; ++j) {
      const std::uint64_t current = static_cast<std::uint64_t>(acc[j]) +
                                    static_cast<std::uint64_t>(multiplier) * context.mod[j] +
                                    carry;
      acc[j] = static_cast<std::uint32_t>(current);
      carry = current >> 32;
    }
    sum = static_cast<std::uint64_t>(acc[kN]) + carry;
    acc[kN] = static_cast<std::uint32_t>(sum);
    acc[kN + 1] = static_cast<std::uint32_t>(acc[kN + 1] + (sum >> 32));

    for (std::size_t j = 0; j < kN; ++j) {
      acc[j] = acc[j + 1];
    }
    acc[kN] = acc[kN + 1];
    acc[kN + 1] = 0;
  }

  // 循环结束 acc < 2*mod，最多减一次。
  bool greater_equal = acc[kN] != 0;
  if (!greater_equal) {
    greater_equal = true;
    for (std::size_t index = kN; index-- > 0;) {
      if (acc[index] != context.mod[index]) {
        greater_equal = acc[index] > context.mod[index];
        break;
      }
    }
  }
  if (greater_equal) {
    std::uint64_t borrow = 0;
    for (std::size_t index = 0; index < kN; ++index) {
      const std::uint64_t lhs = acc[index];
      const std::uint64_t rhs = static_cast<std::uint64_t>(context.mod[index]) + borrow;
      acc[index] = static_cast<std::uint32_t>(lhs - rhs);
      borrow = lhs < rhs ? 1u : 0u;
    }
  }

  Limbs result{};
  std::copy(acc.begin(), acc.begin() + static_cast<std::ptrdiff_t>(kN), result.begin());
  return result;
}

Limbs SubtractLimbs(const Limbs& lhs, const Limbs& rhs) {
  Limbs result{};
  std::uint64_t borrow = 0;
  for (std::size_t index = 0; index < kBigUintLimbs; ++index) {
    const std::uint64_t left = lhs[index];
    const std::uint64_t right = static_cast<std::uint64_t>(rhs[index]) + borrow;
    result[index] = static_cast<std::uint32_t>(left - right);
    borrow = left < right ? 1u : 0u;
  }
  return result;
}

int HexDigit(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  return -1;
}

}  // namespace

Status BigUint::FromBytes(ByteSpan bytes, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (bytes.size > kBigUintBytes || (bytes.size != 0 && bytes.data == nullptr)) {
    return Status::InvalidArgument;
  }
  BigUint value{};
  for (std::size_t index = 0; index < bytes.size; ++index) {
    const std::size_t position = bytes.size - 1 - index;  // 从最低字节开始
    value.limbs_[position / 4] |=
        static_cast<std::uint32_t>(bytes.data[index]) << (8 * (position % 4));
  }
  *out = value;
  return Status::Ok;
}

Status BigUint::FromHex(std::string_view hex, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (hex.size() > 2 * kBigUintBytes || (hex.size() % 2) != 0) {
    return Status::InvalidArgument;
  }
  std::array<std::uint8_t, kBigUintBytes> bytes{};
  const std::size_t byte_count = hex.size() / 2;
  for (std::size_t index = 0; index < byte_count; ++index) {
    const int high = HexDigit(hex[index * 2]);
    const int low = HexDigit(hex[index * 2 + 1]);
    if (high < 0 || low < 0) {
      return Status::InvalidArgument;
    }
    bytes[index] = static_cast<std::uint8_t>((high << 4) | low);
  }
  return FromBytes(MakeSpan(bytes.data(), byte_count), out);
}

std::array<std::uint8_t, kBigUintBytes> BigUint::ToBytes() const {
  std::array<std::uint8_t, kBigUintBytes> out{};
  ToBytes(out.data());
  return out;
}

void BigUint::ToBytes(std::uint8_t* out) const {
  for (std::size_t index = 0; index < kBigUintBytes; ++index) {
    const std::size_t reverse = kBigUintBytes - 1 - index;
    out[index] = static_cast<std::uint8_t>(limbs_[reverse / 4] >> (8 * (reverse % 4)));
  }
}

std::string BigUint::ToHex() const {
  std::size_t top = kBigUintLimbs;
  while (top > 0 && limbs_[top - 1] == 0) {
    --top;
  }
  if (top == 0) {
    return "0";
  }
  char buffer[9];
  std::snprintf(buffer, sizeof(buffer), "%08x", limbs_[top - 1]);
  std::string out(buffer);
  const std::size_t first_nonzero = out.find_first_not_of('0');
  out = first_nonzero == std::string::npos ? std::string("0") : out.substr(first_nonzero);
  for (std::size_t index = top - 1; index-- > 0;) {
    std::snprintf(buffer, sizeof(buffer), "%08x", limbs_[index]);
    out.append(buffer);
  }
  return out;
}

int BigUint::Compare(const BigUint& other) const { return CompareLimbs(limbs_, other.limbs_); }

bool BigUint::IsZero() const { return IsZeroLimbs(limbs_); }

std::size_t BigUint::BitLength() const {
  std::size_t top = kBigUintLimbs;
  while (top > 0 && limbs_[top - 1] == 0) {
    --top;
  }
  if (top == 0) {
    return 0;
  }
  std::size_t bits = top * 32;
  std::uint32_t value = limbs_[top - 1];
  while ((value & 0x80000000u) == 0u) {
    value <<= 1;
    --bits;
  }
  return bits;
}

Status BigUint::Add(const BigUint& a, const BigUint& b, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  Limbs result{};
  std::uint64_t carry = 0;
  for (std::size_t index = 0; index < kBigUintLimbs; ++index) {
    const std::uint64_t current =
        static_cast<std::uint64_t>(a.limbs_[index]) + b.limbs_[index] + carry;
    result[index] = static_cast<std::uint32_t>(current);
    carry = current >> 32;
  }
  if (carry != 0) {
    return Status::Internal;  // 超过 2048 位
  }
  out->limbs_ = result;
  return Status::Ok;
}

Status BigUint::Mul(const BigUint& a, const BigUint& b, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  std::array<std::uint32_t, 2 * kBigUintLimbs> product{};
  for (std::size_t i = 0; i < kBigUintLimbs; ++i) {
    if (a.limbs_[i] == 0) {
      continue;
    }
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < kBigUintLimbs; ++j) {
      const std::uint64_t current = static_cast<std::uint64_t>(product[i + j]) +
                                    static_cast<std::uint64_t>(a.limbs_[i]) * b.limbs_[j] +
                                    carry;
      product[i + j] = static_cast<std::uint32_t>(current);
      carry = current >> 32;
    }
    product[i + kBigUintLimbs] = static_cast<std::uint32_t>(carry);
  }
  for (std::size_t index = kBigUintLimbs; index < 2 * kBigUintLimbs; ++index) {
    if (product[index] != 0) {
      return Status::Internal;  // 超过 2048 位
    }
  }
  Limbs result{};
  std::copy(product.begin(), product.begin() + static_cast<std::ptrdiff_t>(kBigUintLimbs),
            result.begin());
  out->limbs_ = result;
  return Status::Ok;
}

Status BigUint::AddMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out) {
  if (out == nullptr || mod.IsZero()) {
    return Status::InvalidArgument;
  }
  if (a.Compare(mod) >= 0 || b.Compare(mod) >= 0) {
    return Status::InvalidArgument;  // 输入必须已规约
  }
  WideLimbs wide{};
  std::uint64_t carry = 0;
  for (std::size_t index = 0; index < kBigUintLimbs; ++index) {
    const std::uint64_t current =
        static_cast<std::uint64_t>(a.limbs_[index]) + b.limbs_[index] + carry;
    wide[index] = static_cast<std::uint32_t>(current);
    carry = current >> 32;
  }
  wide[kBigUintLimbs] = static_cast<std::uint32_t>(carry);
  if (WideGreaterEqual(wide, mod.limbs_)) {
    WideSubtract(&wide, mod.limbs_);
  }
  Limbs result{};
  std::copy(wide.begin(), wide.begin() + static_cast<std::ptrdiff_t>(kBigUintLimbs),
            result.begin());
  out->limbs_ = result;
  return Status::Ok;
}

Status BigUint::SubMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out) {
  if (out == nullptr || mod.IsZero()) {
    return Status::InvalidArgument;
  }
  if (a.Compare(mod) >= 0 || b.Compare(mod) >= 0) {
    return Status::InvalidArgument;
  }
  if (a.Compare(b) >= 0) {
    out->limbs_ = SubtractLimbs(a.limbs_, b.limbs_);
  } else {
    const Limbs difference = SubtractLimbs(b.limbs_, a.limbs_);
    out->limbs_ = SubtractLimbs(mod.limbs_, difference);
  }
  return Status::Ok;
}

Status BigUint::MulMod(const BigUint& a, const BigUint& b, const BigUint& mod, BigUint* out) {
  if (out == nullptr || mod.IsZero()) {
    return Status::InvalidArgument;
  }
  if (a.Compare(mod) >= 0 || b.Compare(mod) >= 0) {
    return Status::InvalidArgument;
  }
  MontContext context;
  if (!InitMont(mod.limbs_, &context)) {
    return Status::NotSupported;  // 偶数模数
  }
  const Limbs a_mont = MontMul(context, a.limbs_, context.r2);
  const Limbs b_mont = MontMul(context, b.limbs_, context.r2);
  const Limbs product = MontMul(context, a_mont, b_mont);
  Limbs one{};
  one[0] = 1;
  out->limbs_ = MontMul(context, product, one);
  return Status::Ok;
}

Status BigUint::PowMod(const BigUint& base, const BigUint& exponent, const BigUint& mod,
                       BigUint* out) {
  if (out == nullptr || mod.IsZero()) {
    return Status::InvalidArgument;
  }
  if (base.Compare(mod) >= 0) {
    return Status::InvalidArgument;  // base 必须已规约
  }
  MontContext context;
  if (!InitMont(mod.limbs_, &context)) {
    return Status::NotSupported;  // 偶数模数
  }
  Limbs one{};
  one[0] = 1;
  const Limbs base_mont = MontMul(context, base.limbs_, context.r2);
  Limbs accumulator = MontMul(context, context.r2, one);  // 1 的 Montgomery 表示

  const std::size_t bits = exponent.BitLength();
  for (std::size_t index = bits; index-- > 0;) {
    accumulator = MontMul(context, accumulator, accumulator);
    const std::size_t position = index;
    if ((exponent.limbs_[position / 32] >> (position % 32)) & 1u) {
      accumulator = MontMul(context, accumulator, base_mont);
    }
  }
  out->limbs_ = MontMul(context, accumulator, one);
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk
