// 会话密钥文件（纯逻辑 + 平台默认路径）。
//
// MSVC 把 std::getenv 标成「不安全」（C4996）。这里只读环境变量、立刻拷进 std::string，
// 没有缓冲区可越界；换成 _dupenv_s 等于把一个平台分支塞进共享逻辑，代价大于收益。
// 抑制只在这一个 TU 生效，不动父工程的编译选项。
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "nycdesk/unlock/keyfile.hpp"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "nycdesk/crypto/random.hpp"
#include "nycdesk/crypto/secure_file.hpp"

namespace nycdesk {
namespace unlock {
namespace {

std::string JoinPath(const std::string& directory, const std::string& name) {
  if (directory.empty()) {
    return name;
  }
  const char last = directory.back();
  if (last == '/' || last == '\\') {
    return directory + name;
  }
  return directory + "/" + name;
}

bool EnsureParentDirectory(const std::string& path) {
  const std::filesystem::path parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) {
    return true;
  }
  std::error_code error;
  std::filesystem::create_directories(parent, error);
  // 「已存在」也会置 error 之外的 false，所以按目录是否真的存在判定，不看返回值。
  return std::filesystem::is_directory(parent, error);
}

}  // namespace

std::string DefaultKeyDirectory() {
#ifdef _WIN32
  // 必须是**机器级**目录，不能是 %LOCALAPPDATA%：密钥由宿主（普通用户）生成、由服务
  // （SYSTEM）读取，而 SYSTEM 的 %LOCALAPPDATA% 是 systemprofile 那一份——两边根本
  // 不是同一个文件。表现是服务在跑、管道也建得起来，但每一帧都验签失败，日志里只写
  // 「会话密钥不一致」。%ProgramData% 是这台机器上两者认定为同一路径的地方，DACL 由
  // crypto::WriteFileAtomically 收成「所有者 + SYSTEM」。
  // 找不到 ProgramData 时返回空串而不是回退 LOCALAPPDATA：回退只会把「环境缺变量」
  // 变成每帧 BadMac 的静默故障（NYCD-352 F-11）。
  const char* base = std::getenv("ProgramData");
  if (base == nullptr || base[0] == '\0') {
    return std::string();
  }
  return JoinPath(JoinPath(base, "NYCDesk"), "NYCDeskInput");
#else
  const char* home = std::getenv("HOME");
  if (home == nullptr || home[0] == '\0') {
    return std::string();
  }
  return JoinPath(JoinPath(JoinPath(home, ".cache"), "nycdesk"), "input");
#endif
}

std::string KeyPathInDirectory(const std::string& directory, int session_id) {
  return JoinPath(directory, "session-" + std::to_string(session_id) + ".key");
}

std::string KeyPathForSession(int session_id) {
  const std::string directory = DefaultKeyDirectory();
  if (directory.empty()) {
    return std::string();
  }
  return KeyPathInDirectory(directory, session_id);
}

Status LoadSessionKey(const std::string& path, HmacKey* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  std::string content;
  const Status read = crypto::ReadWholeFile(path, &content);
  if (read != Status::Ok) {
    return read;
  }
  if (content.size() != kSessionKeyBytes) {
    // 长度不对说明文件被换过/写了一半：这是「身份不可用」，不能靠猜补齐继续跑。
    return Status::Internal;
  }
  HmacKey key;
  for (std::size_t index = 0; index < kSessionKeyBytes; ++index) {
    key.bytes[index] = static_cast<std::uint8_t>(content[index]);
  }
  *out = key;
  return Status::Ok;
}

Status StoreSessionKey(const std::string& path, const HmacKey& key) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  if (!EnsureParentDirectory(path)) {
    return Status::IoError;
  }
  // WriteFileAtomically 用 binary 写，32 字节原样落盘；它同时负责把 DACL 收窄成
  // 「所有者 + SYSTEM」，服务以 SYSTEM 读得到、同机别的普通用户读不到。
  const std::string_view content(reinterpret_cast<const char*>(key.bytes.data()), key.bytes.size());
  return crypto::WriteFileAtomically(path, content);
}

Status CreateSessionKey(const std::string& path, HmacKey* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  HmacKey key;
  const Status random = crypto::RandomBytes(key.bytes.data(), key.bytes.size());
  if (random != Status::Ok) {
    return random;
  }
  const Status stored = StoreSessionKey(path, key);
  if (stored != Status::Ok) {
    return stored;
  }
  *out = key;
  return Status::Ok;
}

Status LoadOrCreateSessionKey(int session_id, HmacKey* out, std::string* detail) {
  if (out == nullptr || session_id < 0) {
    return Status::InvalidArgument;
  }
  const std::string path = KeyPathForSession(session_id);
  if (path.empty()) {
    if (detail != nullptr) {
#ifdef _WIN32
      *detail = "找不到会话密钥目录（环境变量 ProgramData 未设置，宿主与服务无法共用同一份密钥）";
#else
      *detail = "找不到会话密钥目录（环境变量 HOME 未设置）";
#endif
    }
    return Status::NotFound;
  }
  Status loaded = LoadSessionKey(path, out);
  if (loaded == Status::NotFound) {
    loaded = CreateSessionKey(path, out);
  }
  if (loaded != Status::Ok && detail != nullptr) {
    *detail = std::string("会话密钥不可用（") + StatusName(loaded) + "）：" + path;
  }
  return loaded;
}

std::string KeyToHex(const HmacKey& key) {
  static const char kDigits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(key.bytes.size() * 2);
  for (const std::uint8_t byte : key.bytes) {
    hex.push_back(kDigits[(byte >> 4) & 0x0F]);
    hex.push_back(kDigits[byte & 0x0F]);
  }
  return hex;
}

}  // namespace unlock
}  // namespace nycdesk
