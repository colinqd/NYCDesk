// 平台 CSPRNG 实现（见头文件）。本文件与 crypto/secure_file.cpp 是 native/common 里
// 仅有的两个 include 平台头的 TU：随机源与文件 ACL 没有平台中立的实现。

#include "nycdesk/crypto/random.hpp"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <bcrypt.h>

namespace nycdesk {
namespace crypto {

Status RandomBytes(std::uint8_t* out, std::size_t size) {
  if (size == 0) {
    return Status::Ok;
  }
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  // BCryptGenRandom 的 cbBuffer 是 ULONG：单次分块，避免 size_t → ULONG 截断。
  constexpr std::size_t kMaxChunk = 0x10000000u;
  std::size_t offset = 0;
  while (offset < size) {
    const std::size_t chunk = size - offset < kMaxChunk ? size - offset : kMaxChunk;
    const NTSTATUS status = ::BCryptGenRandom(nullptr, out + offset, static_cast<ULONG>(chunk),
                                              BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(status)) {
      return Status::Internal;
    }
    offset += chunk;
  }
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk

#else

#include <cerrno>
#include <sys/random.h>

namespace nycdesk {
namespace crypto {

Status RandomBytes(std::uint8_t* out, std::size_t size) {
  if (size == 0) {
    return Status::Ok;
  }
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  constexpr std::size_t kMaxChunk = 1u << 25;  // getrandom 单次上限 32 MiB - 1
  std::size_t offset = 0;
  while (offset < size) {
    const std::size_t chunk = size - offset < kMaxChunk ? size - offset : kMaxChunk;
    const ssize_t got = ::getrandom(out + offset, chunk, 0);
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      return Status::Internal;
    }
    offset += static_cast<std::size_t>(got);
  }
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk

#endif
