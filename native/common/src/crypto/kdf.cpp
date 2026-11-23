// HKDF-SHA256 实现（RFC 5869）。
//
// 结构：Extract（HMAC(salt, ikm) → PRK）+ Expand（T(i) = HMAC(PRK, T(i-1)|info|i)）。
// 实现刻意保持直白：不做长度相关的特殊优化，输出长度上限由 RFC 的 1 字节计数器决定。

#include "nycdesk/crypto/kdf.hpp"

#include <algorithm>
#include <array>
#include <vector>

#include "nycdesk/crypto/sha2.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::size_t kSha256Length = 32;
constexpr std::size_t kMaxOutput = 255 * kSha256Length;

void SecureZero(std::uint8_t* data, std::size_t size) {
  volatile std::uint8_t* cursor = data;
  for (std::size_t index = 0; index < size; ++index) {
    cursor[index] = 0;
  }
}

}  // namespace

Status HkdfSha256(ByteSpan ikm, ByteSpan salt, ByteSpan info, std::uint8_t* out,
                  std::size_t out_len) {
  if (out_len > kMaxOutput || (out_len != 0 && out == nullptr)) {
    return Status::InvalidArgument;
  }
  if (ikm.size != 0 && ikm.data == nullptr) {
    return Status::InvalidArgument;
  }
  if (salt.size != 0 && salt.data == nullptr) {
    return Status::InvalidArgument;
  }
  if (info.size != 0 && info.data == nullptr) {
    return Status::InvalidArgument;
  }

  // Extract：salt 为空时按 RFC 5869 用 HashLen 个零字节。
  const std::array<std::uint8_t, kSha256Length> zero_salt{};
  const ByteSpan effective_salt =
      salt.size == 0 ? MakeSpan(zero_salt.data(), zero_salt.size()) : salt;
  Sha256Digest prk = HmacSha256(effective_salt, ikm);
  std::array<std::uint8_t, kSha256Length> previous{};
  std::size_t previous_len = 0;
  std::size_t written = 0;
  std::uint8_t counter = 1;
  while (written < out_len) {
    std::vector<std::uint8_t> message;
    message.reserve(previous_len + info.size + 1);
    message.insert(message.end(), previous.begin(),
                   previous.begin() + static_cast<std::ptrdiff_t>(previous_len));
    if (info.size != 0) {
      message.insert(message.end(), info.data, info.data + info.size);
    }
    message.push_back(counter);

    const Sha256Digest block = HmacSha256(MakeSpan(prk.data(), prk.size()),
                                          MakeSpan(message.data(), message.size()));
    const std::size_t take = std::min(kSha256Length, out_len - written);
    std::copy(block.begin(), block.begin() + static_cast<std::ptrdiff_t>(take),
              out + written);
    written += take;
    previous = block;
    previous_len = kSha256Length;
    ++counter;
  }

  // 不把中间量留给后续栈复用。
  SecureZero(prk.data(), prk.size());
  SecureZero(previous.data(), previous.size());
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk
