// ECDSA P-256 验签原语的用例（win_media 平台层，MSVC + CNG）。
//
// 夹具从**生产者那一侧**取值：常量下的公钥 SPKI、摘要与签名字节全部来自
// `server/signaling/internal/pinmanifest/testdata/vector-v1.json`（Go 侧签发的跨语言向量），
// 不是在本文件里另造一份"看起来对"的材料。
// 重新生成：`manifesttool vector --key k.pem --key-id nycd-test-vector-1 --out vector-v1.json`，
// 再用下面这段算摘要（Python，标准库）：
//   digest = sha256(scope_utf8.encode('utf-8')).hexdigest()
//
// 这个用例的真价值不是"函数能返回 0"，而是**两个实现（Go 签 / Windows 验）对同一段字节
// 得到同一结论**，以及"CNG 自己接不接受高 S"这条必须实测而不能假设的行为。

#include "../ecdsa_verify.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

std::uint8_t Nibble(char ch) {
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint8_t>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<std::uint8_t>(ch - 'a' + 10);
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<std::uint8_t>(ch - 'A' + 10);
  }
  return 0xFF;
}

std::vector<std::uint8_t> FromHex(const char* hex) {
  std::vector<std::uint8_t> out;
  const std::size_t length = std::strlen(hex);
  if (length % 2 != 0) {
    return out;
  }
  out.reserve(length / 2);
  for (std::size_t index = 0; index < length; index += 2) {
    const std::uint8_t high = Nibble(hex[index]);
    const std::uint8_t low = Nibble(hex[index + 1]);
    if (high == 0xFF || low == 0xFF) {
      return out;
    }
    out.push_back(static_cast<std::uint8_t>((high << 4) | low));
  }
  return out;
}

// 来自 testdata/vector-v1.json（P-256，91 字节 SPKI）。
constexpr const char* kSpkiHex =
    "3059301306072a8648ce3d020106082a8648ce3d0301070342000486f78f09bb7623e69da605af2e5d60b0e31b"
    "707c69126edd4fafbc4eb8dde7255f5b3ee9697012b55bbe945236d4c23cecc545f0a13ff01b61d5d557e277c7ad";
// sha256("NYCDESK-PIN-MANIFEST-v1\0{...canonical...}")，即该向量的签名范围。
constexpr const char* kDigestHex =
    "14f76d26148ac7608cfb003b8841ce6d9c8c4c314bc5ef25ab70df74ff905129";
// 对上面那份摘要的合法签名（DER，低 S，71 字节）。
constexpr const char* kSignatureHex =
    "3045022100f0911357db8f5257e27cc2ce9ddf291ad4e7f8eed55bc2ed37bf489f01843ffe0220543c17d2d808d"
    "44a137cd49574af2865ce23d596845f2e216f6f5a6bbeb8ef35";
// 同一签名的 (r, n-s) 编码：数学上同样成立，但字节不同。
constexpr const char* kHighSSignatureHex =
    "3046022100f0911357db8f5257e27cc2ce9ddf291ad4e7f8eed55bc2ed37bf489f01843ffe022100abc3e82c27f7"
    "2bb6ec832b6a8b50d799eec3251722b87063844a70573daa361c";

}  // namespace

int main() {
  using nycdesk::platform::EcdsaVerdict;
  using nycdesk::platform::IsLowSEcdsaP256Signature;
  using nycdesk::platform::VerifyEcdsaP256Signature;
  using nycdesk::platform::VerifyEcdsaP256SignatureNoEncodingRules;

  const std::vector<std::uint8_t> spki = FromHex(kSpkiHex);
  const std::vector<std::uint8_t> digest = FromHex(kDigestHex);
  const std::vector<std::uint8_t> signature = FromHex(kSignatureHex);
  const std::vector<std::uint8_t> high_s = FromHex(kHighSSignatureHex);
  Check(spki.size() == 91, "SPKI 夹具应是 P-256 的 91 字节");
  Check(digest.size() == 32, "摘要夹具应是 32 字节");

  // 1) 合法签名：Go 侧签的字节，Windows 侧必须验过。
  Check(VerifyEcdsaP256Signature(signature.data(), signature.size(), digest.data(), spki.data(),
                                 spki.size()) == EcdsaVerdict::kOk,
        "Go 侧签发的向量未能通过 Windows 验签");
  Check(IsLowSEcdsaP256Signature(signature.data(), signature.size()), "合法签名应被判为低 S");

  // 2) 摘要被改一个字节：同一个签名必须失效。
  std::vector<std::uint8_t> other_digest = digest;
  other_digest[0] ^= 0x01;
  Check(VerifyEcdsaP256Signature(signature.data(), signature.size(), other_digest.data(),
                                 spki.data(), spki.size()) == EcdsaVerdict::kInvalid,
        "摘要改动后签名仍通过");

  // 3) 签名被改一个字节：必须失效。
  std::vector<std::uint8_t> tampered = signature;
  tampered[tampered.size() - 1] ^= 0x01;
  Check(VerifyEcdsaP256Signature(tampered.data(), tampered.size(), digest.data(), spki.data(),
                                 spki.size()) == EcdsaVerdict::kInvalid,
        "签名改动后仍通过");

  // 4) 高 S：契约要求拒；同时实测 CNG 自己怎么看这个签名。
  //    两者的差就是「谁拒的」的答案——结论要写进 docs/pin-manifest.md §5。
  const EcdsaVerdict cng_high_s = VerifyEcdsaP256SignatureNoEncodingRules(
      high_s.data(), high_s.size(), digest.data(), spki.data(), spki.size());
  const EcdsaVerdict gate_high_s = VerifyEcdsaP256Signature(high_s.data(), high_s.size(),
                                                            digest.data(), spki.data(), spki.size());
  std::printf("cng_high_s=%s gate_high_s=%s\n",
              cng_high_s == EcdsaVerdict::kOk ? "accept" : "reject",
              gate_high_s == EcdsaVerdict::kOk ? "accept" : "reject");
  Check(!IsLowSEcdsaP256Signature(high_s.data(), high_s.size()), "高 S 签名不该被判为低 S");
  Check(gate_high_s == EcdsaVerdict::kInvalid, "带编码规则的门必须拒绝高 S");

  // 5) 公钥不同（换一把 key 的 SPKI）：这是"参数/公钥不可用"还是"签名不通过"取决于公钥
  //    能不能解开；把 OID 改坏必须落到 kBadParams 而不是静默通过。
  std::vector<std::uint8_t> broken_spki = spki;
  broken_spki[4] ^= 0xFF;  // 破坏算法标识 OID 的首个内容字节
  Check(VerifyEcdsaP256Signature(signature.data(), signature.size(), digest.data(),
                                 broken_spki.data(), broken_spki.size()) == EcdsaVerdict::kBadParams,
        "改坏算法 OID 的公钥应判为参数错误");

  // 6) 参数三态：空指针、空长度、截断 DER。
  Check(VerifyEcdsaP256Signature(nullptr, signature.size(), digest.data(), spki.data(), spki.size()) ==
            EcdsaVerdict::kBadParams,
        "空签名指针应判为参数错误");
  Check(VerifyEcdsaP256Signature(signature.data(), signature.size(), nullptr, spki.data(),
                                 spki.size()) == EcdsaVerdict::kBadParams,
        "空摘要指针应判为参数错误");
  Check(VerifyEcdsaP256Signature(signature.data(), signature.size() - 1, digest.data(), spki.data(),
                                 spki.size()) == EcdsaVerdict::kInvalid,
        "截断的 DER 应判为签名不通过");

  // 7) 非最小长度 DER：同一签名补一个无谓的前导 0（r 的高位为 0 时）必须拒，
  //    否则同一份签名会有两种合法字节表示。
  std::vector<std::uint8_t> noncanonical;
  noncanonical.push_back(0x30);
  noncanonical.push_back(static_cast<std::uint8_t>(signature[1] + 1));
  noncanonical.push_back(0x02);
  noncanonical.push_back(static_cast<std::uint8_t>(signature[3] + 1));
  noncanonical.push_back(0x00);
  noncanonical.insert(noncanonical.end(), signature.begin() + 2, signature.end());
  Check(!IsLowSEcdsaP256Signature(noncanonical.data(), noncanonical.size()),
        "多补一个前导 0 的 DER 应被判为非法编码");

  if (g_failures != 0) {
    std::fprintf(stderr, "FAIL: ecdsa_verify %d 项\n", g_failures);
    return 1;
  }
  std::printf("PASS: ecdsa_verify\n");
  return 0;
}
