// 服务端证书**凭据失效与自愈**的用例（2026-12-30 生产事故：宿主会话 TLS 凭据容器丢失）。
//
// 现场：宿主（持久身份）运行中，证书绑定的 CNG 容器被另一个进程删掉后，每条新握手都
// `AcquireCredentialsHandle 失败 0x8009030D`（SEC_E_UNKNOWN_CREDENTIALS），诊断
// `container="NYCDeskSession-..." private_key=0 key_err=0x80090016`；旧自愈分支只认
// SEC_E_NO_CREDENTIALS(0x8009030E)，从未触发，重启才恢复。
//
// 本用例把失效造出来，并走产品同一条握手路径（AcceptSession → HandshakeServer）：
//   1. 持久身份基线握手成功；
//   2. 删掉它的 CNG 容器后 AcquireServerCredential 必须报 0x8009030D —— 造不出这个红，
//      后面的自愈断言就没有意义；
//   3. 同一身份的下一次握手必须自愈成功（重新导入同一份 PFX 把容器按原名补回来，pin 不变）；
//   4. 持久身份的容器在身份对象析构后仍在（不随进程退出被删）。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <winsock2.h>

#include <windows.h>
#include <wincrypt.h>
#include <ncrypt.h>

#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "tls_schannel_server.hpp"
#include "tls_schannel_server_core.hpp"

#include "check.hpp"
#include "key_container.hpp"
#include "temp_dir.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::AcceptSession;
using nycdesk::transport::CreateTlsServerIdentity;
using nycdesk::transport::DeleteStoredTlsIdentity;
using nycdesk::transport::DialSession;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::OpenListener;
using nycdesk::transport::SchannelServerIdentity;
using nycdesk::transport::SessionTlsConfig;
using nycdesk::transport::SessionTlsInfo;
using nycdesk::transport::Socket;
using nycdesk::transport::TlsServerIdentity;
using nycdesk::transport::TlsServerIdentityInfo;
using nycdesk::transport::TlsServerIdentityOptions;
using nycdesk::test_support::Check;

bool ContainerExists(const std::wstring& container) {
  if (container.empty()) {
    return false;
  }
  NCRYPT_PROV_HANDLE provider = 0;
  if (::NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
    return false;
  }
  NCRYPT_KEY_HANDLE key = 0;
  const SECURITY_STATUS opened = ::NCryptOpenKey(provider, &key, container.c_str(), 0, 0);
  if (opened == ERROR_SUCCESS) {
    (void)::NCryptFreeObject(key);
  }
  (void)::NCryptFreeObject(provider);
  return opened == ERROR_SUCCESS;
}

SECURITY_STATUS Acquire(PCCERT_CONTEXT cert, CredHandle* cred) {
  return nycdesk::transport::tls_core::AcquireServerCredential(
      cert, SP_PROT_SSL3_SERVER | SP_PROT_TLS1_SERVER | SP_PROT_TLS1_1_SERVER, cred);
}

// 产品同一条服务端路径：AcceptSession → MakeProvider → HandshakeServer；
// 客户端走 DialSession（真 TCP 回环 + 真 Schannel 握手 + pin 校验）。
bool HandshakeOnce(TlsServerIdentity* identity, const std::string& pin, std::string* negotiated) {
  Listener* raw_listener = nullptr;
  if (!nycdesk::IsOk(OpenListener("127.0.0.1", 0, &raw_listener)) || raw_listener == nullptr) {
    return false;
  }
  std::unique_ptr<Listener> listener(raw_listener);
  const std::uint16_t port = listener->bound_port();
  Status server_status = Status::IoError;
  SessionTlsInfo server_info;
  std::thread server([&] {
    Socket* raw_tcp = nullptr;
    if (!nycdesk::IsOk(listener->Accept(&raw_tcp, 5000)) || raw_tcp == nullptr) {
      return;
    }
    std::unique_ptr<Socket> accepted;
    server_status = AcceptSession(std::unique_ptr<Socket>(raw_tcp), identity, 5000, &accepted,
                                  &server_info);
    if (accepted != nullptr) {
      accepted->Close();
    }
  });
  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  SessionTlsConfig tls;
  tls.peer_spki_pin_sha256_hex = pin;
  Socket* raw_client = nullptr;
  SessionTlsInfo client_info;
  const Status client_status = DialSession(endpoint, tls, 5000, &raw_client, &client_info);
  if (raw_client != nullptr) {
    raw_client->Close();
    delete raw_client;
  }
  server.join();
  listener->Close();
  if (!nycdesk::IsOk(server_status) || !nycdesk::IsOk(client_status)) {
    return false;
  }
  *negotiated = server_info.negotiated_version;
  // 服务端不要求客户端证书，所以 server_info.peer_pin 为空；pin 校验看客户端看到的服务端 pin。
  return !negotiated->empty() && client_info.peer_pin == pin;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  WSADATA wsa{};
  if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::printf("FAIL WSAStartup\n");
    return 2;
  }
  const std::string directory = nycdesk::test_support::MakeTempDir("tls-lifetime");
  const std::string base = directory + "\\host-identity";

  TlsServerIdentityOptions options;
  options.stored_identity_path = base;
  TlsServerIdentityInfo info;
  TlsServerIdentity* raw = nullptr;
  const Status loaded = CreateTlsServerIdentity(options, &raw, &info);
  Check(nycdesk::IsOk(loaded), "创建持久身份");
  if (!nycdesk::IsOk(loaded) || raw == nullptr) {
    ::WSACleanup();
    return 1;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw);
  auto* schannel = static_cast<SchannelServerIdentity*>(raw);
  const std::string pin_before(identity->SpkiPin());
  const std::wstring container = schannel->key_container();
  Check(!pin_before.empty(), "SPKI pin 非空");
  Check(!container.empty(), "持久身份容器名非空");
  Check(ContainerExists(container), "初始容器存在");

  std::string negotiated;
  Check(HandshakeOnce(identity.get(), pin_before, &negotiated), "基线握手成功");
  Check(!negotiated.empty(), "基线协商出版本");

  // 1) 造失效：删掉证书的 CNG 容器（等价于另一个宿主进程退出时误删共享容器）。
  Check(nycdesk::platform::DeleteKeyContainer(container), "删除 CNG 容器");
  Check(!ContainerExists(container), "容器已删除");
  {
    CredHandle cred{};
    const SECURITY_STATUS status = Acquire(schannel->certificate(), &cred);
    Check(status == SEC_E_UNKNOWN_CREDENTIALS, "容器缺失时 AcquireServerCredential 报 0x8009030D");
    if (status == SEC_E_OK) {
      (void)::FreeCredentialsHandle(&cred);
    }
  }

  // 2) 自愈：下一次握手必须重新导入同一份 PFX 把容器按原名补回来，pin 不变。
  negotiated.clear();
  Check(HandshakeOnce(identity.get(), pin_before, &negotiated), "删容器后下一握手自愈成功");
  Check(std::string(identity->SpkiPin()) == pin_before, "自愈后 SPKI pin 不变");
  Check(schannel->key_container() == container, "自愈后容器名不变");
  Check(ContainerExists(container), "自愈后容器按原名重建");

  // 3) 持久容器不随身份对象析构被删（另一个宿主进程可能正在用它）。
  identity.reset();
  Check(ContainerExists(container), "身份析构后持久容器仍在");

  // 清理：显式重置把身份文件与持久容器一起删。
  std::string error;
  Check(nycdesk::IsOk(DeleteStoredTlsIdentity(base, &error)), "显式重置身份");
  Check(error.empty(), "重置无错误");
  Check(!ContainerExists(container), "重置后持久容器删除");
  (void)::RemoveDirectoryA(directory.c_str());
  ::WSACleanup();
  return nycdesk::test_support::Finish("tls_identity_lifetime");
}
