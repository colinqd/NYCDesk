// TOFU pin 存储实现：一个文件只存一行 64 位十六进制 SHA-256。
//
// 读取时容忍行尾的换行/空白（编辑器会加），但拒绝多行、空文件、非法字符——
// 「文件坏了」必须报错，不能当成空 pin 静默重建。

#include "nycdesk/crypto/pin_store.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::size_t kPinHexLength = 64;

bool IsHexDigit(char character) {
  return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
         (character >= 'A' && character <= 'F');
}

char ToLowerAscii(char character) {
  if (character >= 'A' && character <= 'Z') {
    return static_cast<char>(character - 'A' + 'a');
  }
  return character;
}

bool IsSpace(char character) {
  return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

Status NormalizeObserved(std::string_view observed, std::string* out) {
  if (observed.size() != kPinHexLength) {
    return Status::InvalidArgument;
  }
  std::string normalized(observed);
  for (char& character : normalized) {
    if (!IsHexDigit(character)) {
      return Status::InvalidArgument;
    }
    character = ToLowerAscii(character);
  }
  *out = normalized;
  return Status::Ok;
}

Status ReadPinFile(const std::string& path, std::string* out) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return Status::IoError;
  }
  const std::string content((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
  if (input.bad()) {
    return Status::IoError;
  }

  std::size_t begin = 0;
  while (begin < content.size() && IsSpace(content[begin])) {
    ++begin;
  }
  std::size_t end = content.size();
  while (end > begin && IsSpace(content[end - 1])) {
    --end;
  }
  const std::string trimmed = content.substr(begin, end - begin);
  if (trimmed.size() != kPinHexLength) {
    return Status::InvalidArgument;  // 空文件 / 多行 / 字段数不对
  }
  std::string normalized;
  const Status status = NormalizeObserved(trimmed, &normalized);
  if (!IsOk(status)) {
    return status;
  }
  *out = normalized;
  return Status::Ok;
}

Status WritePinFile(const std::string& path, const std::string& pin) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return Status::IoError;
  }
  output << pin << '\n';
  output.flush();
  if (!output) {
    return Status::IoError;
  }
  return Status::Ok;
}

// 不存在 → false；存在 → true；出错（权限等）→ 返回 IoError。
Status FileExists(const std::string& path, bool* exists) {
  std::error_code error;
  *exists = std::filesystem::exists(path, error);
  if (error) {
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace

Status LoadOrCreate(const std::string& path, std::string_view observed_hex, bool* matched) {
  if (matched == nullptr) {
    return Status::InvalidArgument;
  }
  *matched = false;
  std::string observed;
  Status status = NormalizeObserved(observed_hex, &observed);
  if (!IsOk(status)) {
    return status;
  }

  bool exists = false;
  status = FileExists(path, &exists);
  if (!IsOk(status)) {
    return status;
  }
  if (!exists) {
    status = WritePinFile(path, observed);
    if (!IsOk(status)) {
      return status;
    }
    *matched = true;  // 首次信任
    return Status::Ok;
  }

  std::string stored;
  status = ReadPinFile(path, &stored);
  if (!IsOk(status)) {
    return status;
  }
  *matched = stored == observed;
  return Status::Ok;
}

Status Verify(const std::string& path, std::string_view observed_hex, bool* matched) {
  if (matched == nullptr) {
    return Status::InvalidArgument;
  }
  *matched = false;
  std::string observed;
  Status status = NormalizeObserved(observed_hex, &observed);
  if (!IsOk(status)) {
    return status;
  }

  bool exists = false;
  status = FileExists(path, &exists);
  if (!IsOk(status)) {
    return status;
  }
  if (!exists) {
    return Status::NotFound;
  }

  std::string stored;
  status = ReadPinFile(path, &stored);
  if (!IsOk(status)) {
    return status;
  }
  *matched = stored == observed;
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk
