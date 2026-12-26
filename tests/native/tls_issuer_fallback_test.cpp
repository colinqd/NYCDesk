// FindIssuerInStore / FindIssuerInBytes 的单测（NYCD-431 及其随包 CA 增量）。
//
// 触发点（0x5F/0x75 都拿不到数据）只在 1809 真机出现，Win11 上没有可复现的强制手段，
// 所以降级路径的验收锚在函数契约上，用 CERT_STORE_PROV_MEMORY 注入内存库：
//   1) 库里有「真签发了叶子」的候选 → Ok + duplicate context；
//   2) 库里只有「名字匹配但没签叶子」的候选 → ChainIncomplete；
//   3) 空库 → ChainIncomplete；
//   4) 混合库（坏候选在前）→ 跳过验不过的、找到真签发者；
//   5) 随包字节：真签发者 / 错钥 / 两张拼接 / 垃圾字节 / 参数检查；
//   6) 降级顺序端到端（随包未命中 + 真系统库没有测试 CA）→ ChainIncomplete。
// 测试证书现造：临时 CAPI 容器（进程号后缀，析构即删，不留持久状态）+
// CertCreateSelfSignCertificate。同一容器连造两张（有效期不同）= 同钥同名的两张不同
// 证书：一张当「叶子」、一张当库里的「签发者」——后者钥匙真的签了前者，验签关系与
// 真实两级链一致；另一容器的同名证书充当负对照。
// 判据自身的对照（scratch 实测）：坏钥匙验签必须为假、自签验签必须为真——
// 判据红不了，下面的用例就什么都没证明。

#include "tls_schannel_issuer.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "win_test_support.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::FindIssuerFromFallbackSources;
using nycdesk::transport::FindIssuerInBytes;
using nycdesk::transport::FindIssuerInStore;

// 临时 CAPI 签名密钥：容器名带进程号，析构删除容器（tls_loopback_test 同口径）。
class SigningKey {
 public:
  SigningKey() = default;
  SigningKey(const SigningKey&) = delete;
  SigningKey& operator=(const SigningKey&) = delete;
  ~SigningKey() {
    if (prov_ != 0) {
      (void)::CryptReleaseContext(prov_, 0);
      HCRYPTPROV del = 0;
      if (::CryptAcquireContextW(&del, name_.c_str(), MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                                 CRYPT_DELETEKEYSET)) {
        (void)::CryptReleaseContext(del, 0);
      }
    }
  }
  bool Create(const std::wstring& name) {
    name_ = name;
    if (!::CryptAcquireContextW(&prov_, name_.c_str(), MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                                CRYPT_NEWKEYSET)) {
      return false;
    }
    return ::CryptGenKey(prov_, AT_SIGNATURE, 2048 << 16, &key_) != FALSE;
  }
  HCRYPTPROV prov() const { return prov_; }

 private:
  HCRYPTPROV prov_{0};
  HCRYPTKEY key_{0};
  std::wstring name_;
};

PCCERT_CONTEXT MakeSelfSigned(const CERT_NAME_BLOB& name, HCRYPTPROV prov,
                              const std::wstring& container, SYSTEMTIME start, SYSTEMTIME end) {
  CRYPT_KEY_PROV_INFO key_info{};
  key_info.pwszContainerName = const_cast<LPWSTR>(container.c_str());
  key_info.pwszProvName = const_cast<LPWSTR>(MS_ENH_RSA_AES_PROV_W);
  key_info.dwProvType = PROV_RSA_AES;
  key_info.dwKeySpec = AT_SIGNATURE;
  CRYPT_ALGORITHM_IDENTIFIER algorithm{const_cast<LPSTR>(szOID_RSA_SHA256RSA), {0, nullptr}};
  return ::CertCreateSelfSignCertificate(prov, const_cast<CERT_NAME_BLOB*>(&name), 0, &key_info,
                                         &algorithm, &start, &end, nullptr);
}

SYSTEMTIME ShiftDays(SYSTEMTIME base, long days) {
  FILETIME filetime{};
  (void)::SystemTimeToFileTime(&base, &filetime);
  ULARGE_INTEGER shifted{filetime.dwLowDateTime, filetime.dwHighDateTime};
  shifted.QuadPart += static_cast<unsigned long long>(days) * 864000000000ull;
  FILETIME shifted_filetime{shifted.LowPart, shifted.HighPart};
  SYSTEMTIME out{};
  (void)::FileTimeToSystemTime(&shifted_filetime, &out);
  return out;
}

bool VerifyLeafSignedBy(PCCERT_CONTEXT leaf, PCCERT_CONTEXT candidate) {
  // 第 1 个参数是 HCRYPTPROV_LEGACY（整数句柄）：传 0 = 用默认 CSP。
  return ::CryptVerifyCertificateSignatureEx(0, X509_ASN_ENCODING, CRYPT_VERIFY_CERT_SIGN_SUBJECT_CERT,
                                             const_cast<CERT_CONTEXT*>(leaf),
                                             CRYPT_VERIFY_CERT_SIGN_ISSUER_CERT,
                                             const_cast<CERT_CONTEXT*>(candidate), 0, nullptr) != FALSE;
}

HCERTSTORE OpenMemoryStoreWith(PCCERT_CONTEXT cert) {
  HCERTSTORE store = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
  if (store != nullptr && cert != nullptr) {
    (void)::CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_ALWAYS, nullptr);
  }
  return store;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  const std::wstring suffix = std::to_wstring(::GetCurrentProcessId());
  SigningKey signer, stranger;
  CHECK(signer.Create(L"NYCDesk431Test-A-" + suffix));
  CHECK(stranger.Create(L"NYCDesk431Test-B-" + suffix));
  if (::win_test::Failures() != 0) {
    return win_test::Finish("tls_issuer_fallback");  // 密钥起不来，后面没得测
  }

  BYTE name_der[256] = {0};
  DWORD name_size = sizeof(name_der);
  CHECK(::CertStrToNameA(X509_ASN_ENCODING, "CN=NYCDesk-431-Test", CERT_X500_NAME_STR, nullptr,
                         name_der, &name_size, nullptr));
  if (::win_test::Failures() != 0) {
    return win_test::Finish("tls_issuer_fallback");
  }
  const CERT_NAME_BLOB name_blob{name_size, name_der};
  SYSTEMTIME now{};
  ::GetSystemTime(&now);

  PCCERT_CONTEXT leaf = MakeSelfSigned(name_blob, signer.prov(), L"NYCDesk431Test-A-" + suffix,
                                       ShiftDays(now, 1), ShiftDays(now, 9));
  PCCERT_CONTEXT good = MakeSelfSigned(name_blob, signer.prov(), L"NYCDesk431Test-A-" + suffix,
                                       ShiftDays(now, -1), ShiftDays(now, 365));
  PCCERT_CONTEXT bad = MakeSelfSigned(name_blob, stranger.prov(), L"NYCDesk431Test-B-" + suffix,
                                      ShiftDays(now, -1), ShiftDays(now, 365));
  CHECK(leaf != nullptr);
  CHECK(good != nullptr);
  CHECK(bad != nullptr);
  if (leaf == nullptr || good == nullptr || bad == nullptr) {
    return win_test::Finish("tls_issuer_fallback");
  }

  // 判据自身的对照：同一把钥匙签的必须验得过，另一把钥匙的必须验不过。
  CHECK(VerifyLeafSignedBy(leaf, good));
  CHECK(!VerifyLeafSignedBy(leaf, bad));

  // 1) 库里有真签发者：Ok，交出 duplicate（字节 == good），所有权归调用方。
  {
    HCERTSTORE store = OpenMemoryStoreWith(good);
    CHECK(store != nullptr);
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInStore(store, leaf, &issuer) == Status::Ok);
    CHECK(issuer != nullptr && issuer->cbCertEncoded == good->cbCertEncoded &&
          std::memcmp(issuer->pbCertEncoded, good->pbCertEncoded, good->cbCertEncoded) == 0);
    CHECK(VerifyLeafSignedBy(leaf, issuer));
    if (issuer != nullptr) {
      (void)::CertFreeCertificateContext(issuer);
    }
    (void)::CertCloseStore(store, 0);
  }
  // 2) 名字匹配但没签叶子：ChainIncomplete，且不交出 context。
  {
    HCERTSTORE store = OpenMemoryStoreWith(bad);
    CHECK(store != nullptr);
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInStore(store, leaf, &issuer) == Status::ChainIncomplete);
    CHECK(issuer == nullptr);
    (void)::CertCloseStore(store, 0);
  }
  // 3) 空库：ChainIncomplete。
  {
    HCERTSTORE store = OpenMemoryStoreWith(nullptr);
    CHECK(store != nullptr);
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInStore(store, leaf, &issuer) == Status::ChainIncomplete);
    CHECK(issuer == nullptr);
    (void)::CertCloseStore(store, 0);
  }
  // 4) 混合库（坏候选先加）：不被第一个失败挡住，仍找到真签发者。
  {
    HCERTSTORE store = OpenMemoryStoreWith(bad);
    CHECK(store != nullptr);
    CHECK(::CertAddCertificateContextToStore(store, good, CERT_STORE_ADD_ALWAYS, nullptr) != FALSE);
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInStore(store, leaf, &issuer) == Status::Ok);
    CHECK(issuer != nullptr && issuer->cbCertEncoded == good->cbCertEncoded &&
          std::memcmp(issuer->pbCertEncoded, good->pbCertEncoded, good->cbCertEncoded) == 0);
    if (issuer != nullptr) {
      (void)::CertFreeCertificateContext(issuer);
    }
    (void)::CertCloseStore(store, 0);
  }
  // 5) 参数检查。
  {
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInStore(nullptr, leaf, &issuer) == Status::InvalidArgument);
  }

  // 6) 随包字节（NYCD-431 增量）：DER 拼接里挑出真签发者；垃圾字节与错钥都 fail-closed。
  {
    const std::vector<BYTE> good_der(good->pbCertEncoded, good->pbCertEncoded + good->cbCertEncoded);
    const std::vector<BYTE> bad_der(bad->pbCertEncoded, bad->pbCertEncoded + bad->cbCertEncoded);
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerInBytes(leaf, good_der.data(), good_der.size(), &issuer) == Status::Ok);
    CHECK(issuer != nullptr && issuer->cbCertEncoded == good->cbCertEncoded &&
          std::memcmp(issuer->pbCertEncoded, good->pbCertEncoded, good->cbCertEncoded) == 0);
    CHECK(VerifyLeafSignedBy(leaf, issuer));
    if (issuer != nullptr) {
      (void)::CertFreeCertificateContext(issuer);
    }
    // 错钥（名字同、签不同）：ChainIncomplete，不交 context。
    issuer = nullptr;
    CHECK(FindIssuerInBytes(leaf, bad_der.data(), bad_der.size(), &issuer) == Status::ChainIncomplete);
    CHECK(issuer == nullptr);
    // 两张拼接（先坏后好）：跳过坏的找到好的。
    std::vector<BYTE> both = bad_der;
    both.insert(both.end(), good_der.begin(), good_der.end());
    CHECK(FindIssuerInBytes(leaf, both.data(), both.size(), &issuer) == Status::Ok);
    CHECK(issuer != nullptr && issuer->cbCertEncoded == good->cbCertEncoded &&
          std::memcmp(issuer->pbCertEncoded, good->pbCertEncoded, good->cbCertEncoded) == 0);
    if (issuer != nullptr) {
      (void)::CertFreeCertificateContext(issuer);
    }
    // 垃圾字节：解析不出任何证书 → ChainIncomplete。
    const BYTE garbage[64] = {0xAB};
    issuer = nullptr;
    CHECK(FindIssuerInBytes(leaf, garbage, sizeof(garbage), &issuer) == Status::ChainIncomplete);
    CHECK(issuer == nullptr);
    // 参数检查。
    CHECK(FindIssuerInBytes(nullptr, good_der.data(), good_der.size(), &issuer) == Status::InvalidArgument);
  }

  // 7) 降级顺序端到端（测试进程旁没有 signaling-ca.pem，真系统库也没有这张测试 CA）：
  //    随包未命中 → 本机库兜底 → 都没有 → ChainIncomplete（fail-closed 全链路）。
  {
    PCCERT_CONTEXT issuer = nullptr;
    CHECK(FindIssuerFromFallbackSources(leaf, &issuer) == Status::ChainIncomplete);
    CHECK(issuer == nullptr);
  }

  (void)::CertFreeCertificateContext(leaf);
  (void)::CertFreeCertificateContext(good);
  (void)::CertFreeCertificateContext(bad);
  return win_test::Finish("tls_issuer_fallback");
}
