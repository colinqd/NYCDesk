// 1809 降级取链（NYCD-431）：Schannel 的 1.2-legacy 凭据拿不到对端出示的证书链
// （SECPKG_ATTR_REMOTE_CERTIFICATES 0x5F 与串行化 0x75 都取不到数据，Win11 正常）时，
// 签发者从本机证书库找。平台私有：实现都在 tls_schannel.cpp；
// 单测用 CERT_STORE_PROV_MEMORY 注入内存库直测 FindIssuerInStore（Win11 上没有
// 可复现的 1809 触发点，见 reports/NYCD-431.md）。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_ISSUER_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_ISSUER_HPP_

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 在 store 里找「确实签发了 leaf」的那张证书。两个判据缺一不可：
//   a) 候选的 Subject 与 leaf 的 Issuer 名匹配（CertCompareCertificateName，粗筛）；
//   b) CryptVerifyCertificateSignatureEx 验签通过（候选的钥匙真签了 leaf）。
// 找到 → Ok + duplicate context（调用方负责 CertFreeCertificateContext）；
// 没有 → ChainIncomplete（「库里没有」与「验不过」同码：对调用方都是 fail-closed）。
Status FindIssuerInStore(HCERTSTORE store, PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer);

// 降级路径入口（只在 0x5F/0x75 都拿不到数据时被调用）。按序检查三个系统库：
// CurrentUser\CA（Windows 会把握手时对端出示的中间证书缓存在这里，命中概率最高）、
// LocalMachine\CA、CurrentUser\ROOT。第一个找到「验签通过」的候选即返回；
// 库打不开只记日志继续；全部无 → ChainIncomplete。不做 AIA 联网取链（保持离线）。
Status FindIssuerFromLocalStores(PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_ISSUER_HPP_
