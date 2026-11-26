// ECDSA P-256 验签原语（Windows 平台层：CNG）。
//
// 谁在用：桌面 FFI 的 `nycdesk_verify_ecdsa_p256`（v1.11）与 win_media 自己的单测。
// 为什么放在平台层：实现全是 OS API（CNG），native/common 的第一条纪律是零平台头，
// 而 manifest 的策略（选哪把公钥、作废版本、时间窗、未知字段）留在 Go 参考实现与
// Dart 侧——**本模块只做数学与编码规则，不做任何策略判断**。
//
// 为什么拆成两个原语而不是一个函数：
//   `VerifyEcdsaP256SignatureNoEncodingRules` 是 CNG 的原始结论，
//   `IsLowSEcdsaP256Signature` 是编码规则；
//   单测需要分别观察两者（"CNG 是否接受高 S"必须实测，不能假设），
//   而生产入口 `VerifyEcdsaP256Signature` 是它们按契约组合的结果。

#ifndef NYCDESK_WIN_MEDIA_ECDSA_VERIFY_HPP_
#define NYCDESK_WIN_MEDIA_ECDSA_VERIFY_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace platform {

// 三态，而不是 bool：调用方必须能区分「签名不对」与「参数/公钥本身不可用」——
// 前者是安全拒绝，后者是调用方塞了坏数据，两者的处置完全不同（见 docs/desktop-ffi-v1.md §4）。
enum class EcdsaVerdict {
  kOk,         // 签名对这一份摘要有效
  kInvalid,    // 公钥可解，但签名不通过（含 DER 非法、高 S、摘要不符）
  kBadParams,  // 参数或公钥本身不可用（长度、OID、曲线点形态）
};

// 契约规定的生产入口：CNG 验签 + 低 S 强制（docs/pin-manifest.md §1.2）。
// digest32 是**已经算好**的 SHA-256（32 字节）：本模块不碰消息，只验签名对摘要。
EcdsaVerdict VerifyEcdsaP256Signature(const std::uint8_t* der_signature, std::size_t signature_len,
                                      const std::uint8_t* digest32, const std::uint8_t* spki,
                                      std::size_t spki_len);

// 只跑 CNG：不做低 S 检查。单测用它实测 `BCryptVerifySignature` 自身对高 S 的态度，
// 生产代码不要调这个（模拟/生产行为必须一致）。
EcdsaVerdict VerifyEcdsaP256SignatureNoEncodingRules(const std::uint8_t* der_signature,
                                                     std::size_t signature_len,
                                                     const std::uint8_t* digest32,
                                                     const std::uint8_t* spki, std::size_t spki_len);

// 低 S 检查（BIP-62）：同一条消息的 (r, s) 与 (r, n-s) 都验证通过，不强制低 S 就有两种
// 合法字节表示，任何「按字节比较签名」的缓存/日志/审计都会给出两个答案。
// 同时要求 DER 是最小长度编码（否则同一签名的字节串不止一种）。
bool IsLowSEcdsaP256Signature(const std::uint8_t* der_signature, std::size_t signature_len);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_ECDSA_VERIFY_HPP_
