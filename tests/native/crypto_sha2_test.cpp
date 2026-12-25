// 密码学原语的 KAT：SHA-256（NIST）、SHA-1、HMAC（RFC 4231 / RFC 2202）。
//
// 这些向量是「本地 vendored 实现」被允许存在的前提：只要有一个字节不对，测试就红。

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::crypto::AsByteSpan;
using nycdesk::crypto::ConstantTimeEqual;
using nycdesk::crypto::HmacSha1;
using nycdesk::crypto::HmacSha256;
using nycdesk::crypto::Sha1;
using nycdesk::crypto::Sha256;

std::string ToHex(ByteSpan bytes) {
  static const char* kDigits = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size * 2);
  for (std::size_t index = 0; index < bytes.size; ++index) {
    out.push_back(kDigits[bytes.data[index] >> 4]);
    out.push_back(kDigits[bytes.data[index] & 0x0F]);
  }
  return out;
}

ByteSpan SpanOf(const std::vector<std::uint8_t>& bytes) {
  return MakeSpan(bytes.data(), bytes.size());
}

}  // namespace

// ---------------------------------------------------------------------------
// SHA-256 / SHA-1
// ---------------------------------------------------------------------------

TEST(crypto_sha2_sha256_nist_vectors) {
  const auto empty = Sha256(ByteSpan{});
  CHECK_EQ(ToHex(MakeSpan(empty.data(), empty.size())),
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  const auto abc = Sha256(AsByteSpan("abc"));
  CHECK_EQ(ToHex(MakeSpan(abc.data(), abc.size())),
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const auto long_message =
      Sha256(AsByteSpan("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"));
  CHECK_EQ(ToHex(MakeSpan(long_message.data(), long_message.size())),
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // 跨块边界：100 万个 'a'（NIST 长期向量），走多块 Update 路径。
  std::vector<std::uint8_t> million(1000000, static_cast<std::uint8_t>('a'));
  const auto million_digest = Sha256(SpanOf(million));
  CHECK_EQ(ToHex(MakeSpan(million_digest.data(), million_digest.size())),
           "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(crypto_sha2_sha1_abc) {
  const auto digest = Sha1(AsByteSpan("abc"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "a9993e364706816aba3e25717850c26c9cd0d89d");
}

// ---------------------------------------------------------------------------
// HMAC
// ---------------------------------------------------------------------------

TEST(crypto_sha2_hmac_sha256_rfc4231_case2) {
  const auto digest = HmacSha256(AsByteSpan("Jefe"), AsByteSpan("what do ya want for nothing?"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST(crypto_sha2_hmac_sha1_rfc2202_case2) {
  const auto digest = HmacSha1(AsByteSpan("Jefe"), AsByteSpan("what do ya want for nothing?"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
}

TEST(crypto_sha2_constant_time_equal) {
  const std::array<std::uint8_t, 4> lhs{1, 2, 3, 4};
  const std::array<std::uint8_t, 4> rhs{1, 2, 3, 4};
  const std::array<std::uint8_t, 4> different{1, 2, 3, 5};
  CHECK(ConstantTimeEqual(MakeSpan(lhs.data(), lhs.size()), MakeSpan(rhs.data(), rhs.size())));
  CHECK(!ConstantTimeEqual(MakeSpan(lhs.data(), lhs.size()),
                           MakeSpan(different.data(), different.size())));
  CHECK(!ConstantTimeEqual(MakeSpan(lhs.data(), 3), MakeSpan(rhs.data(), 2)));
}
