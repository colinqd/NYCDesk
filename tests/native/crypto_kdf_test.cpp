// 密码学原语的 KAT：SHA-256（NIST）、SHA-1、HMAC（RFC 4231 / RFC 2202）、HKDF（RFC 5869）。
//
// 这些向量是「本地 vendored 实现」被允许存在的前提：只要有一个字节不对，测试就红。

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/kdf.hpp"
#include "nycdesk/crypto/sha2.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::crypto::AsByteSpan;
using nycdesk::crypto::ConstantTimeEqual;
using nycdesk::crypto::HkdfSha256;
using nycdesk::crypto::HmacSha1;
using nycdesk::crypto::HmacSha256;
using nycdesk::crypto::Sha1;
using nycdesk::crypto::Sha256;

int HexValue(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  return -1;
}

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

std::vector<std::uint8_t> HexToBytes(std::string_view hex) {
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
    out.push_back(static_cast<std::uint8_t>((HexValue(hex[index]) << 4) | HexValue(hex[index + 1])));
  }
  return out;
}

std::vector<std::uint8_t> Repeat(std::uint8_t value, std::size_t count) {
  return std::vector<std::uint8_t>(count, value);
}

std::vector<std::uint8_t> Sequence(std::uint8_t first, std::uint8_t last) {
  std::vector<std::uint8_t> out;
  for (unsigned value = first; value <= last; ++value) {
    out.push_back(static_cast<std::uint8_t>(value));
  }
  return out;
}

ByteSpan SpanOf(const std::vector<std::uint8_t>& bytes) {
  return MakeSpan(bytes.data(), bytes.size());
}

std::string RunHkdf(ByteSpan ikm, ByteSpan salt, ByteSpan info, std::size_t length) {
  std::vector<std::uint8_t> out(length);
  const Status status = HkdfSha256(ikm, salt, info, out.data(), out.size());
  CHECK_EQ(status, Status::Ok);
  return ToHex(MakeSpan(out.data(), out.size()));
}

}  // namespace

// ---------------------------------------------------------------------------
// SHA-256 / SHA-1
// ---------------------------------------------------------------------------

TEST(crypto_kdf_sha256_nist_vectors) {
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

TEST(crypto_kdf_sha1_abc) {
  const auto digest = Sha1(AsByteSpan("abc"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "a9993e364706816aba3e25717850c26c9cd0d89d");
}

// ---------------------------------------------------------------------------
// HMAC
// ---------------------------------------------------------------------------

TEST(crypto_kdf_hmac_sha256_rfc4231_case2) {
  const auto digest = HmacSha256(AsByteSpan("Jefe"), AsByteSpan("what do ya want for nothing?"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST(crypto_kdf_hmac_sha1_rfc2202_case2) {
  const auto digest = HmacSha1(AsByteSpan("Jefe"), AsByteSpan("what do ya want for nothing?"));
  CHECK_EQ(ToHex(MakeSpan(digest.data(), digest.size())),
           "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
}

TEST(crypto_kdf_constant_time_equal) {
  const std::array<std::uint8_t, 4> lhs{1, 2, 3, 4};
  const std::array<std::uint8_t, 4> rhs{1, 2, 3, 4};
  const std::array<std::uint8_t, 4> different{1, 2, 3, 5};
  CHECK(ConstantTimeEqual(MakeSpan(lhs.data(), lhs.size()), MakeSpan(rhs.data(), rhs.size())));
  CHECK(!ConstantTimeEqual(MakeSpan(lhs.data(), lhs.size()),
                           MakeSpan(different.data(), different.size())));
  CHECK(!ConstantTimeEqual(MakeSpan(lhs.data(), 3), MakeSpan(rhs.data(), 2)));
}

// ---------------------------------------------------------------------------
// HKDF-SHA256（RFC 5869 附录 A）
// ---------------------------------------------------------------------------

TEST(crypto_kdf_hkdf_rfc5869_case1) {
  const auto ikm = Repeat(0x0b, 22);
  const auto salt = HexToBytes("000102030405060708090a0b0c");
  const auto info = HexToBytes("f0f1f2f3f4f5f6f7f8f9");
  const std::string expected =
      "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
      "34007208d5b887185865";
  CHECK_EQ(RunHkdf(SpanOf(ikm), SpanOf(salt), SpanOf(info), 42), expected);
}

TEST(crypto_kdf_hkdf_rfc5869_case2) {
  const auto ikm = Sequence(0x00, 0x4f);
  const auto salt = Sequence(0x60, 0xaf);
  const auto info = Sequence(0xb0, 0xff);
  const std::string expected =
      "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
      "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
      "cc30c58179ec3e87c14c01d5c1f3434f1d87";
  CHECK_EQ(RunHkdf(SpanOf(ikm), SpanOf(salt), SpanOf(info), 82), expected);
}

TEST(crypto_kdf_hkdf_rfc5869_case3) {
  const auto ikm = Repeat(0x0b, 22);
  const std::string expected =
      "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
      "9d201395faa4b61a96c8";
  CHECK_EQ(RunHkdf(SpanOf(ikm), ByteSpan{}, ByteSpan{}, 42), expected);
}

TEST(crypto_kdf_hkdf_rejects_bad_arguments) {
  std::uint8_t buffer[8] = {};
  CHECK_EQ(HkdfSha256(ByteSpan{}, ByteSpan{}, ByteSpan{}, nullptr, 1),
           Status::InvalidArgument);
  CHECK_EQ(HkdfSha256(ByteSpan{}, ByteSpan{}, ByteSpan{}, buffer, 255 * 32 + 1),
           Status::InvalidArgument);
  // 0 长度允许 out == nullptr。
  CHECK_EQ(HkdfSha256(ByteSpan{}, ByteSpan{}, ByteSpan{}, nullptr, 0), Status::Ok);
}
