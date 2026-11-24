// SRP verifier 落盘实现（见头文件：格式 v1、迁移与失败语义都在那里定义）。

#include "nycdesk/crypto/verifier_store.hpp"

#include <charconv>
#include <string_view>
#include <utility>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/crypto/secure_file.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::uint32_t kSaveLockTimeoutMs = 2000;

std::string ToHex(const std::uint8_t* data, std::size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text(size * 2, '0');
  for (std::size_t index = 0; index < size; ++index) {
    text[index * 2] = kDigits[data[index] >> 4];
    text[index * 2 + 1] = kDigits[data[index] & 0x0f];
  }
  return text;
}

// 严格定长 hex：用 std::from_chars 逐字节解析（不接受符号/空白，大小写均可），
// 解析器不走则整体失败——文件的 hex 字段不允许「部分合法」。
bool FromHex(std::string_view text, std::size_t bytes, std::uint8_t* out) {
  if (text.size() != bytes * 2) {
    return false;
  }
  const char* const begin = text.data();
  for (std::size_t index = 0; index < bytes; ++index) {
    const char* const byte_begin = begin + index * 2;
    const char* const byte_end = byte_begin + 2;
    unsigned value = 0;
    const auto parsed = std::from_chars(byte_begin, byte_end, value, 16);
    if (parsed.ec != std::errc() || parsed.ptr != byte_end) {
      return false;
    }
    out[index] = static_cast<std::uint8_t>(value);
  }
  return true;
}

std::vector<std::string_view> SplitLines(std::string_view content) {
  std::vector<std::string_view> lines;
  std::size_t begin = 0;
  while (begin <= content.size()) {
    const std::size_t newline = content.find('\n', begin);
    const std::size_t end = newline == std::string_view::npos ? content.size() : newline;
    std::string_view line = content.substr(begin, end - begin);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.push_back(line);
    if (newline == std::string_view::npos) {
      break;
    }
    begin = newline + 1;
  }
  return lines;
}

// 严格的 "key value"：恰好一个空格，键值非空。
bool SplitField(std::string_view line, std::string_view* key, std::string_view* value) {
  const std::size_t space = line.find(' ');
  if (space == std::string_view::npos || space == 0 || space + 1 >= line.size()) {
    return false;
  }
  if (line.find(' ', space + 1) != std::string_view::npos) {
    return false;
  }
  *key = line.substr(0, space);
  *value = line.substr(space + 1);
  return true;
}

// 版本门禁：不认识就 NotSupported；非数字/缺字段算损坏。
Status ParseVersionLine(std::string_view line) {
  std::string_view key;
  std::string_view value;
  if (!SplitField(line, &key, &value) || key != "NYCVERIFIER") {
    return Status::InvalidArgument;
  }
  for (char character : value) {
    if (character < '0' || character > '9') {
      return Status::InvalidArgument;
    }
  }
  return value == "1" ? Status::Ok : Status::NotSupported;
}

// 只接受生产组；1024 位组与未知组都不落盘（见头文件）。
Status ParseGroup(std::string_view text, SrpGroup* out) {
  if (text == "rfc5054-2048") {
    *out = SrpGroup::Rfc5054_2048;
    return Status::Ok;
  }
  return Status::NotSupported;
}

// sha1 只用于 KAT，不允许进入持久化配置。
Status ParseHash(std::string_view text, SrpHash* out) {
  if (text == "sha256") {
    *out = SrpHash::Sha256;
    return Status::Ok;
  }
  return Status::NotSupported;
}

Status Serialize(const SrpVerifierRecord& record, std::string* out) {
  if (record.group != SrpGroup::Rfc5054_2048 || record.hash != SrpHash::Sha256) {
    return Status::NotSupported;
  }
  std::string text;
  text.reserve(600);
  text += "NYCVERIFIER 1\ngroup rfc5054-2048\nhash sha256\nsalt ";
  text += ToHex(record.salt.data(), record.salt.size());
  text += "\nverifier ";
  text += ToHex(record.verifier.data(), record.verifier.size());
  text += "\n";
  *out = std::move(text);
  return Status::Ok;
}

Status ParseVerifierFile(std::string_view content, SrpVerifierRecord* out) {
  std::vector<std::string_view> lines = SplitLines(content);
  while (!lines.empty() && lines.back().empty()) {
    lines.pop_back();  // 只容忍末尾空行；文件中间的空行/多行都算损坏
  }
  if (lines.size() != 5) {
    return Status::InvalidArgument;
  }

  Status status = ParseVersionLine(lines[0]);
  if (!IsOk(status)) {
    return status;
  }

  std::string_view key;
  std::string_view value;
  SrpGroup group = SrpGroup::Rfc5054_2048;
  if (!SplitField(lines[1], &key, &value) || key != "group") {
    return Status::InvalidArgument;
  }
  status = ParseGroup(value, &group);
  if (!IsOk(status)) {
    return status;
  }

  SrpHash hash = SrpHash::Sha256;
  if (!SplitField(lines[2], &key, &value) || key != "hash") {
    return Status::InvalidArgument;
  }
  status = ParseHash(value, &hash);
  if (!IsOk(status)) {
    return status;
  }

  SrpVerifierRecord record;
  if (!SplitField(lines[3], &key, &value) || key != "salt") {
    return Status::InvalidArgument;
  }
  if (!FromHex(value, record.salt.size(), record.salt.data())) {
    return Status::InvalidArgument;
  }

  if (!SplitField(lines[4], &key, &value) || key != "verifier") {
    return Status::InvalidArgument;
  }
  if (!FromHex(value, record.verifier.size(), record.verifier.data())) {
    return Status::InvalidArgument;
  }
  bool nonzero = false;
  for (std::uint8_t byte : record.verifier) {
    if (byte != 0) {
      nonzero = true;
      break;
    }
  }
  if (!nonzero) {
    return Status::InvalidArgument;  // v = 0 不可能由 ComputeV 产生 → 文件被替换/损坏
  }

  record.group = group;
  record.hash = hash;
  *out = record;
  return Status::Ok;
}

}  // namespace

Status ComputeVerifier(const SrpConfig& config,
                       const std::array<std::uint8_t, kVerifierSaltBytes>& salt,
                       SrpVerifierRecord* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (config.group != SrpGroup::Rfc5054_2048 || config.hash != SrpHash::Sha256) {
    return Status::NotSupported;
  }
  BigUint verifier;
  const Status status =
      srp_detail::ComputeV(config, MakeSpan(salt.data(), salt.size()), &verifier);
  if (!IsOk(status)) {
    return status;
  }
  if (verifier.IsZero()) {
    return Status::Internal;  // 合法口令不会产生 0；出现即上游不变量被破坏
  }
  out->group = config.group;
  out->hash = config.hash;
  out->salt = salt;
  verifier.ToBytes(out->verifier.data());
  return Status::Ok;
}

Status CreateVerifierFile(const std::string& path, const SrpConfig& config,
                          SrpVerifierRecord* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  std::array<std::uint8_t, kVerifierSaltBytes> salt{};
  Status status = RandomBytes(salt.data(), salt.size());
  if (!IsOk(status)) {
    return status;
  }
  SrpVerifierRecord record;
  status = ComputeVerifier(config, salt, &record);
  if (!IsOk(status)) {
    return status;
  }
  status = SaveVerifier(path, record);
  if (!IsOk(status)) {
    return status;
  }
  *out = record;
  return Status::Ok;
}

Status SaveVerifier(const std::string& path, const SrpVerifierRecord& record) {
  std::string text;
  Status status = Serialize(record, &text);
  if (!IsOk(status)) {
    return status;
  }
  FileLock lock;
  status = lock.Acquire(path, kSaveLockTimeoutMs);
  if (!IsOk(status)) {
    return status;
  }
  return WriteFileAtomically(path, text);
}

Status LoadVerifier(const std::string& path, SrpVerifierRecord* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  std::string content;
  const Status status = ReadWholeFile(path, &content);
  if (!IsOk(status)) {
    return status;
  }
  return ParseVerifierFile(content, out);
}

}  // namespace crypto
}  // namespace nycdesk
