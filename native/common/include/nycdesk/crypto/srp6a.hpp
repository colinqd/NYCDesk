// SRP-6a（RFC 5054）纯算法状态机。不含 TLS、不含网络、不碰平台 API。
//
// ============================ 与 RFC 5054 的差异（评审必看） ============================
// 1) 会话密钥 K 的定义：
//    RFC 5054 §2.6 允许 K = SHA1(S)（或 SHA_Interleave）。本项目统一采用
//        K = H(PAD(S))          // PAD(S) = S 的大端定长表示（1024 组 128B / 2048 组 256B）
//    即「先哈希 premaster，再进 M1/M2」。所以会话密钥供上层使用的就是 K 本身；
//    SrpClientFinish/SrpServerFinish 输出的 session_key 即 K（SHA-1 时 20 字节后补 0 到 32，
//    SHA-256 时正好 32 字节）。这与 RFC 5054 附录 B 的 <premaster secret> 是**不同**量：
//    附录 B 给的是 S，不是 K。KAT 因此断言 S（逐位）以及 M1/M2 的自洽。
// 2) M1/M2 的输入按 RFC 5054/2945 的定长填充：
//        M1 = H( H(N) xor H(g) | H(I) | s | PAD(A) | PAD(B) | K )
//        M2 = H( PAD(A) | M1 | K )
//    其中 H(N) 与 H(g) 的输入都按 N 的字节长度左侧补零；H(I) 是用户名本身的哈希（不含 ':'）。
// 3) SHA-1 只用于复现 RFC 5054 附录 B 的 KAT（那批向量基于 SHA-1）。
//    **生产默认 SHA-256 + RFC 5054 2048 位组**；不要把 SrpHash::Sha1 用于新部署。
// 4) 随机数（本次交付的已知短板）：
//    a/b 与 salt 在未注入固定值时来自 std::random_device + std::mt19937_64。
//    这只保证「测得出、跑得动」，**不是 CSPRNG**。P1-4 接 TLS 时必须改为平台 CSPRNG
//    （Windows: BCryptGenRandom / Schannel 侧密钥材料），见 reports/stage-p1-security-srp.md。
//    SrpConfig::ephemeral_secret / fixed_salt 仅用于单测的确定性复现，生产不要设置。
// ======================================================================================

#ifndef NYCDESK_CRYPTO_SRP6A_HPP_
#define NYCDESK_CRYPTO_SRP6A_HPP_

#include <array>
#include <cstdint>
#include <string_view>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/bignum.hpp"

namespace nycdesk {
namespace crypto {

enum class SrpHash : std::uint8_t { Sha1, Sha256 };  // Sha1 仅 KAT，生产用 Sha256

enum class SrpGroup : std::uint8_t { Rfc5054_1024, Rfc5054_2048 };

struct SrpConfig {
  std::string_view username;
  std::string_view password;
  SrpGroup group{SrpGroup::Rfc5054_2048};
  SrpHash hash{SrpHash::Sha256};

  // 仅单测使用：固定 256 位 ephemeral（客户端当 a，服务端当 b）。
  std::array<std::uint8_t, 32> ephemeral_secret{};
  bool use_fixed_ephemeral{false};

  // 仅单测使用：固定 16 字节 salt（服务端 Start 使用）。
  std::array<std::uint8_t, 16> fixed_salt{};
  bool use_fixed_salt{false};
};

// A/B 为 big-endian **定长**（左侧补零到 N 的字节长度：1024 组 128、2048 组 256）。
struct SrpClientHello {
  std::uint8_t A[256];
  std::uint16_t A_len;
};

struct SrpServerHello {
  std::uint8_t B[256];
  std::uint16_t B_len;
  std::uint8_t salt[16];
};

// 客户端第一步：生成 a 与 A。state 由本函数分配，失败时不会被置为非空。
Status SrpClientStart(const SrpConfig& config, SrpClientHello* out, void** state);

// 客户端第二步：校验 B，算 S/K/M1，并预计算期望的 M2。
// 成功时 *keep_alive = state（所有权仍归调用方，最终只调用一次 SrpFree）。
// salt 长度 1..64（本实现的服务端固定 16）。
Status SrpClientFinish(void* state, ByteSpan server_B, ByteSpan salt,
                       std::uint8_t session_key[32], std::uint8_t proof_m1[32],
                       void** keep_alive);

// 服务端第一步：生成 salt、b、B，并内部计算 verifier v。
Status SrpServerStart(const SrpConfig& config, SrpServerHello* out, void** state);

// 服务端第二步：校验 A，算 S/K/期望 M1；*ok 表示客户端 M1 是否匹配。
// 认证失败（M1 不匹配）返回 Status::Ok 且 *ok=false；协议错误（A 非法）返回错误。
// client_m1 长度必须等于所选哈希的输出长度（SHA-1 20 / SHA-256 32）。
Status SrpServerFinish(void* state, ByteSpan client_A, ByteSpan client_m1,
                       std::uint8_t session_key[32], std::uint8_t proof_m2[32], bool* ok);

// 客户端校验服务端 M2。m2 长度必须等于所选哈希的输出长度。
Status SrpClientVerifyServer(void* state, ByteSpan m2, bool* ok);

// 释放状态（可在任意阶段调用一次；空指针安全）。
void SrpFree(void* state);

// ---------------------------------------------------------------------------
// KAT 用的内部量（仅 tests/native/srp6a_test.cpp 使用；生产路径不要依赖）。
// 这些函数与状态机共用同一套内部实现，因此断言它们等价于断言状态机的中间量。
// ---------------------------------------------------------------------------
namespace srp_detail {

Status ComputeK(const SrpConfig& config, BigUint* out);       // k = H(N | PAD(g))
Status ComputeX(const SrpConfig& config, ByteSpan salt, BigUint* out);  // x = H(s | H(I:P))
Status ComputeV(const SrpConfig& config, ByteSpan salt, BigUint* out);  // v = g^x mod N
Status ComputeU(const SrpConfig& config, const BigUint& a_value, const BigUint& b_value,
                BigUint* out);  // u = H(PAD(A) | PAD(B))

// 客户端 premaster：S = (B - k*g^x)^(a + u*x) mod N。
Status ComputeClientPremaster(const SrpConfig& config, ByteSpan salt, ByteSpan ephemeral_a,
                              const BigUint& server_B, BigUint* out);
// 服务端 premaster：S = (A * v^u)^b mod N。
Status ComputeServerPremaster(const SrpConfig& config, ByteSpan salt, ByteSpan ephemeral_b,
                              const BigUint& client_A, BigUint* out);

}  // namespace srp_detail

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_SRP6A_HPP_
