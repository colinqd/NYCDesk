// SRP verifier 落盘（v = g^x mod N）：只存 salt 与 verifier，不存口令/配对码。
//
// ============================ 文件格式 v1 ============================
// UTF-8 文本，五行，行序固定，行尾 \n（读取时兼容 \r\n）：
//     NYCVERIFIER 1
//     group rfc5054-2048
//     hash sha256
//     salt <32 位十六进制，16 字节>
//     verifier <512 位十六进制，256 字节定长大端（左侧补零）>
// 值定义：x = H(salt | H("I:P"))，v = g^x mod N（与 crypto/srp6a 的 srp_detail::ComputeV 同源）。
// N/g 由 group 决定；本模块只接受 2048 位组（生产组），其它组在保存/读取时返回 NotSupported。
//
// ============================ 迁移与失败语义 ============================
// * 版本是硬门禁：第一行版本号不认识 → NotSupported，**绝不**按旧/新格式猜读。
//   未来升版由新版本号承载，旧文件要么继续可读（版本不变），要么显式失败（让运维重建）。
// * group/hash 按名字映射，未知名字 → NotSupported；sha1 仅用于 RFC 5054 附录 B 的 KAT，
//   不允许落盘（返回 NotSupported），避免把测试配置带上线。
// * 损坏（缺行/多行/重复或未知键/hex 非法/长度不符/verifier 全零）→ InvalidArgument。
// * 文件不存在 → NotFound；读失败 → IoError；保存失败 → 对应 IoError/Busy。
// * 权限与原子性复用 crypto/secure_file：临时文件 + rename + ACL（仅当前用户可写）。
//
// ============================ 为什么不接 host 握手 ============================
// host 当前每个会话都在内存里现算 verifier，不落盘：verifier 绑定了那个会话的 salt，
// 持久化上一次的 verifier 会让下一次会话的 salt 对不上，配对必然失败。
// 本模块服务「可复用口令/长期设备凭据」模式，接入前需要产品决策
// （reports/e9-security-review-package.md R-3）。当前 host 仍用内存 verifier，
// 本模块只提供存储能力与其失败语义，不改变既有配对行为。
//
// 不用 DPAPI 的理由：verifier 是单向值（不含口令），ACL 已隔离同机其它用户；
// DPAPI CurrentUser 会让文件无法跨账户/跨机迁移，而本模块的迁移策略是「删除后重生」。

#ifndef NYCDESK_CRYPTO_VERIFIER_STORE_HPP_
#define NYCDESK_CRYPTO_VERIFIER_STORE_HPP_

#include <array>
#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/bignum.hpp"
#include "nycdesk/crypto/srp6a.hpp"

namespace nycdesk {
namespace crypto {

inline constexpr std::size_t kVerifierSaltBytes = 16;

// 一条 verifier 记录（对应文件五行的内容）。
struct SrpVerifierRecord {
  SrpGroup group{SrpGroup::Rfc5054_2048};
  SrpHash hash{SrpHash::Sha256};
  std::array<std::uint8_t, kVerifierSaltBytes> salt{};
  std::array<std::uint8_t, kBigUintBytes> verifier{};  // 定长大端，前导零
};

// 用给定的 salt 与 config 里的口令算 verifier。config 只用于取 I:P 与组/哈希，
// salt 必须由调用方提供（生产走 CSPRNG）；不读不写文件。
Status ComputeVerifier(const SrpConfig& config, const std::array<std::uint8_t, kVerifierSaltBytes>& salt,
                       SrpVerifierRecord* out);

// 生成 16 字节 salt（平台 CSPRNG）→ 算 verifier → 原子落盘。
Status CreateVerifierFile(const std::string& path, const SrpConfig& config, SrpVerifierRecord* out);

// 原子保存（覆盖语义；并发保存由 FileLock 串行化）。
Status SaveVerifier(const std::string& path, const SrpVerifierRecord& record);

// 严格解析并校验；不做「自动修复」。
Status LoadVerifier(const std::string& path, SrpVerifierRecord* out);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_VERIFIER_STORE_HPP_
