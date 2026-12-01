// vendored 原语的本地替身：SHA-256 / SHA-1 / HMAC 实现。
//
// SHA-1 路径仅用于复现 RFC 5054 附录 B 的 KAT；生产默认 SHA-256。
// 上线安全评审前替换为审计库实现；本文件以外的代码只见 sha2.hpp 的 API。

#include "nycdesk/crypto/sha2.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace nycdesk {
namespace crypto {
namespace {

inline std::uint32_t RotateRight(std::uint32_t value, unsigned bits) {
  return (value >> bits) | (value << (32u - bits));
}

inline std::uint32_t RotateLeft(std::uint32_t value, unsigned bits) {
  return (value << bits) | (value >> (32u - bits));
}

constexpr std::uint32_t kSha256RoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

void FillZeros(std::uint8_t* data, std::size_t size) {
  for (std::size_t index = 0; index < size; ++index) {
    data[index] = 0;
  }
}

class Sha256Stream {
 public:
  Sha256Stream()
      : state_{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu,
               0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u} {}

  void Update(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
      return;
    }
    total_bytes_ += size;
    std::size_t offset = 0;
    if (buffer_len_ != 0) {
      const std::size_t needed = 64 - buffer_len_;
      const std::size_t take = size < needed ? size : needed;
      std::memcpy(buffer_.data() + buffer_len_, data, take);
      buffer_len_ += take;
      offset += take;
      if (buffer_len_ == 64) {
        Transform(buffer_.data());
        buffer_len_ = 0;
      }
    }
    while (size - offset >= 64) {
      Transform(data + offset);
      offset += 64;
    }
    if (offset < size) {
      std::memcpy(buffer_.data(), data + offset, size - offset);
      buffer_len_ = size - offset;
    }
  }

  Sha256Digest Finish() {
    const std::uint64_t bit_length = total_bytes_ * 8;
    buffer_[buffer_len_++] = 0x80;
    if (buffer_len_ > 56) {
      FillZeros(buffer_.data() + buffer_len_, 64 - buffer_len_);
      Transform(buffer_.data());
      buffer_len_ = 0;
    }
    FillZeros(buffer_.data() + buffer_len_, 56 - buffer_len_);
    for (std::size_t index = 0; index < 8; ++index) {
      buffer_[56 + index] = static_cast<std::uint8_t>(bit_length >> (56 - 8 * index));
    }
    Transform(buffer_.data());

    Sha256Digest digest{};
    for (std::size_t index = 0; index < 8; ++index) {
      digest[4 * index] = static_cast<std::uint8_t>(state_[index] >> 24);
      digest[4 * index + 1] = static_cast<std::uint8_t>(state_[index] >> 16);
      digest[4 * index + 2] = static_cast<std::uint8_t>(state_[index] >> 8);
      digest[4 * index + 3] = static_cast<std::uint8_t>(state_[index]);
    }
    return digest;
  }

 private:
  void Transform(const std::uint8_t* block) {
    std::uint32_t schedule[64];
    for (std::size_t index = 0; index < 16; ++index) {
      schedule[index] = (static_cast<std::uint32_t>(block[4 * index]) << 24) |
                        (static_cast<std::uint32_t>(block[4 * index + 1]) << 16) |
                        (static_cast<std::uint32_t>(block[4 * index + 2]) << 8) |
                        static_cast<std::uint32_t>(block[4 * index + 3]);
    }
    for (std::size_t index = 16; index < 64; ++index) {
      const std::uint32_t s0 = RotateRight(schedule[index - 15], 7) ^
                               RotateRight(schedule[index - 15], 18) ^
                               (schedule[index - 15] >> 3);
      const std::uint32_t s1 = RotateRight(schedule[index - 2], 17) ^
                               RotateRight(schedule[index - 2], 19) ^
                               (schedule[index - 2] >> 10);
      schedule[index] = schedule[index - 16] + s0 + schedule[index - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t index = 0; index < 64; ++index) {
      const std::uint32_t s1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
      const std::uint32_t choice = (e & f) ^ (~e & g);
      const std::uint32_t temp1 = h + s1 + choice + kSha256RoundConstants[index] +
                                  schedule[index];
      const std::uint32_t s0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
      const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + majority;
      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<std::uint32_t, 8> state_;
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_len_{0};
  std::uint64_t total_bytes_{0};
};

class Sha1Stream {
 public:
  Sha1Stream()
      : state_{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u} {}

  void Update(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
      return;
    }
    total_bytes_ += size;
    std::size_t offset = 0;
    if (buffer_len_ != 0) {
      const std::size_t needed = 64 - buffer_len_;
      const std::size_t take = size < needed ? size : needed;
      std::memcpy(buffer_.data() + buffer_len_, data, take);
      buffer_len_ += take;
      offset += take;
      if (buffer_len_ == 64) {
        Transform(buffer_.data());
        buffer_len_ = 0;
      }
    }
    while (size - offset >= 64) {
      Transform(data + offset);
      offset += 64;
    }
    if (offset < size) {
      std::memcpy(buffer_.data(), data + offset, size - offset);
      buffer_len_ = size - offset;
    }
  }

  Sha1Digest Finish() {
    const std::uint64_t bit_length = total_bytes_ * 8;
    buffer_[buffer_len_++] = 0x80;
    if (buffer_len_ > 56) {
      FillZeros(buffer_.data() + buffer_len_, 64 - buffer_len_);
      Transform(buffer_.data());
      buffer_len_ = 0;
    }
    FillZeros(buffer_.data() + buffer_len_, 56 - buffer_len_);
    for (std::size_t index = 0; index < 8; ++index) {
      buffer_[56 + index] = static_cast<std::uint8_t>(bit_length >> (56 - 8 * index));
    }
    Transform(buffer_.data());

    Sha1Digest digest{};
    for (std::size_t index = 0; index < 5; ++index) {
      digest[4 * index] = static_cast<std::uint8_t>(state_[index] >> 24);
      digest[4 * index + 1] = static_cast<std::uint8_t>(state_[index] >> 16);
      digest[4 * index + 2] = static_cast<std::uint8_t>(state_[index] >> 8);
      digest[4 * index + 3] = static_cast<std::uint8_t>(state_[index]);
    }
    return digest;
  }

 private:
  void Transform(const std::uint8_t* block) {
    std::uint32_t schedule[80];
    for (std::size_t index = 0; index < 16; ++index) {
      schedule[index] = (static_cast<std::uint32_t>(block[4 * index]) << 24) |
                        (static_cast<std::uint32_t>(block[4 * index + 1]) << 16) |
                        (static_cast<std::uint32_t>(block[4 * index + 2]) << 8) |
                        static_cast<std::uint32_t>(block[4 * index + 3]);
    }
    for (std::size_t index = 16; index < 80; ++index) {
      schedule[index] = RotateLeft(schedule[index - 3] ^ schedule[index - 8] ^
                                       schedule[index - 14] ^ schedule[index - 16],
                                   1);
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];

    for (std::size_t index = 0; index < 80; ++index) {
      std::uint32_t f = 0;
      std::uint32_t k = 0;
      if (index < 20) {
        f = (b & c) | (~b & d);
        k = 0x5a827999u;
      } else if (index < 40) {
        f = b ^ c ^ d;
        k = 0x6ed9eba1u;
      } else if (index < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8f1bbcdcu;
      } else {
        f = b ^ c ^ d;
        k = 0xca62c1d6u;
      }
      const std::uint32_t temp = RotateLeft(a, 5) + f + e + k + schedule[index];
      e = d;
      d = c;
      c = RotateLeft(b, 30);
      b = a;
      a = temp;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
  }

  std::array<std::uint32_t, 5> state_;
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_len_{0};
  std::uint64_t total_bytes_{0};
};

template <typename Digest, std::size_t BlockSize, typename HashFunction>
Digest Hmac(ByteSpan key, ByteSpan message, HashFunction hash) {
  std::array<std::uint8_t, BlockSize> block{};
  if (key.size > BlockSize) {
    const Digest hashed_key = hash(key);
    std::memcpy(block.data(), hashed_key.data(), hashed_key.size());
  } else if (key.size != 0) {
    std::memcpy(block.data(), key.data, key.size);
  }

  std::array<std::uint8_t, BlockSize> inner_pad{};
  std::array<std::uint8_t, BlockSize> outer_pad{};
  for (std::size_t index = 0; index < BlockSize; ++index) {
    inner_pad[index] = static_cast<std::uint8_t>(block[index] ^ 0x36u);
    outer_pad[index] = static_cast<std::uint8_t>(block[index] ^ 0x5cu);
  }

  std::vector<std::uint8_t> inner(BlockSize + message.size);
  std::memcpy(inner.data(), inner_pad.data(), BlockSize);
  if (message.size != 0) {
    std::memcpy(inner.data() + BlockSize, message.data, message.size);
  }
  const Digest inner_digest = hash(MakeSpan(inner.data(), inner.size()));

  std::vector<std::uint8_t> outer(BlockSize + inner_digest.size());
  std::memcpy(outer.data(), outer_pad.data(), BlockSize);
  std::memcpy(outer.data() + BlockSize, inner_digest.data(), inner_digest.size());
  return hash(MakeSpan(outer.data(), outer.size()));
}

}  // namespace

// 增量哈希的持有体：Sha256Stream 留在这个 TU 的匿名命名空间里，头文件不出现它的形状。
struct Sha256Hasher::Impl {
  Sha256Stream stream;
};

Sha256Hasher::Sha256Hasher() : impl_(new Impl()) {}

Sha256Hasher::~Sha256Hasher() = default;

Sha256Hasher::Sha256Hasher(Sha256Hasher&& other) noexcept = default;

Sha256Hasher& Sha256Hasher::operator=(Sha256Hasher&& other) noexcept = default;

void Sha256Hasher::Update(ByteSpan input) {
  if (impl_ != nullptr) {
    impl_->stream.Update(input.data, input.size);
  }
}

Sha256Digest Sha256Hasher::Finish() {
  return impl_ == nullptr ? Sha256Digest{} : impl_->stream.Finish();
}

Sha256Digest Sha256(ByteSpan input) {
  Sha256Hasher hasher;
  hasher.Update(input);
  return hasher.Finish();
}

Sha1Digest Sha1(ByteSpan input) {
  Sha1Stream stream;
  stream.Update(input.data, input.size);
  return stream.Finish();
}

Sha256Digest HmacSha256(ByteSpan key, ByteSpan message) {
  return Hmac<Sha256Digest, 64>(key, message, [](ByteSpan data) { return Sha256(data); });
}

Sha1Digest HmacSha1(ByteSpan key, ByteSpan message) {
  return Hmac<Sha1Digest, 64>(key, message, [](ByteSpan data) { return Sha1(data); });
}

bool ConstantTimeEqual(ByteSpan lhs, ByteSpan rhs) noexcept {
  if (lhs.size != rhs.size) {
    return false;
  }
  std::uint8_t difference = 0;
  for (std::size_t index = 0; index < lhs.size; ++index) {
    difference = static_cast<std::uint8_t>(difference | (lhs.data[index] ^ rhs.data[index]));
  }
  return difference == 0;
}

}  // namespace crypto
}  // namespace nycdesk
