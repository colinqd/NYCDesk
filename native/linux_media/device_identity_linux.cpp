// 设备身份（Linux）：本用户私有的 EC P-256 密钥文件 + SPKI 指纹。
//
// 与 Windows 侧的差别必须说清，而不是假装两边一样：
//   * Windows 用 CNG 用户密钥容器 + 导出策略 0，私钥**从不以文件形式存在**，且不可导出；
//   * Linux 没有对应的内核级「不可导出」开关（除非上 TPM2 / kernel keyring，那需要额外的
//     系统服务与权限，超出「普通用户能装能跑」的范围）。这里用**文件权限**做边界：
//     目录 0700、密钥文件 0600，属主就是当前用户。
//   代价如实记：能以该用户身份读文件的进程（同用户的其他程序、root）就能拿到私钥。
//   这与 X11 会话的授权边界一致 —— 能连上这个 X server 的人本来就能控制这台机器。
//
// 指纹口径与 Windows 逐字节一致：SHA-256(DER SubjectPublicKeyInfo)，小写 hex 64 字符。
// 三端（Windows / Linux / Android Keystore）在服务端 TOFU 里比对的就是这串字节。

#include "nycdesk/platform/device_identity.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace nycdesk {
namespace platform {
namespace {

constexpr char kKeyFileName[] = "device.key";

std::string HomeDirectory() {
  const char* home = std::getenv("HOME");
  return home == nullptr ? std::string() : std::string(home);
}

std::string JoinPath(const std::string& directory, const char* leaf) {
  if (directory.empty()) {
    return std::string(leaf);
  }
  if (directory.back() == '/') {
    return directory + leaf;
  }
  return directory + "/" + leaf;
}

// mkdir -p，权限 0700：身份目录里只有私钥，别的用户连列目录都不需要。
bool MakeDirectories(const std::string& path, std::string* error) {
  if (path.empty()) {
    if (error != nullptr) {
      *error = "身份目录为空";
    }
    return false;
  }
  std::string current;
  std::size_t index = 0;
  if (path[0] == '/') {
    current = "/";
    index = 1;
  }
  while (index <= path.size()) {
    const std::size_t slash = path.find('/', index);
    const std::string part = path.substr(index, slash == std::string::npos ? std::string::npos : slash - index);
    if (!part.empty()) {
      if (!current.empty() && current.back() != '/') {
        current.push_back('/');
      }
      current += part;
      if (::mkdir(current.c_str(), 0700) != 0 && errno != EEXIST) {
        if (error != nullptr) {
          *error = "创建目录失败：" + current + "（" + std::strerror(errno) + "）";
        }
        return false;
      }
    }
    if (slash == std::string::npos) {
      break;
    }
    index = slash + 1;
  }
  return true;
}

std::string HexLower(const unsigned char* data, std::size_t size) {
  static const char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (std::size_t index = 0; index < size; ++index) {
    out.push_back(kDigits[data[index] >> 4]);
    out.push_back(kDigits[data[index] & 0x0F]);
  }
  return out;
}

// 从私钥导出 SPKI DER 与指纹。两者必须来自同一把钥匙（否则「日志里的指纹」与
// 「服务端绑定的公钥」可能不是一对，那是最难查的一类不一致）。
bool ExportSpki(EVP_PKEY* key, std::vector<std::uint8_t>* spki, std::string* fingerprint) {
  if (key == nullptr || spki == nullptr || fingerprint == nullptr) {
    return false;
  }
  unsigned char* der = nullptr;
  const int length = i2d_PUBKEY(key, &der);
  if (length <= 0 || der == nullptr) {
    return false;
  }
  spki->assign(der, der + length);
  unsigned char digest[SHA256_DIGEST_LENGTH] = {0};
  unsigned int digest_len = 0;
  const bool hashed = EVP_Digest(der, static_cast<std::size_t>(length), digest, &digest_len, EVP_sha256(),
                                 nullptr) == 1;
  OPENSSL_free(der);
  if (!hashed || digest_len != SHA256_DIGEST_LENGTH) {
    return false;
  }
  *fingerprint = HexLower(digest, digest_len);
  return true;
}

bool IsP256(EVP_PKEY* key) {
  if (key == nullptr || EVP_PKEY_base_id(key) != EVP_PKEY_EC) {
    return false;
  }
  return EVP_PKEY_bits(key) == 256;
}

// 读私钥文件。返回 nullptr 表示读不出来（原因写进 error）。
EVP_PKEY* ReadKeyFile(const std::string& path, std::string* error) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (error != nullptr) {
      *error = "打不开密钥文件 " + path + "（" + std::strerror(errno) + "）";
    }
    return nullptr;
  }
  std::vector<unsigned char> der;
  unsigned char buffer[4096];
  for (;;) {
    const ssize_t got = ::read(fd, buffer, sizeof(buffer));
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (error != nullptr) {
        *error = "读密钥文件失败（" + std::string(std::strerror(errno)) + "）";
      }
      ::close(fd);
      return nullptr;
    }
    if (got == 0) {
      break;
    }
    der.insert(der.end(), buffer, buffer + got);
  }
  ::close(fd);

  const unsigned char* cursor = der.data();
  EVP_PKEY* key = d2i_AutoPrivateKey(nullptr, &cursor, static_cast<long>(der.size()));
  if (key == nullptr) {
    if (error != nullptr) {
      *error = "密钥文件不是合法的 EC 私钥（DER）";
    }
    return nullptr;
  }
  if (!IsP256(key)) {
    EVP_PKEY_free(key);
    if (error != nullptr) {
      *error = "密钥不是 P-256（身份口径要求 P-256）";
    }
    return nullptr;
  }
  return key;
}

// 写私钥文件：O_EXCL + 0600，先写临时名再 rename，避免半个文件被当成身份读走。
// 返回 true = 本进程创建成功；false 且 *created=false 表示别人先建了（并发首建）。
bool WriteKeyFile(const std::string& path, EVP_PKEY* key, bool* created, std::string* error) {
  if (created != nullptr) {
    *created = false;
  }
  const std::string temporary = path + ".tmp";
  const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    if (error != nullptr) {
      *error = "创建密钥文件失败（" + std::string(std::strerror(errno)) + "）";
    }
    return false;
  }
  unsigned char* der = nullptr;
  const int length = i2d_PrivateKey(key, &der);
  if (length <= 0 || der == nullptr) {
    ::close(fd);
    ::unlink(temporary.c_str());
    if (error != nullptr) {
      *error = "私钥序列化失败";
    }
    return false;
  }
  std::size_t written = 0;
  while (written < static_cast<std::size_t>(length)) {
    const ssize_t chunk = ::write(fd, der + written, static_cast<std::size_t>(length) - written);
    if (chunk < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    written += static_cast<std::size_t>(chunk);
  }
  OPENSSL_free(der);
  (void)::fsync(fd);
  ::close(fd);
  if (written != static_cast<std::size_t>(length)) {
    ::unlink(temporary.c_str());
    if (error != nullptr) {
      *error = "写密钥文件失败（磁盘满或权限不足）";
    }
    return false;
  }
  // link() 是原子的「不存在才创建」：两个进程同时首建时只有一个成功，
  // 另一个走读文件那条路 —— 与 Windows 侧 CNG 容器的 NTE_EXISTS 处理同构。
  if (::link(temporary.c_str(), path.c_str()) != 0) {
    ::unlink(temporary.c_str());
    if (errno == EEXIST) {
      return true;  // 别人先建好了，调用方去读
    }
    if (error != nullptr) {
      *error = "落盘密钥失败（" + std::string(std::strerror(errno)) + "）";
    }
    return false;
  }
  ::unlink(temporary.c_str());
  if (created != nullptr) {
    *created = true;
  }
  return true;
}

std::string ResolveDirectory(const std::string& directory) {
  return directory.empty() ? DefaultIdentityDirectory() : directory;
}

}  // namespace

std::string DefaultIdentityDirectory() {
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg != nullptr && xdg[0] != '\0') {
    return JoinPath(std::string(xdg), "nycdesk/identity");
  }
  const std::string home = HomeDirectory();
  if (home.empty()) {
    return std::string();
  }
  return JoinPath(home, ".config/nycdesk/identity");
}

std::string ContainerNameForDirectory(const std::string& directory) {
  const std::string resolved = ResolveDirectory(directory);
  if (resolved.empty()) {
    return std::string();
  }
  return JoinPath(resolved, kKeyFileName);
}

IdentityResult LoadOrCreateDeviceIdentity(const std::string& directory) {
  IdentityResult result;
  const std::string resolved = ResolveDirectory(directory);
  if (resolved.empty()) {
    result.error = "拿不到身份目录（HOME 与 XDG_CONFIG_HOME 都为空）";
    return result;
  }
  if (!MakeDirectories(resolved, &result.error)) {
    return result;
  }
  const std::string key_path = JoinPath(resolved, kKeyFileName);
  result.identity.container_name = key_path;

  std::string error;
  EVP_PKEY* key = nullptr;
  struct stat info;
  const bool exists = ::stat(key_path.c_str(), &info) == 0;
  bool created = false;
  if (exists) {
    key = ReadKeyFile(key_path, &error);
    if (key == nullptr) {
      result.error = error;
      return result;
    }
  } else {
    key = EVP_EC_gen("P-256");
    if (key == nullptr) {
      result.error = "生成 EC P-256 密钥失败";
      return result;
    }
    if (!WriteKeyFile(key_path, key, &created, &error)) {
      EVP_PKEY_free(key);
      result.error = error;
      return result;
    }
    if (!created) {
      // 并发首建：别人刚建好，改为读它（不要用自己这把，否则两个进程会拿两把钥匙）。
      EVP_PKEY_free(key);
      key = ReadKeyFile(key_path, &error);
      if (key == nullptr) {
        result.error = error;
        return result;
      }
    }
  }

  std::vector<std::uint8_t> spki;
  std::string fingerprint;
  const bool exported = ExportSpki(key, &spki, &fingerprint);
  EVP_PKEY_free(key);
  if (!exported) {
    result.error = "导出公钥失败";
    return result;
  }
  result.identity.public_key_spki = std::move(spki);
  result.identity.fingerprint_sha256_hex = std::move(fingerprint);
  result.status = created ? IdentityStatus::kCreated : IdentityStatus::kLoaded;
  return result;
}

bool DeleteDeviceIdentity(const std::string& directory, std::string* error) {
  const std::string resolved = ResolveDirectory(directory);
  if (resolved.empty()) {
    if (error != nullptr) {
      *error = "拿不到身份目录";
    }
    return false;
  }
  const std::string key_path = JoinPath(resolved, kKeyFileName);
  if (::unlink(key_path.c_str()) == 0) {
    return true;
  }
  if (errno == ENOENT) {
    if (error != nullptr) {
      *error = "身份本来就不存在（" + key_path + "）";
    }
    return false;
  }
  if (error != nullptr) {
    *error = "删除身份失败（" + std::string(std::strerror(errno)) + "）";
  }
  return false;
}

std::string DeviceIdFromFingerprint(const std::string& prefix, const std::string& fingerprint_hex) {
  const std::size_t take = fingerprint_hex.size() < 16 ? fingerprint_hex.size() : 16;
  return prefix + "-" + fingerprint_hex.substr(0, take);
}

HandshakeIdentity LoadHandshakeIdentity(const std::string& directory) {
  HandshakeIdentity handshake;
  const IdentityResult identity = LoadOrCreateDeviceIdentity(directory);
  if (identity.status == IdentityStatus::kNotReady) {
    handshake.error = identity.error;
    return handshake;
  }
  handshake.fingerprint_hex = identity.identity.fingerprint_sha256_hex;
  handshake.public_key_spki = identity.identity.public_key_spki;
  return handshake;
}

std::string ShortFingerprint(const std::string& fingerprint_hex) {
  return fingerprint_hex.substr(0, fingerprint_hex.size() < 16 ? fingerprint_hex.size() : 16);
}

}  // namespace platform
}  // namespace nycdesk
