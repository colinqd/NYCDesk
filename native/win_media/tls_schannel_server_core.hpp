// 会话通道服务端 TLS 的**机械层**（平台私有，不进 include/）。
//
// 为什么单独一个文件：产品服务端（tls_schannel_server.cpp）与 W1.6b 回环用例
// （tests/tls_loopback_test.cpp）跑的是同一套 Schannel 序列 —— 自签身份 → 服务端凭据 →
// AcceptSecurityContext 循环。这套序列是 SSPI 的硬约束，没有第二种写法，抄两遍就是
// 两倍维护面；而且 dup 门禁的绝对上限只剩几百 token 余量（042414a 实测 headroom=279），
// 第二份拷贝直接把它顶破。用例真正独有的只是"握手之后发什么"，那部分留在用例里。
//
// 这里的东西都不是契约：产品侧只用 CreateTlsServerIdentity + TlsServerIdentity::MakeProvider。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_CORE_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_CORE_HPP_

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <windows.h>
#include <winternl.h>

#include <wincrypt.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>
#include <bcrypt.h>
#include <ncrypt.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace nycdesk {
namespace transport {
namespace tls_core {

// 进程内自签身份：CNG 持久命名容器 + CryptoAPI 模板编码的证书。
// 为什么必须"持久命名容器"：Schannel 服务端凭据只认 CERT_KEY_PROV_INFO 指到的容器，
// 临时 CNG 句柄（CERT_KEY_CONTEXT）与 PKCS12_NO_PERSIST_KEY 都被拒为 SEC_E_NO_CREDENTIALS（W1.6b 实测）。
class EphemeralIdentity {
 public:
  ~EphemeralIdentity();

  EphemeralIdentity() = default;
  EphemeralIdentity(const EphemeralIdentity&) = delete;
  EphemeralIdentity& operator=(const EphemeralIdentity&) = delete;

  // subject_cn 形如 L"CN=NYCDesk Session"；container_name 必须进程内唯一（析构即删）。
  // validity_days：证书有效期。持久身份的证书要活过很多次重启（3650），一次性身份 1 天。
  bool Create(const wchar_t* subject_cn, const std::wstring& container_name,
              DWORD validity_days = 1);

  PCCERT_CONTEXT certificate() const { return cert_; }

 private:
  PCCERT_CONTEXT cert_{nullptr};
  NCRYPT_KEY_HANDLE key_{0};
  NCRYPT_PROV_HANDLE provider_{0};
};

// 把证书（连同持久容器里的私钥）导出成 PKCS#12 文件：持久身份的落盘格式。
//
// 为什么用 PFX 而不是「证书 DER + 另建一个长期容器」：容器是每用户私有的、只能由本机
// 重新导入，不能备份也不能搬到另一台机器；PFX 是一份可备份、可删除、两个平台同一个
// 格式的文件（Linux 侧同一个文件、同一套口令为空/文件权限 0600 的口径）。
// 代价必须说清楚：私钥因此变成**可导出**的（文件里就有），保护边界从"CNG 不可导出"
// 降为"文件权限"（Windows DACL / Linux 0600）——这是持久身份必须落盘的必然代价。
// Windows 侧导入 PFX 时私钥会持久化到用户 KSP（容器名 = PFX 的 friendlyName）：
// 持久身份带 PKCS12_ALLOW_OVERWRITE_KEY 复用同名容器，容器随身份文件同寿命、
// 不随进程退出删除（2026-12-30 事故）；只有进程内自签的 EphemeralIdentity 才用
// 进程唯一容器名并在析构时删除。
bool ExportIdentityPfx(PCCERT_CONTEXT cert, const std::string& path);

// 叶子证书 SPKI 的 SHA-256（64 位小写 hex）。两侧 pin 校验都用它，口径必须只有一份。
bool SpkiPinHex(PCCERT_CONTEXT cert, std::string* hex);

// 服务端凭据（INBOUND）。只允许调用方声明的协议集合，禁用位由调用方给。
SECURITY_STATUS AcquireServerCredential(PCCERT_CONTEXT cert, DWORD disabled_protocols, CredHandle* cred);

// 握手期的 IO：产品走 Socket + Deadline，用例走裸 SOCKET + 延迟注入。
// 超时要与 IO 错误分开报，否则调用方只能一律当断链（Timeout 是可诊断的）。
enum class IoResult { Ok, Timeout, Error };

struct HandshakeIo {
  std::function<IoResult(std::vector<char>*)> read_record;      // 读一条完整 TLS 记录（含 5 字节头）
  std::function<bool(const char*, std::size_t)> write_record;   // 写出握手输出字节
};

enum class HandshakeResult { Ok, Timeout, IoError };

// 跑完一次服务端握手。ctx/started 由调用方持有：失败时调用方负责清理已建的安全上下文。
HandshakeResult RunServerHandshake(CredHandle* cred, CtxtHandle* ctx, bool* started, DWORD request_flags,
                                   const HandshakeIo& io);

}  // namespace tls_core
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_CORE_HPP_
