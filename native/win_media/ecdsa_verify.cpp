// ECDSA P-256 验签原语（Windows / CNG）实现。
//
// 1) 为什么用 CryptDecodeObjectEx 解 SPKI 而不是手写 ASN.1：
//    SPKI 里嵌着算法标识、曲线参数（SEQUENCE/OBJECT IDENTIFIER/BIT STRING），手写解析一个
//    长度字节写错就是「看起来能解的密钥」。这里让 OS 解成 CERT_PUBLIC_KEY_INFO，
//    代码里只出现两个标准 OID 与一个未压缩点前缀 0x04 —— 与 device_identity.cpp 的编码方向
//    对称，两边的字节形态是同一套（fixpoint 已被那边的单测固定住）。
//
// 2) 为什么要自己判低 S：
//    `BCryptVerifySignature` 只回答"数学上成立吗"，而 ECDSA 的 (r, s) 与 (r, n-s) 同时成立。
//    契约要求签名有唯一字节表示，所以编码规则由我们判。CNG 自身是否接受高 S 由单测实测
//    （实测结论写进 docs/pin-manifest.md §5），不能假设它和我们的规则一致。
//
// 3) 为什么自己解析 DER 只为取 s：
//    取 s 必须越过 r 的变长整数；这段解析只认 DER 最小长度编码（多余前导 0、长度不足、
//    负整数一律非法），因此它同时也是"签名编码合法性"的检查器。不做任何大数运算：
//    只需把 s 左补零到 32 字节，与 n/2 的常量做一次字节比较。

#include "ecdsa_verify.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>
#include <wincrypt.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace nycdesk {
namespace platform {
namespace {

// RFC 5480 / SEC 2 的标准 OID（与 device_identity.cpp 同一对常量，理由见那里的注释）。
constexpr const char* kIdEcPublicKeyOid = "1.2.840.10045.2.1";
constexpr const char* kPrime256v1Oid = "1.2.840.10045.3.1.7";
constexpr std::size_t kP256CoordinateBytes = 32;
constexpr std::size_t kP256DigestBytes = 32;

// P-256 的阶 n 的一半（n >> 1），大端 32 字节。
// n = FFFFFFFF 00000000 FFFFFFFF FFFFFFFF BCE6FAAD A7179E84 F3B9CAC2 FC632551
constexpr std::array<std::uint8_t, kP256CoordinateBytes> kHalfOrder{
    0x7F, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xDE, 0x73, 0x7D, 0x56, 0xD3, 0x8B, 0xCF, 0x42, 0x79, 0xDC, 0xE5, 0x61, 0x7E, 0x31, 0x92, 0xA8,
};

bool StatusOk(LONG status) { return status >= 0; }

// 最小长度 DER：SEQUENCE { INTEGER r, INTEGER s }，不允许尾随字节。
// 越界的索引一律先判长度再取，避免把畸形签名的长度字段当成可读内存。
struct DerSignatureParts {
  std::size_t r_offset;
  std::size_t r_length;
  std::size_t s_offset;
  std::size_t s_length;
};

bool ParseDerSignature(const std::uint8_t* der, std::size_t len, DerSignatureParts* parts) {
  if (der == nullptr || len < 8 || der[0] != 0x30) {
    return false;
  }
  // 短格式只覆盖 <= 127 字节；ECDSA-P256 的签名是 70..72 字节，用不到长格式，
  // 而允许长格式就多一种"同一签名两种编码"的路径。
  if (der[1] != len - 2) {
    return false;
  }
  std::size_t cursor = 2;
  if (der[cursor] != 0x02) {
    return false;
  }
  const std::size_t r_length = der[cursor + 1];
  if (r_length == 0 || r_length > kP256CoordinateBytes + 1) {
    return false;
  }
  cursor += 2;
  const std::size_t r_offset = cursor;
  cursor += r_length;
  if (cursor + 2 > len || der[cursor] != 0x02) {
    return false;
  }
  const std::size_t s_length = der[cursor + 1];
  if (s_length == 0 || s_length > kP256CoordinateBytes + 1) {
    return false;
  }
  cursor += 2;
  if (cursor + s_length != len) {
    return false;
  }
  // 最小长度编码：不允许无谓的前导 0x00，也不允许负数（首字节最高位为 1）。
  for (const auto& [offset, length] : {std::pair<std::size_t, std::size_t>{r_offset, r_length},
                                       std::pair<std::size_t, std::size_t>{cursor, s_length}}) {
    const std::uint8_t* bytes = der + offset;
    if (length > 1 && bytes[0] == 0x00 && (bytes[1] & 0x80) == 0) {
      return false;
    }
    if ((bytes[0] & 0x80) != 0) {
      return false;
    }
  }
  parts->r_offset = r_offset;
  parts->r_length = r_length;
  parts->s_offset = cursor;
  parts->s_length = s_length;
  return true;
}

// DER(SEQUENCE{r,s}) → CNG 要的定长大端 r‖s。
//
// 为什么必须转：`BCryptVerifySignature` 对 ECDSA 收的是 IEEE P1363 的 r‖s（P-256 下 64 字节），
// 而 manifest 里的签名是 X.509/JCA 口径的 DER。这一层转换也是"DER 必须最小长度编码"的落点：
// 同一签名的两种 DER 写法会被这里收敛成同一段 r‖s，但契约要求它们**只能有一种**，
// 所以 `IsLowSEcdsaP256Signature` 先拒绝非最小编码。
bool ToRawSignature(const std::uint8_t* der, const DerSignatureParts& parts,
                    std::array<std::uint8_t, 2 * kP256CoordinateBytes>* raw) {
  const std::pair<std::size_t, std::size_t> halves[2] = {{parts.r_offset, parts.r_length},
                                                         {parts.s_offset, parts.s_length}};
  for (std::size_t index = 0; index < 2; ++index) {
    std::size_t offset = halves[index].first;
    std::size_t length = halves[index].second;
    // 标量最高位为 1 时 DER 会补一个 0x00 符号位，于是长度是 33 字节：
    // 这不是"数值溢出了 32 字节"，去掉那一个前导 0 就是正常的 32 字节。
    if (length == kP256CoordinateBytes + 1 && der[offset] == 0x00) {
      ++offset;
      --length;
    }
    if (length > kP256CoordinateBytes) {
      return false;
    }
    std::uint8_t* target = raw->data() + index * kP256CoordinateBytes;
    std::memset(target, 0, kP256CoordinateBytes);
    std::memcpy(target + (kP256CoordinateBytes - length), der + offset, length);
  }
  return true;
}

// P-256 SubjectPublicKeyInfo 的固定前缀（DER 逐字节）。
//
// 为什么按固定前缀严格匹配，而不是通用 ASN.1 解析：
//   实测（native/win_media/tests/ecdsa_verify_test.cpp 的 DBG 分支，见本轮报告）
//   `CryptDecodeObjectEx(X509_PUBLIC_KEY_INFO)` 对这份 91 字节的 ECC SPKI 返回
//   0x8009310B（CRYPT_E_ASN1_BADTAG）——CryptoAPI 的公钥信息解码对 ECC 形态支持的
//   范围不可依赖。契约（docs/pin-manifest.md §1.1/§5）只接受 **P-256 + 未压缩点**，
//   而这个形态的 DER 前缀是唯一确定的：
//     30 59                      SEQUENCE, 89 字节
//       30 13                    AlgorithmIdentifier, 19 字节
//         06 07 2A8648CE3D0201    OID 1.2.840.10045.2.1 (id-ecPublicKey)
//         06 08 2A8648CE3D030107  OID 1.2.840.10045.3.1.7 (prime256v1)
//       03 42 00                 BIT STRING, 66 字节, 0 个未用位
//         04 || X || Y           SEC1 未压缩点
//   于是"解析"退化成一个可以逐字节断言的匹配：不匹配就 kBadParams，**不猜**。
//   Go 侧的 x509.MarshalPKIXPublicKey 产出的正是这段字节（对拍向量已固定住）。
constexpr std::uint8_t kP256SpkiPrefix[] = {
    0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02,
    0x01, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07,
    0x03, 0x42, 0x00,
};
constexpr std::size_t kP256SpkiBytes = sizeof(kP256SpkiPrefix) + 1 + 2 * kP256CoordinateBytes;

bool LooksLikeP256Spki(const std::uint8_t* spki, std::size_t spki_len) {
  return spki != nullptr && spki_len == kP256SpkiBytes &&
         std::memcmp(spki, kP256SpkiPrefix, sizeof(kP256SpkiPrefix)) == 0 &&
         spki[sizeof(kP256SpkiPrefix)] == 0x04;
}

bool ImportPublicKey(const std::uint8_t* spki, std::size_t spki_len, BCRYPT_KEY_HANDLE* key,
                     BCRYPT_ALG_HANDLE* algorithm) {
  if (!LooksLikeP256Spki(spki, spki_len)) {
    return false;
  }
  BCRYPT_ECCKEY_BLOB header{};
  header.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
  header.cbKey = static_cast<ULONG>(kP256CoordinateBytes);
  std::vector<std::uint8_t> blob(sizeof(header) + 2 * kP256CoordinateBytes);
  std::memcpy(blob.data(), &header, sizeof(header));
  std::memcpy(blob.data() + sizeof(header), spki + sizeof(kP256SpkiPrefix) + 1,
              2 * kP256CoordinateBytes);
  if (!StatusOk(::BCryptOpenAlgorithmProvider(algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
    return false;
  }
  return StatusOk(::BCryptImportKeyPair(*algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, key,
                                        blob.data(), static_cast<ULONG>(blob.size()), 0));
}

}  // namespace

EcdsaVerdict VerifyEcdsaP256SignatureNoEncodingRules(const std::uint8_t* der_signature,
                                                     std::size_t signature_len,
                                                     const std::uint8_t* digest32,
                                                     const std::uint8_t* spki, std::size_t spki_len) {
  if (der_signature == nullptr || digest32 == nullptr || signature_len == 0 ||
      signature_len > 128) {  // P-256 DER 签名 70..72 字节；给到 128 不会读越界
    return EcdsaVerdict::kBadParams;
  }
  DerSignatureParts parts{};
  if (!ParseDerSignature(der_signature, signature_len, &parts)) {
    return EcdsaVerdict::kInvalid;  // DER 非法属于"签名不通过"，不是参数错
  }
  std::array<std::uint8_t, 2 * kP256CoordinateBytes> raw{};
  if (!ToRawSignature(der_signature, parts, &raw)) {
    return EcdsaVerdict::kInvalid;
  }
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_KEY_HANDLE key = nullptr;
  if (!ImportPublicKey(spki, spki_len, &key, &algorithm)) {
    if (algorithm != nullptr) {
      ::BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return EcdsaVerdict::kBadParams;
  }
  // BCryptVerifySignature 收到的是**摘要**（不是消息）：SHA-256 已在调用方算好，
  // 本模块不承担"用哪种哈希"的政策——那是 manifest 契约的一部分。
  const LONG status = ::BCryptVerifySignature(key, nullptr, const_cast<PUCHAR>(digest32),
                                              static_cast<ULONG>(kP256DigestBytes), raw.data(),
                                              static_cast<ULONG>(raw.size()), 0);
  ::BCryptDestroyKey(key);
  ::BCryptCloseAlgorithmProvider(algorithm, 0);
  return StatusOk(status) ? EcdsaVerdict::kOk : EcdsaVerdict::kInvalid;
}

bool IsLowSEcdsaP256Signature(const std::uint8_t* der_signature, std::size_t signature_len) {
  DerSignatureParts parts{};
  if (!ParseDerSignature(der_signature, signature_len, &parts)) {
    return false;
  }
  // 左补零到 32 字节后再比较：s 可能短于 32 字节（高字节为 0 时 DER 不补前导零）。
  if (parts.s_length > kP256CoordinateBytes) {
    return false;  // 33 字节说明补了符号位，值 >= 2^255 > n/2
  }
  std::array<std::uint8_t, kP256CoordinateBytes> padded{};
  std::memcpy(padded.data() + (kP256CoordinateBytes - parts.s_length),
              der_signature + parts.s_offset, parts.s_length);
  if (padded == kHalfOrder) {
    return true;  // 等于 n/2 也算低 S：n 为奇数时 s <= n/2 与 s < n/2 + 1 等价
  }
  return std::memcmp(padded.data(), kHalfOrder.data(), kP256CoordinateBytes) < 0;
}

EcdsaVerdict VerifyEcdsaP256Signature(const std::uint8_t* der_signature, std::size_t signature_len,
                                      const std::uint8_t* digest32, const std::uint8_t* spki,
                                      std::size_t spki_len) {
  if (der_signature == nullptr || digest32 == nullptr || signature_len == 0) {
    return EcdsaVerdict::kBadParams;  // 参数错必须先于编码规则判：空指针不是"签名不对"
  }
  if (!LooksLikeP256Spki(spki, spki_len)) {
    // 公钥形态先判：它是**配置**错误（调用方给错了 key），与"签名不对"是两回事，
    // 两种错误同时出现时也稳定落在这个分类上，测试与日志才有可预期的口径。
    return EcdsaVerdict::kBadParams;
  }
  if (!IsLowSEcdsaP256Signature(der_signature, signature_len)) {
    return EcdsaVerdict::kInvalid;
  }
  return VerifyEcdsaP256SignatureNoEncodingRules(der_signature, signature_len, digest32, spki,
                                                 spki_len);
}

}  // namespace platform
}  // namespace nycdesk
