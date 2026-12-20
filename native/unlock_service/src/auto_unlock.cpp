// 自动解锁凭据文件的编解码（纯逻辑，无平台头）。
//
// 布局（小端）：magic(8) | version(1) | flags(1) | reserved(2) | secret_len(4) | secret。
// 为什么长度是显式的：解码要在「不猜」的前提下判断尾随字节；靠「剩下的都是密文」
// 会把一个被追加了垃圾的文件读成合法凭据。

#include "nycdesk/unlock/auto_unlock.hpp"

#include <algorithm>

#include "nycdesk/unlock/service_json.hpp"

namespace nycdesk {
namespace unlock {
namespace {

constexpr std::uint8_t kFlagEnabled = 0x01;
constexpr std::uint8_t kFlagLearned = 0x02;
constexpr std::uint8_t kKnownFlags = kFlagEnabled | kFlagLearned;

void PushU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void PushU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

std::uint16_t ReadU16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>(data[0] | (static_cast<std::uint16_t>(data[1]) << 8));
}

std::uint32_t ReadU32(const std::uint8_t* data) {
  return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8) |
         (static_cast<std::uint32_t>(data[2]) << 16) | (static_cast<std::uint32_t>(data[3]) << 24);
}

}  // namespace

Status EncodeAutoUnlockFile(const AutoUnlockCredential& credential,
                            std::vector<std::uint8_t>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  // learned 与密文必须同源：learned=true 但没有密文，宿主会拿着空口令去撞账户锁定策略；
  // 有密文但 learned=false，用户会以为「还没学到」而重学一次，覆盖掉能用的那份。
  if (credential.learned != !credential.secret.empty()) {
    return Status::InvalidArgument;
  }
  if (credential.secret.size() > kMaxAutoUnlockSecretBytes) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> encoded;
  encoded.reserve(kAutoUnlockHeaderBytes + credential.secret.size());
  encoded.insert(encoded.end(), kAutoUnlockMagic.begin(), kAutoUnlockMagic.end());
  encoded.push_back(kAutoUnlockFileVersion);
  std::uint8_t flags = 0;
  if (credential.enabled) flags |= kFlagEnabled;
  if (credential.learned) flags |= kFlagLearned;
  encoded.push_back(flags);
  PushU16(&encoded, 0);
  PushU32(&encoded, static_cast<std::uint32_t>(credential.secret.size()));
  encoded.insert(encoded.end(), credential.secret.begin(), credential.secret.end());
  *out = std::move(encoded);
  return Status::Ok;
}

Status DecodeAutoUnlockFile(ByteSpan in, AutoUnlockCredential* out) {
  if (out == nullptr || IsEmpty(in) || in.size < kAutoUnlockHeaderBytes) {
    return Status::InvalidArgument;
  }
  const std::uint8_t* data = in.data;
  if (!std::equal(kAutoUnlockMagic.begin(), kAutoUnlockMagic.end(), data)) {
    return Status::InvalidArgument;
  }
  if (data[kAutoUnlockMagicBytes] != kAutoUnlockFileVersion) {
    return Status::InvalidArgument;
  }
  const std::uint8_t flags = data[kAutoUnlockMagicBytes + 1];
  if ((flags & static_cast<std::uint8_t>(~kKnownFlags)) != 0) {
    return Status::InvalidArgument;
  }
  if (ReadU16(data + kAutoUnlockMagicBytes + 2) != 0) {
    return Status::InvalidArgument;
  }
  const std::uint32_t secret_len = ReadU32(data + kAutoUnlockMagicBytes + 4);
  if (secret_len > kMaxAutoUnlockSecretBytes ||
      in.size != kAutoUnlockHeaderBytes + secret_len) {
    return Status::InvalidArgument;
  }
  const bool learned = (flags & kFlagLearned) != 0;
  if (learned != (secret_len > 0)) {
    return Status::InvalidArgument;
  }
  AutoUnlockCredential credential;
  credential.enabled = (flags & kFlagEnabled) != 0;
  credential.learned = learned;
  credential.secret.assign(data + kAutoUnlockHeaderBytes, data + in.size);
  *out = std::move(credential);
  return Status::Ok;
}

bool AutoUnlockLearningArmed(const AutoUnlockCredential& credential) noexcept {
  return credential.enabled && !credential.learned;
}

bool AutoUnlockMarkLearned(AutoUnlockCredential* credential,
                           const std::vector<std::uint8_t>& secret) noexcept {
  if (credential == nullptr || secret.empty() || secret.size() > kMaxAutoUnlockSecretBytes) {
    return false;
  }
  if (!AutoUnlockLearningArmed(*credential)) {
    return false;
  }
  credential->secret = secret;
  credential->learned = true;
  return true;
}

std::string AutoUnlockStatusJson(const AutoUnlockCredential& credential, bool available,
                                 const std::string& reason, bool stale) {
  // 四个维度分开报：enabled（用户开关）、learned（学到手没有）、available（此刻能不能真解锁）、
  // stale（存的口令已经被连续失败否决）。合成一个值，界面就只能说「不可用」。
  std::string out = "{\"enabled\":";
  out += credential.enabled ? "true" : "false";
  out += ",\"learned\":";
  out += credential.learned ? "true" : "false";
  out += available ? ",\"available\":true" : ",\"available\":false";
  out += stale ? ",\"stale\":true" : ",\"stale\":false";
  out += ",\"reason\":\"";
  out += JsonEscape(reason);
  out += "\"}\n";
  return out;
}

}  // namespace unlock
}  // namespace nycdesk
