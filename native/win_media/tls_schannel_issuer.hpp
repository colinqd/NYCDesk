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

#include <cstddef>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 在 store 里找「确实签发了 leaf」的那张证书。两个判据缺一不可：
//   a) 候选的 Subject 与 leaf 的 Issuer 名匹配（CertCompareCertificateName，粗筛）；
//   b) CryptVerifyCertificateSignatureEx 验签通过（候选的钥匙真签了 leaf）。
// 找到 → Ok + duplicate context（调用方负责 CertFreeCertificateContext）；
// 没有 → ChainIncomplete（「库里没有」与「验不过」同码：对调用方都是 fail-closed）。
Status FindIssuerInStore(HCERTSTORE store, PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer);

// 本机证书库兜底（降级顺序的第 2 级，见 FindIssuerFromFallbackSources）：按序检查
// CurrentUser\CA（旧机制：Windows 曾在这里缓存握手出示的中间证书）、LocalMachine\CA、
// CurrentUser\ROOT。第一个找到「验签通过」的候选即返回；库打不开只记日志继续；
// 全部无 → ChainIncomplete。不做 AIA 联网取链（保持离线）。
Status FindIssuerFromLocalStores(PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer);

// 降级路径入口（只在 0x5F/0x75 都拿不到数据时被调用），顺序按 NYCD-428 现场证据定：
//   1) 随包签发 CA —— 载有本代码的模块（exe/dll）旁边的 signaling-ca.pem（PEM 或 DER，
//      放签发 CA 一张）。428 实测 Schannel 手动校验模式**不缓存**对端出示的中间证书，
//      「本机库恰好有」在全新 1809 上不成立，随包文件才是可复现的第一来源。
//   2) 本机证书库 —— CurrentUser\CA → LocalMachine\CA → CurrentUser\ROOT，兜底（手工
//      装过 CA 的机器照常工作）。
// 都没有 → ChainIncomplete。随包文件只是「提示」：能不能当签发者要过验签，是不是预期
// 身份仍由上层 pin 常量时间比较裁决 —— 文件被换最多导致 PinMismatch，不可能假接受。
Status FindIssuerFromFallbackSources(PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer);

// 在给定字节里找「确实签发了 leaf」的证书（DER 拼接；随包 CA 与测试注入共用）。
// 找到 → Ok + duplicate context（调用方负责 CertFreeCertificateContext）；
// 没有/解析不出/验不过 → ChainIncomplete。
Status FindIssuerInBytes(PCCERT_CONTEXT leaf, const BYTE* data, std::size_t size,
                         PCCERT_CONTEXT* issuer);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_ISSUER_HPP_
