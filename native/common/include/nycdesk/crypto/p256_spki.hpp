// P-256 SubjectPublicKeyInfo 的 DER 形态（契约，不是实现细节）。
//
// 为什么是逐字节固定的前缀而不是通用 ASN.1 解析：契约（docs/pin-manifest.md §1.1/§5）
// 只接受 **P-256 + SEC1 未压缩点**，这个形态的 DER 前缀因此唯一确定：
//     30 59                      SEQUENCE, 89 字节
//       30 13                    AlgorithmIdentifier, 19 字节
//         06 07 2A8648CE3D0201    OID 1.2.840.10045.2.1 (id-ecPublicKey)
//         06 08 2A8648CE3D030107  OID 1.2.840.10045.3.1.7 (prime256v1)
//       03 42 00                 BIT STRING, 66 字节, 0 个未用位
//         04 || X || Y           SEC1 未压缩点
// Go 的 x509.MarshalPKIXPublicKey 产出的正是这段字节（对拍向量已固定住）。
//
// 为什么放在 common：这是**摘要前的字节形态**，两端与单测都拿它当事实。Windows 侧用它
// 判「公钥可用吗」（CryptoAPI 的 X509_PUBLIC_KEY_INFO 解码对 ECC 形态返回
// CRYPT_E_ASN1_BADTAG，见 native/win_media/ecdsa_verify.cpp 的实测记录）；单测造一份
// 形态正确的公钥时也从这里取，否则"测试里的前缀"与"实现里的前缀"会各漂一份，
// 而两边一起漂时断言照样绿。

#ifndef NYCDESK_CRYPTO_P256_SPKI_HPP_
#define NYCDESK_CRYPTO_P256_SPKI_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace nycdesk {
namespace crypto {

inline constexpr std::size_t kP256CoordinateBytes = 32;

inline constexpr std::uint8_t kP256SpkiPrefix[] = {
    0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02,
    0x01, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07,
    0x03, 0x42, 0x00,
};

// 91 = 固定前缀 27 字节 + 未压缩点标记 0x04 + 两个 32 字节坐标。
inline constexpr std::size_t kP256SpkiBytes = sizeof(kP256SpkiPrefix) + 1 + 2 * kP256CoordinateBytes;

// 前缀之后必须紧跟 0x04：少了这一条就等于接受压缩点形态，同一把密钥便会有两种 SPKI 摘要，
// 而 pin 是按摘要比对的 —— 两种摘要意味着"同一身份两个 pin"。
inline bool LooksLikeP256Spki(const std::uint8_t* spki, std::size_t spki_len) {
  return spki != nullptr && spki_len == kP256SpkiBytes &&
         std::memcmp(spki, kP256SpkiPrefix, sizeof(kP256SpkiPrefix)) == 0 &&
         spki[sizeof(kP256SpkiPrefix)] == 0x04;
}

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_P256_SPKI_HPP_
