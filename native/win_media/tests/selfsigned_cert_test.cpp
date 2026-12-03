// 宿主默认身份（进程内一次性自签证书）的**签名必须能被标准实现验过**。
//
// 为什么这条断言必须存在：这张证书是否"自签"的决定权不在签它的进程手里，而在**客户端**。
// Android 的 TlsPin.identityOf 用"是不是自签"决定放不放行「空 pin + 只输配对码」这条路，
// 而它判断的办法是拿证书里的公钥去验证书自己的签名 —— 签名验不过 → 判成"不是自签" →
// 抛 TLS_CHAIN_INCOMPLETE。桌面（Schannel）和带 pin 的 Android 都不校验自签名，
// 所以在它们那里这个缺陷永远不可见，只有一条**独立实现**验一次才测得出来。
//
// 验法刻意不复用生产代码里的任何一段：从 DER 里取出 tbsCertificate 与 signatureValue，
// 交给 openssl 按 sha256WithRSA 验。openssl 报的 "invalid padding" 就是客户端看到的那种失败。
//
// 缺陷当年的样子（2026-12-03 定位）：DER 里的 signatureValue 是 CNG 签名结果的**字节反转**，
// 因为 CryptEncodeObjectEx(X509_CERT) 把传进去的签名按小端写；反射出来的 EM 前缀
// 00 01 FF.. 与 DigestInfo 里的摘要都对得上，只是字节序反了 —— 所以这条断言必须在
// **编码之后**验 DER，而不是验内存里的签名（验内存那份是绿的，验 DER 才红）。
//
// 中间产物（cert.der / tbs.der / sig.bin / pub.pem）落在临时目录，用例结束（含失败路径）即删；
// 失败时的判据是 openssl 自己的输出，它已经在日志里。

#include "tls_schannel_server_core.hpp"  // 平台私有头：与产品服务端同一份自签实现

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "win_test_support.hpp"

namespace {

namespace tls_core = nycdesk::transport::tls_core;

std::string Quote(const std::string& path) { return "\"" + path + "\""; }

// 跑一条命令并收 stdout+stderr（命令自己带 2>&1），返回退出码。判据一律是退出码，
// 不 grep 文本：openssl 的措辞会随版本变，退出码不会。
int Run(const std::string& command, std::string* out) {
  FILE* pipe = _popen(command.c_str(), "r");
  if (pipe == nullptr) {
    std::printf("  命令起不来: %s\n", command.c_str());
    return -1;
  }
  char buffer[512];
  while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
    out->append(buffer);
  }
  return _pclose(pipe);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  // 临时目录按进程号命名并在结尾删掉：这台机器是用户自己的开发机，
  // 用例不许在 %TEMP% 下留持久状态（CNG 容器那条纪律的同一出发点）。
  char temp_root[MAX_PATH] = {0};
  const DWORD temp_len = ::GetTempPathA(MAX_PATH, temp_root);
  const std::string dir = std::string(temp_len != 0 ? temp_root : ".\\") + "nycdesk-selfsigned-" +
                          std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
  (void)::CreateDirectoryA(dir.c_str(), nullptr);
  const std::string cert_der = dir + "\\cert.der";
  const std::string tbs_der = dir + "\\tbs.der";
  const std::string sig_bin = dir + "\\sig.bin";
  const std::string pub_pem = dir + "\\pub.pem";

  // 容器名带进程号 + 随机后缀：CNG 容器是每用户持久的，固定名字会在被强杀过一次之后撞名。
  std::uint32_t nonce = 0;
  (void)::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  char container[96] = {0};
  std::snprintf(container, sizeof(container), "NYCDeskSelfSignedTest-%lu-%08lx",
                static_cast<unsigned long>(::GetCurrentProcessId()), static_cast<unsigned long>(nonce));

  int exit_code = 0;
  {
    tls_core::EphemeralIdentity identity;
    CHECK(identity.Create(L"CN=NYCDesk Session", std::wstring(container, container + std::strlen(container))));
    PCCERT_CONTEXT cert = identity.certificate();
    CHECK(cert != nullptr);
    if (cert != nullptr) {
      // 下面用 -strparse 4 取 tbsCertificate：那条前提是外层 SEQUENCE 的头为 4 字节
      // （30 82 len len），2048 位证书的长度必然 > 255，这个前提才成立。
      CHECK(cert->cbCertEncoded > 512);
      // 用 Win32 而不是 fopen/fwrite：后者在 MSVC /W4 /WX 下是 C4996 错误（同 encoder_mf.cpp 的先例）。
      HANDLE file = ::CreateFileA(cert_der.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
      CHECK(file != INVALID_HANDLE_VALUE);
      if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        CHECK(::WriteFile(file, cert->pbCertEncoded, cert->cbCertEncoded, &written, nullptr) != FALSE);
        CHECK(written == cert->cbCertEncoded);
        ::CloseHandle(file);
      }

      std::string ignored;
      std::string version_out;
      const bool have_openssl = Run("openssl version 2>&1", &version_out) == 0;
      std::printf("  openssl: %s", version_out.c_str());
      // 找不到 openssl 就是**没验**，不是通过：这里判红，免得"什么都没跑"冒充绿。
      CHECK(have_openssl);

      if (have_openssl) {
        const std::string base = "openssl asn1parse -in " + Quote(cert_der) + " -inform DER";
        CHECK(Run(base + " -strparse 4 -noout -out " + Quote(tbs_der) + " 2>&1", &ignored) == 0);

        // 证书里有两处 BIT STRING：subjectPublicKeyInfo 的公钥，和最后那个 signatureValue。
        // 取**最后**一处；偏移由 asn1parse 自己给出，不手写 ASN.1 解析（那份解析就是又一份
        // 会和实现一起错的东西）。
        std::string listing;
        const int listed = Run(base + " 2>&1", &listing);
        CHECK(listed == 0);
        const std::size_t bit_at = listing.rfind("prim: BIT STRING");
        CHECK(bit_at != std::string::npos);
        if (listed == 0 && bit_at != std::string::npos) {
          const std::size_t line_at = listing.rfind('\n', bit_at) == std::string::npos
                                          ? 0
                                          : listing.rfind('\n', bit_at) + 1;
          const unsigned long sig_offset =
              std::strtoul(listing.c_str() + line_at, nullptr, 10);
          CHECK(sig_offset < cert->cbCertEncoded);
          CHECK(Run(base + " -strparse " + std::to_string(sig_offset) + " -noout -out " +
                        Quote(sig_bin) + " 2>&1",
                    &ignored) == 0);
          CHECK(Run("openssl x509 -inform DER -in " + Quote(cert_der) + " -pubkey -noout -out " +
                        Quote(pub_pem) + " 2>&1",
                    &ignored) == 0);

          std::string verify_out;
          const int verified = Run("openssl dgst -sha256 -verify " + Quote(pub_pem) + " -signature " +
                                       Quote(sig_bin) + " " + Quote(tbs_der) + " 2>&1",
                                   &verify_out);
          if (verified != 0) {
            std::printf("  openssl 验签失败（客户端看到的就是这一类失败）:\n%s", verify_out.c_str());
          }
          CHECK(verified == 0);
        }
      }
    }
    exit_code = win_test::Finish("selfsigned_cert");
  }  // identity 析构：NCryptDeleteKey 删掉上面建的容器

  // 无论断言过没过都把临时目录收掉：失败时的判据是日志里的 openssl 输出，不需要留痕。
  (void)::DeleteFileA(cert_der.c_str());
  (void)::DeleteFileA(tbs_der.c_str());
  (void)::DeleteFileA(sig_bin.c_str());
  (void)::DeleteFileA(pub_pem.c_str());
  (void)::RemoveDirectoryA(dir.c_str());
  return exit_code;
}
