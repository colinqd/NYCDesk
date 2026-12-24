// TOFU pin 存储实现：一个文件只存一行 64 位十六进制 SHA-256。
//
// 读取时容忍行尾的换行/空白（编辑器会加），但拒绝多行、空文件、非法字符——
// 「文件坏了」必须报错，不能当成空 pin 静默重建。
//
// P1-4 加固：
//   * 原子写（crypto/secure_file）：同目录临时文件 + rename 替换，读者不会看到半成品；
//   * 首次创建互斥：FileLock 串行化并发首连；持锁后复查，别人先写入就改为比对，
//     **绝不覆盖**已有 pin；拿不到锁返回 Busy（不静默跳过）；
//   * 文件 ACL：仅当前用户可写、SYSTEM 可读写、Administrators 只读（Windows）；
//     POSIX 0600。设置失败按 IoError 处理，不降级。

#include "nycdesk/crypto/pin_store.hpp"

#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/secure_file.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::size_t kPinHexLength = 64;
constexpr std::uint32_t kCreateLockTimeoutMs = 2000;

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

Status NormalizePin(std::string_view text, std::string* out) {
  if (text.size() != kPinHexLength) {
    return Status::InvalidArgument;
  }
  std::string normalized(text);
  for (char& character : normalized) {
    if (!IsHexDigit(character)) {
      return Status::InvalidArgument;
    }
    character = ToLowerAscii(character);
  }
  *out = normalized;
  return Status::Ok;
}

// 读文件并归一化成小写 pin。文件不存在 → NotFound；内容不是恰好一行 64 位 hex →
// InvalidArgument；读写失败 → IoError。
Status LoadNormalized(const std::string& path, std::string* out) {
  std::string content;
  const Status status = ReadWholeFile(path, &content);
  if (!IsOk(status)) {
    return status;
  }

  std::size_t begin = 0;
  while (begin < content.size() && IsSpace(content[begin])) {
    ++begin;
  }
  std::size_t end = content.size();
  while (end > begin && IsSpace(content[end - 1])) {
    --end;
  }
  const std::string_view trimmed(content.data() + begin, end - begin);
  return NormalizePin(trimmed, out);  // 空文件 / 多行 / 字段数不对都走这里
}

}  // namespace

Status LoadOrCreate(const std::string& path, std::string_view observed_hex, bool* matched,
                    bool* created) {
  if (matched == nullptr) {
    return Status::InvalidArgument;
  }
  *matched = false;
  if (created != nullptr) {
    *created = false;
  }
  std::string observed;
  Status status = NormalizePin(observed_hex, &observed);
  if (!IsOk(status)) {
    return status;
  }

  // 常见路径：文件已存在，只读比对（不需要锁；rename 替换对读者是原子的）。
  std::string stored;
  status = LoadNormalized(path, &stored);
  if (IsOk(status)) {
    *matched = stored == observed;
    return Status::Ok;
  }
  if (status != Status::NotFound) {
    return status;  // 损坏/权限/IO 一律上抛，不静默重建
  }

  // 首次信任：跨进程串行化，避免两个首连各写一份。
  FileLock lock;
  status = lock.Acquire(path, kCreateLockTimeoutMs);
  if (!IsOk(status)) {
    return status;  // Busy：调用方稍后重试
  }
  status = LoadNormalized(path, &stored);
  if (IsOk(status)) {
    *matched = stored == observed;  // 别的进程抢先写入：只比对，不覆盖
    return Status::Ok;
  }
  if (status != Status::NotFound) {
    return status;
  }

  status = WriteFileAtomically(path, std::string(observed) + "\n");
  if (!IsOk(status)) {
    return status;
  }
  *matched = true;  // 首次信任
  if (created != nullptr) {
    *created = true;  // 只有真正写入的这一方才是首次信任
  }
  return Status::Ok;
}

Status Verify(const std::string& path, std::string_view observed_hex, bool* matched) {
  if (matched == nullptr) {
    return Status::InvalidArgument;
  }
  *matched = false;
  std::string observed;
  Status status = NormalizePin(observed_hex, &observed);
  if (!IsOk(status)) {
    return status;
  }

  std::string stored;
  status = LoadNormalized(path, &stored);
  if (!IsOk(status)) {
    return status;
  }
  *matched = stored == observed;
  return Status::Ok;
}

Status Read(const std::string& path, std::string* pin) {
  if (pin == nullptr) {
    return Status::InvalidArgument;
  }
  // 走同一条归一化读取路径：坏文件在这里就是 InvalidArgument，不会被当成"没有记录"。
  return LoadNormalized(path, pin);
}

}  // namespace crypto
}  // namespace nycdesk
