// 设备身份密钥对（Windows）实现：CNG 持久密钥容器 + 不可导出策略 + SPKI 公钥导出。
//
// 关键取舍（为什么这样写比"怎么写"更重要）见头文件顶部注释，这里只补实现层面的两条：
//
// 1) 为什么用 CryptEncodeObjectEx 编 SPKI 而不是手写 ASN.1：
//    私钥/公钥的 DER 结构自己拼，一个 tag 或长度写错就是"看起来能解的密钥"，而这类错误
//    往往表现为偶发失败。这里让 OS 编：曲线 OID 走 X509_OBJECT_IDENTIFIER、外层走
//    X509_PUBLIC_KEY_INFO，代码里只出现两个标准 OID 与一个未压缩点前缀 0x04。
//    实测产出的 91 字节被 Go 的 x509.ParsePKIXPublicKey 解成 P-256，且
//    MarshalPKIXPublicKey 回编码逐字节相同（fixpoint）——所以它是标准公钥，不是私有 blob。
//
// 2) 为什么每次都要读一遍导出策略：
//    容器名是可以被外部（另一个程序、旧版本、手工工具）建出来的。若同名容器的私钥可导出，
//    那这把"身份"就不是设计稿 §2 要求的那把。读回来交给调用方判断，比在日志里假设它成立好。

#include "device_identity.hpp"

#include "nycdesk/platform/app_data_directory.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>
#include <ncrypt.h>
#include <wincrypt.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace nycdesk {
namespace platform {
namespace {

// RFC 5480 / SEC 2 的标准 OID。写成常量而不是用 SDK 宏：mingw-w64 与不同版本 Windows SDK
// 对 szOID_ECC_CURVE_P256 的可见性不一致，而这两个串是标准编号，不是本项目的发明。
constexpr const char* kIdEcPublicKeyOid = "1.2.840.10045.2.1";
constexpr const char* kPrime256v1Oid = "1.2.840.10045.3.1.7";
constexpr std::size_t kP256CoordinateBytes = 32;
constexpr std::size_t kP256PublicBlobBytes = sizeof(BCRYPT_ECCKEY_BLOB) + 2 * kP256CoordinateBytes;
constexpr std::size_t kP256SpkiBytes = 91;

// CNG 的 NTSTATUS/SECURITY_STATUS 都是 32 位长整型，失败为负。不用 SUCCEEDED()
// 宏是因为它在不同 SDK 上对 NTE_* 的判定口径不一致；只判符号位反而与文档一致。
bool StatusOk(LONG status) { return status >= 0; }

std::string StatusText(const char* step, LONG status) {
  char buffer[160] = {};
  std::snprintf(buffer, sizeof(buffer), "%s 失败（0x%08lX）", step,
                static_cast<unsigned long>(status));
  return buffer;
}

std::string Win32Text(const char* step, DWORD code) {
  char buffer[160] = {};
  std::snprintf(buffer, sizeof(buffer), "%s 失败（GetLastError=%lu）", step,
                static_cast<unsigned long>(code));
  return buffer;
}

bool ToWide(const std::string& utf8, std::wstring* wide) {
  if (utf8.empty() || utf8.size() > 4096) {
    return false;
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  wide->assign(static_cast<std::size_t>(length), L'\0');
  return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                               static_cast<int>(utf8.size()), wide->data(), length) == length;
}

struct ProviderHandle {
  NCRYPT_PROV_HANDLE value{0};
  ProviderHandle() = default;
  ProviderHandle(const ProviderHandle&) = delete;
  ProviderHandle& operator=(const ProviderHandle&) = delete;
  ~ProviderHandle() {
    if (value != 0) {
      ::NCryptFreeObject(value);
    }
  }
};

struct KeyHandle {
  NCRYPT_KEY_HANDLE value{0};
  KeyHandle() = default;
  KeyHandle(const KeyHandle&) = delete;
  KeyHandle& operator=(const KeyHandle&) = delete;
  ~KeyHandle() {
    if (value != 0) {
      ::NCryptFreeObject(value);
    }
  }
};

bool Sha256Hex(const std::vector<std::uint8_t>& data, std::string* hex, std::string* error) {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  LONG status = ::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  if (!StatusOk(status)) {
    *error = StatusText("BCryptOpenAlgorithmProvider(SHA-256)", status);
    return false;
  }
  unsigned char digest[32] = {};
  status = ::BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(data.data()),
                        static_cast<ULONG>(data.size()), digest,
                        static_cast<ULONG>(sizeof(digest)));
  ::BCryptCloseAlgorithmProvider(algorithm, 0);
  if (!StatusOk(status)) {
    *error = StatusText("BCryptHash(SHA-256)", status);
    return false;
  }
  static const char kHex[] = "0123456789abcdef";
  hex->clear();
  hex->reserve(2 * sizeof(digest));
  for (unsigned char byte : digest) {
    hex->push_back(kHex[byte >> 4]);
    hex->push_back(kHex[byte & 0x0F]);
  }
  return true;
}

// CNG 的 ECC 公钥 blob（dwMagic + cbKey + X‖Y）→ X.509 SPKI。
bool EncodePublicKeySpki(const std::vector<std::uint8_t>& ecc_public_blob,
                         std::vector<std::uint8_t>* spki, std::string* error) {
  if (ecc_public_blob.size() != kP256PublicBlobBytes) {
    *error = "公钥 blob 长度不是 P-256 的 72 字节";
    return false;
  }
  BCRYPT_ECCKEY_BLOB header{};
  std::memcpy(&header, ecc_public_blob.data(), sizeof(header));
  if (header.dwMagic != BCRYPT_ECDSA_PUBLIC_P256_MAGIC || header.cbKey != kP256CoordinateBytes) {
    *error = "公钥 blob 不是 ECDSA P-256（magic/cbKey 不符）";
    return false;
  }

  // SEC1 未压缩点：0x04‖X‖Y。ASN.1 里公钥是 BIT STRING，内容就是这 65 字节，
  // OS 只负责外面两层面包（算法标识 + 外层 SEQUENCE）。
  std::vector<std::uint8_t> point;
  point.reserve(1 + 2 * kP256CoordinateBytes);
  point.push_back(0x04);
  point.insert(point.end(), ecc_public_blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB),
               ecc_public_blob.end());

  LPSTR curve = const_cast<LPSTR>(kPrime256v1Oid);
  LPSTR curve_pointer = curve;
  DWORD oid_length = 0;
  if (::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_OBJECT_IDENTIFIER, &curve_pointer, 0, nullptr,
                            nullptr, &oid_length) == FALSE ||
      oid_length == 0) {
    *error = Win32Text("CryptEncodeObjectEx(曲线 OID, size)", ::GetLastError());
    return false;
  }
  std::vector<std::uint8_t> curve_oid(oid_length);
  if (::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_OBJECT_IDENTIFIER, &curve_pointer, 0, nullptr,
                            curve_oid.data(), &oid_length) == FALSE) {
    *error = Win32Text("CryptEncodeObjectEx(曲线 OID)", ::GetLastError());
    return false;
  }
  curve_oid.resize(oid_length);

  CERT_PUBLIC_KEY_INFO info{};
  info.Algorithm.pszObjId = const_cast<LPSTR>(kIdEcPublicKeyOid);
  info.Algorithm.Parameters.cbData = static_cast<DWORD>(curve_oid.size());
  info.Algorithm.Parameters.pbData = curve_oid.data();
  info.PublicKey.cbData = static_cast<DWORD>(point.size());
  info.PublicKey.pbData = point.data();

  DWORD spki_length = 0;
  if (::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, &info, 0, nullptr, nullptr,
                            &spki_length) == FALSE ||
      spki_length == 0) {
    *error = Win32Text("CryptEncodeObjectEx(SPKI, size)", ::GetLastError());
    return false;
  }
  spki->assign(spki_length, 0);
  if (::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, &info, 0, nullptr, spki->data(),
                            &spki_length) == FALSE) {
    ::LocalFree(nullptr);  // 保持失败路径无副作用（无分配可释放，显式说明意图）
    *error = Win32Text("CryptEncodeObjectEx(SPKI)", ::GetLastError());
    return false;
  }
  spki->resize(spki_length);
  if (spki->size() != kP256SpkiBytes) {
    *error = "SPKI 长度不是 P-256 的 91 字节";
    return false;
  }
  return true;
}

bool ExportPublicBlob(NCRYPT_KEY_HANDLE key, std::vector<std::uint8_t>* blob, std::string* error) {
  DWORD size = 0;
  LONG status = ::NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, nullptr, 0, &size, 0);
  if (!StatusOk(status) || size == 0) {
    *error = StatusText("NCryptExportKey(public, size)", status);
    return false;
  }
  blob->assign(size, 0);
  DWORD written = 0;
  status = ::NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, blob->data(), size, &written, 0);
  if (!StatusOk(status) || written == 0) {
    *error = StatusText("NCryptExportKey(public)", status);
    return false;
  }
  blob->resize(written);
  return true;
}

std::uint32_t ReadExportPolicy(NCRYPT_KEY_HANDLE key) {
  DWORD policy = 0xFFFFFFFFu;
  DWORD written = 0;
  const LONG status = ::NCryptGetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY,
                                          reinterpret_cast<PBYTE>(&policy), sizeof(policy), &written,
                                          0);
  return StatusOk(status) && written == sizeof(policy) ? policy : 0xFFFFFFFFu;
}

bool FillIdentity(NCRYPT_KEY_HANDLE key, DeviceIdentity* identity, std::string* error) {
  std::vector<std::uint8_t> public_blob;
  if (!ExportPublicBlob(key, &public_blob, error)) {
    return false;
  }
  if (!EncodePublicKeySpki(public_blob, &identity->public_key_spki, error)) {
    return false;
  }
  identity->export_policy = ReadExportPolicy(key);
  return Sha256Hex(identity->public_key_spki, &identity->fingerprint_sha256_hex, error);
}

// 打开或创建容器。返回值只表示"拿到了一个可用句柄"，具体是 load 还是 create 由调用方从
// `created` 得知。
bool OpenOrCreate(ProviderHandle* provider, KeyHandle* key, const std::wstring& container,
                  bool* created, std::string* error) {
  const LONG opened_provider =
      ::NCryptOpenStorageProvider(&provider->value, MS_KEY_STORAGE_PROVIDER, 0);
  if (!StatusOk(opened_provider)) {
    *error = StatusText("NCryptOpenStorageProvider(MS_KEY_STORAGE_PROVIDER)", opened_provider);
    return false;
  }

  LONG opened = ::NCryptOpenKey(provider->value, &key->value, container.c_str(), 0, 0);
  if (StatusOk(opened)) {
    *created = false;
    return true;
  }

  LONG created_status =
      ::NCryptCreatePersistedKey(provider->value, &key->value, NCRYPT_ECDSA_P256_ALGORITHM,
                                 container.c_str(), 0, 0);
  if (!StatusOk(created_status)) {
    // 另一个实例刚建好同名容器：重新打开即可，不要把它当成失败。
    opened = ::NCryptOpenKey(provider->value, &key->value, container.c_str(), 0, 0);
    if (StatusOk(opened)) {
      *created = false;
      return true;
    }
    *error = StatusText("NCryptCreatePersistedKey", created_status);
    return false;
  }

  // 导出策略必须**在 finalize 之前**设：finalize 之后策略就固定了（再改返回 NTE_INVALID_PARAMETER）。
  const DWORD policy = 0;
  const LONG policy_status = ::NCryptSetProperty(key->value, NCRYPT_EXPORT_POLICY_PROPERTY,
                                                 reinterpret_cast<PBYTE>(const_cast<DWORD*>(&policy)),
                                                 sizeof(policy), 0);
  if (!StatusOk(policy_status)) {
    *error = StatusText("NCryptSetProperty(NCRYPT_EXPORT_POLICY_PROPERTY)", policy_status);
    return false;
  }
  const LONG finalized = ::NCryptFinalizeKey(key->value, 0);
  if (!StatusOk(finalized)) {
    *error = StatusText("NCryptFinalizeKey", finalized);
    return false;
  }
  *created = true;
  return true;
}

}  // namespace

namespace {

// 环境变量 → UTF-8。为什么不用 getenv：它走 ANSI 代码页，用户名里有非当前代码页的字符时
// （中文用户名 + 英文系统）会把 %LOCALAPPDATA% 读成带 '?' 的路径，于是身份与设置都被写到
// 一个谁也找不到的地方，而日志里一切正常。宽字符 API 是唯一不会静默写错位置的做法。
std::string Utf8FromWide(const std::wstring& value) {
  if (value.empty()) {
    return {};
  }
  const int utf8_length = ::WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                                static_cast<int>(value.size()), nullptr, 0,
                                                nullptr, nullptr);
  if (utf8_length <= 0) {
    return {};
  }
  std::string text(static_cast<std::size_t>(utf8_length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), text.data(),
                        utf8_length, nullptr, nullptr);
  return text;
}

}  // namespace

// 本用户的应用私有目录（`%LOCALAPPDATA%\\NYCDesk`）。拿不到就返回空串，由调用方决定怎么报。
std::string DefaultAppDataDirectory() {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  std::wstring directory(buffer);
  directory += L"\\NYCDesk";
  return Utf8FromWide(directory);
}

std::string DefaultIdentityDirectory() {
  // 与设置文件同族：两者都是"只属于这个用户、只属于这台机器"的状态，
  // 分到两个目录只会让"哪些文件该一起备份/一起删"变成一道没有答案的题。
  const std::string base = DefaultAppDataDirectory();
  return base.empty() ? std::string() : base + "\\identity";
}

std::string ContainerNameForDirectory(const std::string& directory) {
  // 规范化（Windows 路径大小写不敏感）后取 SHA-256 前 16 hex：
  // 容器名里不能有路径分隔符，而"同一目录 → 同一身份"这条必须跨进程稳定。
  std::string normalized;
  normalized.reserve(directory.size());
  for (char character : directory) {
    normalized.push_back(character == '/' ? '\\' : static_cast<char>(::tolower(
                                                         static_cast<unsigned char>(character))));
  }
  std::vector<std::uint8_t> bytes(normalized.begin(), normalized.end());
  std::string digest;
  std::string error;
  if (!Sha256Hex(bytes, &digest, &error)) {
    return {};
  }
  return "NYCDesk.DeviceIdentity." + digest.substr(0, 16);
}

HandshakeIdentity LoadHandshakeIdentity(const std::string& directory) {
  HandshakeIdentity out;
#if defined(_WIN32)
  const IdentityResult identity = LoadOrCreateDeviceIdentity(directory);
  if (identity.status == IdentityStatus::kNotReady) {
    out.error = identity.error;
  } else {
    out.public_key_spki = identity.identity.public_key_spki;
    out.fingerprint_hex = identity.identity.fingerprint_sha256_hex;
  }
#else
  (void)directory;
  out.error = "当前平台没有设备身份实现";
#endif
  return out;
}

IdentityResult LoadOrCreateDeviceIdentity(const std::string& directory) {
  IdentityResult result;
  const std::string target = directory.empty() ? DefaultIdentityDirectory() : directory;
  if (target.empty()) {
    result.error = "无法确定设备身份目录（LOCALAPPDATA 缺失）";
    return result;
  }

  const std::string container = ContainerNameForDirectory(target);
  if (container.empty()) {
    result.error = "无法派生密钥容器名（路径含非法字符）";
    return result;
  }
  std::wstring wide_container;
  if (!ToWide(container, &wide_container)) {
    result.error = "密钥容器名无法转换为宽字符";
    return result;
  }

  ProviderHandle provider;
  KeyHandle key;
  bool created = false;
  if (!OpenOrCreate(&provider, &key, wide_container, &created, &result.error)) {
    return result;
  }
  if (!FillIdentity(key.value, &result.identity, &result.error)) {
    return result;
  }
  result.identity.container_name = container;
  result.status = created ? IdentityStatus::kCreated : IdentityStatus::kLoaded;
  return result;
}

bool DeleteDeviceIdentity(const std::string& directory, std::string* error) {
  const std::string target = directory.empty() ? DefaultIdentityDirectory() : directory;
  const std::string container = ContainerNameForDirectory(target);
  if (container.empty()) {
    if (error != nullptr) {
      *error = "无法派生密钥容器名";
    }
    return false;
  }
  std::wstring wide_container;
  if (!ToWide(container, &wide_container)) {
    if (error != nullptr) {
      *error = "密钥容器名无法转换为宽字符";
    }
    return false;
  }

  ProviderHandle provider;
  const LONG opened_provider =
      ::NCryptOpenStorageProvider(&provider.value, MS_KEY_STORAGE_PROVIDER, 0);
  if (!StatusOk(opened_provider)) {
    if (error != nullptr) {
      *error = StatusText("NCryptOpenStorageProvider", opened_provider);
    }
    return false;
  }
  KeyHandle key;
  const LONG opened = ::NCryptOpenKey(provider.value, &key.value, wide_container.c_str(), 0, 0);
  if (!StatusOk(opened)) {
    if (error != nullptr) {
      *error = StatusText("NCryptOpenKey(删除前)", opened);
    }
    return false;
  }
  const LONG deleted = ::NCryptDeleteKey(key.value, 0);
  key.value = 0;  // DeleteKey 成功时句柄已被释放，不能再 FreeObject。
  if (!StatusOk(deleted)) {
    if (error != nullptr) {
      *error = StatusText("NCryptDeleteKey", deleted);
    }
    return false;
  }
  return true;
}

}  // namespace platform
}  // namespace nycdesk
