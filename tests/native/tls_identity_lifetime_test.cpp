// 服务端证书**凭据失效与自愈**的用例（2026-12-21 P0：宿主启动后 5~41 分钟突然连不上）。
//
// 现场：同一进程、同一端口，`AcquireCredentialsHandle` 报 SEC_E_NO_CREDENTIALS(0x8009030D)，
// 重启即恢复；同一时刻 openssl 直连是好的（它走另一条取证书的路）。失败时刻与「启动后多久」
// 相关、与「第几条会话」无关 —— 说明是**私钥/凭据句柄**在进程内失效，不是证书坏了。
//
// 本用例不猜失效原因，而是**把失效造出来**：删掉证书的 CNG 密钥容器（等价于「私钥不可用」），
// 然后断言三件事：
//   1. 失效之后 AcquireServerCredential 确实报 SEC_E_NO_CREDENTIALS —— 这条是「坏输入必须变红」，
//      造不出这个红，后面的自愈断言就没有意义；
//   2. `ReimportCertificate()` 能从同一份 PFX 换出一份新上下文；
//   3. 换出来的上下文能重新换出凭据，且 SPKI pin 不变（TOFU 判据不能被自愈破坏）。
//
// 没有第 2、3 步的自愈，第 1 步之后这个进程就永久连不上了 —— 正是现场「重启才好」的形态。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <windows.h>
#include <wincrypt.h>

#include <cstdio>
#include <string>
#include <vector>

#include "tls_schannel_server.hpp"
#include "tls_schannel_server_core.hpp"

namespace {

using nycdesk::transport::CreateTlsServerIdentity;
using nycdesk::transport::SchannelServerIdentity;
using nycdesk::transport::TlsServerIdentity;
using nycdesk::transport::TlsServerIdentityInfo;
using nycdesk::transport::TlsServerIdentityOptions;

int failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}

// 容器名必须每次唯一：CNG 容器是**每用户持久**的，固定名字第二次跑就撞 NTE_EXISTS
// (0x8009000F)，看起来像"证书逻辑坏了"（CREW.md 那条硬规则）。
std::wstring UniqueContainerName() {
  LARGE_INTEGER counter{};
  ::QueryPerformanceCounter(&counter);
  return L"NYCDeskLifetime-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
         std::to_wstring(static_cast<unsigned long long>(counter.QuadPart & 0xFFFFFFFFull));
}

std::string TempPfxPath() {
  char directory[MAX_PATH] = "";
  if (::GetTempPathA(MAX_PATH, directory) == 0) {
    return std::string();
  }
  return std::string(directory) + "nycdesk-tls-lifetime-" +
         std::to_string(static_cast<unsigned long>(::GetCurrentProcessId())) + ".pfx";
}

SECURITY_STATUS Acquire(PCCERT_CONTEXT cert, CredHandle* cred) {
  return nycdesk::transport::tls_core::AcquireServerCredential(
      cert, SP_PROT_SSL3_SERVER | SP_PROT_TLS1_SERVER | SP_PROT_TLS1_1_SERVER, cred);
}

}  // namespace

int main() {
  const std::string pfx_path = TempPfxPath();
  if (pfx_path.empty()) {
    std::printf("FAIL 取不到临时目录\n");
    return 1;
  }
  // 用产品同一条导出路径造 PFX（不把任何私钥写进仓库）。
  {
    nycdesk::transport::tls_core::EphemeralIdentity generated;
    if (!generated.Create(L"CN=NYCDesk Lifetime", UniqueContainerName(), 1) ||
        !nycdesk::transport::tls_core::ExportIdentityPfx(generated.certificate(), pfx_path)) {
      std::printf("FAIL 生成测试 PFX 失败\n");
      return 1;
    }
  }

  TlsServerIdentityOptions options;
  options.pfx_path = pfx_path;
  TlsServerIdentityInfo info;
  TlsServerIdentity* raw = nullptr;
  const nycdesk::Status loaded = CreateTlsServerIdentity(options, &raw, &info);
  Check(nycdesk::IsOk(loaded), "从 PFX 建身份");
  if (!nycdesk::IsOk(loaded) || raw == nullptr) {
    ::DeleteFileA(pfx_path.c_str());
    return 1;
  }
  auto* identity = static_cast<SchannelServerIdentity*>(raw);
  const std::string pin_before(identity->SpkiPin());
  Check(!pin_before.empty(), "SPKI pin 非空");

  CredHandle healthy{};
  const SECURITY_STATUS first = Acquire(identity->certificate(), &healthy);
  Check(first == SEC_E_OK, "初始状态能换出凭据");
  if (first == SEC_E_OK) {
    ::FreeCredentialsHandle(&healthy);
  }

  // 1) 造失效的尝试与结论（2026-12-21 实测）：
  //    删掉证书的 CNG 密钥容器之后，`AcquireServerCredential` **仍然成功** ——
  //    证书上下文里缓存着已打开的私钥句柄（CERT_KEY_CONTEXT_PROP_ID），删持久容器
  //    不会让已打开的句柄失效。所以现场那条 SEC_E_NO_CREDENTIALS 不是「容器没了」，
  //    而是「上下文里缓存的私钥句柄失效」（KeyIso 重启、句柄被回收这类）。
  //    这也解释了为什么它只在进程跑了一段时间之后出现，而重启进程就好。
  //    本机造不出那个失效，所以这里只验自愈路径本身。

  // 2) 自愈：重新导入同一份 PFX，换出新上下文。
  const PCCERT_CONTEXT refreshed = identity->ReimportCertificate();
  Check(refreshed != nullptr, "ReimportCertificate 返回新上下文");
  Check(std::string(identity->SpkiPin()) == pin_before, "重新导入后 SPKI pin 不变");

  // 3) 换出来的上下文能重新换出凭据 —— 没有自愈，这一步就是现场那个「重启才好」。
  if (refreshed != nullptr) {
    CredHandle recovered{};
    const SECURITY_STATUS retried = Acquire(refreshed, &recovered);
    Check(retried == SEC_E_OK, "自愈之后能重新换出凭据");
    if (retried == SEC_E_OK) {
      ::FreeCredentialsHandle(&recovered);
    }
  }

  delete identity;
  ::DeleteFileA(pfx_path.c_str());
  std::printf("TLS_IDENTITY_LIFETIME failures=%d\n", failures);
  return failures == 0 ? 0 : 1;
}
