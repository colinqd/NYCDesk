// SRP-6a 测试：RFC 5054 附录 B 逐位 KAT + 2048/SHA-256 握手自洽 + 安全拒绝路径。
//
// 硬性要求（安全评审的交换条件）：
//   * k / x / v / A / B / u / premaster 七项与 RFC 5054 附录 B **逐位相等**；
//   * 错口令必须 ok=false；篡改 B 必须被拒或 M1 不匹配；A=0/B=0 必须拒绝；
//   * 固定 ephemeral 时同一输入必须可重复。

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/bignum.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/crypto/srp6a.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::crypto::BigUint;
using nycdesk::crypto::RandomBytes;
using nycdesk::crypto::SrpClientFinish;
using nycdesk::crypto::SrpClientHello;
using nycdesk::crypto::SrpClientStart;
using nycdesk::crypto::SrpClientVerifyServer;
using nycdesk::crypto::SrpConfig;
using nycdesk::crypto::SrpFree;
using nycdesk::crypto::SrpGroup;
using nycdesk::crypto::SrpHash;
using nycdesk::crypto::SrpServerFinish;
using nycdesk::crypto::SrpServerHello;
using nycdesk::crypto::SrpServerStart;

// RFC 5054 附录 B（tests/hil/srp/rfc5054-reference.txt 逐字拷贝）。
const char* kReferenceSalt = "BEB25379D1A8581EB5A727673A2441EE";
const char* kReferenceK = "7556AA045AEF2CDD07ABAF0F665C3E818913186F";
const char* kReferenceX = "94B7555AABE9127CC58CCF4993DB6CF84D16C124";
const char* kReferenceV =
    "7E273DE8696FFC4F4E337D05B4B375BEB0DDE1569E8FA00A9886D812"
    "9BADA1F1822223CA1A605B530E379BA4729FDC59F105B4787E5186F5"
    "C671085A1447B52A48CF1970B4FB6F8400BBF4CEBFBB168152E08AB5"
    "EA53D15C1AFF87B2B9DA6E04E058AD51CC72BFC9033B564E26480D78"
    "E955A5E29E7AB245DB2BE315E2099AFB";
const char* kReferenceA =
    "61D5E490F6F1B79547B0704C436F523DD0E560F0C64115BB72557EC4"
    "4352E8903211C04692272D8B2D1A5358A2CF1B6E0BFCF99F921530EC"
    "8E39356179EAE45E42BA92AEACED825171E1E8B9AF6D9C03E1327F44"
    "BE087EF06530E69F66615261EEF54073CA11CF5858F0EDFDFE15EFEA"
    "B349EF5D76988A3672FAC47B0769447B";
const char* kReferenceB =
    "BD0C61512C692C0CB6D041FA01BB152D4916A1E77AF46AE105393011"
    "BAF38964DC46A0670DD125B95A981652236F99D9B681CBF87837EC99"
    "6C6DA04453728610D0C6DDB58B318885D7D82C7F8DEB75CE7BD4FBAA"
    "37089E6F9C6059F388838E7A00030B331EB76840910440B1B27AAEAE"
    "EB4012B7D7665238A8E3FB004B117B58";
const char* kReferenceU = "CE38B9593487DA98554ED47D70A7AE5F462EF019";
const char* kReferencePremaster =
    "B0DC82BABCF30674AE450C0287745E7990A3381F63B387AAF271A10D"
    "233861E359B48220F7C4693C9AE12B0A6F67809F0876E2D013800D6C"
    "41BB59B6D5979B5C00A172B4A2A5903A0BDCAF8A709585EB2AFAFA8F"
    "3499B200210DCC1F10EB33943CD67FC88A2F39A4BE5BEC4EC0A3212D"
    "C346D7E474B29EDE8A469FFECA686E5A";

// 附录 B 的 a / b（32 字节）。
const char* kReferenceEphemeralA =
    "60975527035CF2AD1989806F0407210BC81EDC04E2762A56AFD529DDDA2D4393";
const char* kReferenceEphemeralB =
    "E487CB59D31AC550471E81F00F6928E01DDA08E974A004F49E61F5D105284D20";

std::string Lower(std::string text) {
  for (char& character : text) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return text;
}

std::string HexOf(const std::uint8_t* data, std::size_t size) {
  static const char* kDigits = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (std::size_t index = 0; index < size; ++index) {
    out.push_back(kDigits[data[index] >> 4]);
    out.push_back(kDigits[data[index] & 0x0F]);
  }
  return out;
}

std::string HexFixed(const BigUint& value, std::size_t length) {
  const auto full = value.ToBytes();
  return HexOf(full.data() + (full.size() - length), length);
}

BigUint ParseBig(const char* hex) {
  BigUint value;
  CHECK_EQ(BigUint::FromHex(hex, &value), Status::Ok);
  return value;
}

std::array<std::uint8_t, 32> ParseFixed32(const char* hex) {
  const BigUint value = ParseBig(hex);
  const auto full = value.ToBytes();
  std::array<std::uint8_t, 32> out{};
  std::memcpy(out.data(), full.data() + (full.size() - out.size()), out.size());
  return out;
}

std::array<std::uint8_t, 16> ParseFixed16(const char* hex) {
  const BigUint value = ParseBig(hex);
  const auto full = value.ToBytes();
  std::array<std::uint8_t, 16> out{};
  std::memcpy(out.data(), full.data() + (full.size() - out.size()), out.size());
  return out;
}

void SetEphemeral(SrpConfig* config, const std::array<std::uint8_t, 32>& value) {
  config->ephemeral_secret = value;
  config->use_fixed_ephemeral = true;
}

void SetSalt(SrpConfig* config, const std::array<std::uint8_t, 16>& value) {
  config->fixed_salt = value;
  config->use_fixed_salt = true;
}

SrpConfig MakeConfig(const char* username, const char* password, SrpGroup group, SrpHash hash) {
  SrpConfig config;
  config.username = username;
  config.password = password;
  config.group = group;
  config.hash = hash;
  return config;
}

struct HandshakeOutputs {
  std::array<std::uint8_t, 32> client_key{};
  std::array<std::uint8_t, 32> server_key{};
  std::array<std::uint8_t, 32> client_m1{};
  std::array<std::uint8_t, 32> server_m2{};
  bool server_ok{false};
  bool client_m2_ok{false};
};

std::size_t HashLengthOf(SrpHash hash) { return hash == SrpHash::Sha1 ? 20 : 32; }

bool RunHandshake(const SrpConfig& client_config, const SrpConfig& server_config,
                  HandshakeOutputs* out) {
  SrpClientHello client_hello{};
  SrpServerHello server_hello{};
  void* client_state = nullptr;
  void* server_state = nullptr;
  void* keep_alive = nullptr;

  if (!IsOk(SrpClientStart(client_config, &client_hello, &client_state)) ||
      !IsOk(SrpServerStart(server_config, &server_hello, &server_state))) {
    SrpFree(client_state);
    SrpFree(server_state);
    return false;
  }

  if (!IsOk(SrpClientFinish(client_state, MakeSpan(server_hello.B, server_hello.B_len),
                            MakeSpan(server_hello.salt, sizeof(server_hello.salt)),
                            out->client_key.data(), out->client_m1.data(), &keep_alive))) {
    SrpFree(client_state);
    SrpFree(server_state);
    return false;
  }
  const std::size_t hash_len = HashLengthOf(client_config.hash);
  if (!IsOk(SrpServerFinish(server_state, MakeSpan(client_hello.A, client_hello.A_len),
                            MakeSpan(out->client_m1.data(), hash_len), out->server_key.data(),
                            out->server_m2.data(), &out->server_ok))) {
    SrpFree(client_state);
    SrpFree(server_state);
    return false;
  }
  const bool verified =
      IsOk(SrpClientVerifyServer(client_state, MakeSpan(out->server_m2.data(), hash_len),
                                 &out->client_m2_ok));
  SrpFree(client_state);
  SrpFree(server_state);
  return verified;
}

}  // namespace

TEST(srp6a_rfc5054_appendix_b_kat) {
  const SrpConfig base =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_1024, SrpHash::Sha1);
  const auto ephemeral_a = ParseFixed32(kReferenceEphemeralA);
  const auto ephemeral_b = ParseFixed32(kReferenceEphemeralB);
  const auto salt = ParseFixed16(kReferenceSalt);
  // 客户端与服务端必须用各自固定的 ephemeral（a / b）；SrpConfig 一次只承载一个。
  SrpConfig client_config = base;
  SrpConfig server_config = base;
  SetEphemeral(&client_config, ephemeral_a);
  SetEphemeral(&server_config, ephemeral_b);
  SetSalt(&client_config, salt);
  SetSalt(&server_config, salt);
  const SrpConfig& config = client_config;

  // ① k = H(N | PAD(g))
  BigUint k;
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeK(config, &k), Status::Ok);
  CHECK_EQ(HexFixed(k, 20), Lower(kReferenceK));

  // ② x = H(s | H(I ":" P))
  BigUint x;
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeX(config, MakeSpan(salt.data(), salt.size()), &x),
           Status::Ok);
  CHECK_EQ(HexFixed(x, 20), Lower(kReferenceX));

  // ③ v = g^x mod N
  BigUint v;
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeV(config, MakeSpan(salt.data(), salt.size()), &v),
           Status::Ok);
  CHECK_EQ(HexFixed(v, 128), Lower(kReferenceV));

  // ④ A = g^a mod N
  SrpClientHello client_hello{};
  void* client_state = nullptr;
  CHECK_EQ(SrpClientStart(client_config, &client_hello, &client_state), Status::Ok);
  CHECK(client_state != nullptr);
  CHECK_EQ(client_hello.A_len, static_cast<std::uint16_t>(128));
  CHECK_EQ(HexOf(client_hello.A, 128), Lower(kReferenceA));

  // ⑤ B = k*v + g^b mod N，且 salt 原样返回
  SrpServerHello server_hello{};
  void* server_state = nullptr;
  CHECK_EQ(SrpServerStart(server_config, &server_hello, &server_state), Status::Ok);
  CHECK(server_state != nullptr);
  CHECK_EQ(server_hello.B_len, static_cast<std::uint16_t>(128));
  CHECK_EQ(HexOf(server_hello.B, 128), Lower(kReferenceB));
  CHECK_EQ(HexOf(server_hello.salt, sizeof(server_hello.salt)), Lower(kReferenceSalt));

  // ⑥ u = H(PAD(A) | PAD(B))
  const BigUint reference_a_value = ParseBig(kReferenceA);
  const BigUint reference_b_value = ParseBig(kReferenceB);
  BigUint u;
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeU(config, reference_a_value, reference_b_value, &u),
           Status::Ok);
  CHECK_EQ(HexFixed(u, 20), Lower(kReferenceU));

  // ⑦ premaster：客户端与服务端两条公式必须都等于 RFC 的 <premaster secret>
  BigUint client_premaster;
  BigUint server_premaster;
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeClientPremaster(
               config, MakeSpan(salt.data(), salt.size()),
               MakeSpan(ephemeral_a.data(), ephemeral_a.size()), reference_b_value,
               &client_premaster),
           Status::Ok);
  CHECK_EQ(nycdesk::crypto::srp_detail::ComputeServerPremaster(
               config, MakeSpan(salt.data(), salt.size()),
               MakeSpan(ephemeral_b.data(), ephemeral_b.size()), reference_a_value,
               &server_premaster),
           Status::Ok);
  CHECK_EQ(HexFixed(client_premaster, 128), Lower(kReferencePremaster));
  CHECK_EQ(HexFixed(server_premaster, 128), Lower(kReferencePremaster));

  // ⑧ 整条握手：M1/M2 自洽（RFC 附录 B 的公开向量不含 M1/M2，这里验证算法闭环）。
  std::uint8_t client_key[32] = {};
  std::uint8_t client_m1[32] = {};
  void* keep_alive = nullptr;
  CHECK_EQ(SrpClientFinish(client_state, MakeSpan(server_hello.B, server_hello.B_len),
                           MakeSpan(server_hello.salt, sizeof(server_hello.salt)), client_key,
                           client_m1, &keep_alive),
           Status::Ok);
  CHECK(keep_alive == client_state);

  std::uint8_t server_key[32] = {};
  std::uint8_t server_m2[32] = {};
  bool server_ok = false;
  CHECK_EQ(SrpServerFinish(server_state, MakeSpan(client_hello.A, client_hello.A_len),
                           MakeSpan(client_m1, 20), server_key, server_m2, &server_ok),
           Status::Ok);
  CHECK(server_ok);
  CHECK(std::memcmp(client_key, server_key, sizeof(client_key)) == 0);

  bool client_ok = false;
  CHECK_EQ(SrpClientVerifyServer(client_state, MakeSpan(server_m2, 20), &client_ok), Status::Ok);
  CHECK(client_ok);

  SrpFree(client_state);
  SrpFree(server_state);
}

TEST(srp6a_rfc5054_2048_sha256_handshake) {
  SrpConfig client_config =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  SrpConfig server_config = client_config;
  std::array<std::uint8_t, 32> ephemeral_a{};
  std::array<std::uint8_t, 32> ephemeral_b{};
  std::array<std::uint8_t, 16> salt{};
  for (std::size_t index = 0; index < ephemeral_a.size(); ++index) {
    ephemeral_a[index] = static_cast<std::uint8_t>(0x11 + index);
    ephemeral_b[index] = static_cast<std::uint8_t>(0x81 + index);
  }
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(0xA0 + index);
  }
  SetEphemeral(&client_config, ephemeral_a);
  SetEphemeral(&server_config, ephemeral_b);
  SetSalt(&client_config, salt);
  SetSalt(&server_config, salt);

  HandshakeOutputs outputs;
  CHECK(RunHandshake(client_config, server_config, &outputs));
  CHECK(outputs.server_ok);
  CHECK(outputs.client_m2_ok);
  CHECK(std::memcmp(outputs.client_key.data(), outputs.server_key.data(),
                    outputs.client_key.size()) == 0);
  CHECK(std::memcmp(outputs.client_m1.data(), outputs.server_m2.data(), 32) != 0);
  // 会话密钥不能是全零（Syndrome 检查：现实里几乎不可能，但零输出意味着实现错了）。
  bool key_nonzero = false;
  for (const std::uint8_t value : outputs.client_key) {
    key_nonzero = key_nonzero || value != 0;
  }
  CHECK(key_nonzero);
}

TEST(srp6a_wrong_password_is_rejected) {
  SrpConfig client_config =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  SrpConfig server_config =
      MakeConfig("alice", "wrong-password", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  std::array<std::uint8_t, 32> ephemeral_a{};
  std::array<std::uint8_t, 32> ephemeral_b{};
  std::array<std::uint8_t, 16> salt{};
  for (std::size_t index = 0; index < ephemeral_a.size(); ++index) {
    ephemeral_a[index] = static_cast<std::uint8_t>(0x21 + index);
    ephemeral_b[index] = static_cast<std::uint8_t>(0x91 + index);
  }
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(0xB0 + index);
  }
  SetEphemeral(&client_config, ephemeral_a);
  SetEphemeral(&server_config, ephemeral_b);
  SetSalt(&client_config, salt);
  SetSalt(&server_config, salt);

  HandshakeOutputs outputs;
  CHECK(RunHandshake(client_config, server_config, &outputs));
  CHECK(!outputs.server_ok);
  CHECK(!outputs.client_m2_ok);
  CHECK(std::memcmp(outputs.client_key.data(), outputs.server_key.data(),
                    outputs.client_key.size()) != 0);
  // 认证失败时服务端不得交出会话密钥/证明：两者必须全零（R-13）。
  for (std::uint8_t byte : outputs.server_key) {
    CHECK_EQ(byte, 0);
  }
  for (std::uint8_t byte : outputs.server_m2) {
    CHECK_EQ(byte, 0);
  }
}

TEST(srp6a_tampered_server_B_is_rejected) {
  SrpConfig client_config =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  SrpConfig server_config = client_config;
  std::array<std::uint8_t, 32> ephemeral_a{};
  std::array<std::uint8_t, 32> ephemeral_b{};
  std::array<std::uint8_t, 16> salt{};
  for (std::size_t index = 0; index < ephemeral_a.size(); ++index) {
    ephemeral_a[index] = static_cast<std::uint8_t>(0x31 + index);
    ephemeral_b[index] = static_cast<std::uint8_t>(0x71 + index);
  }
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(0xC0 + index);
  }
  SetEphemeral(&client_config, ephemeral_a);
  SetEphemeral(&server_config, ephemeral_b);
  SetSalt(&client_config, salt);
  SetSalt(&server_config, salt);

  SrpClientHello client_hello{};
  SrpServerHello server_hello{};
  void* client_state = nullptr;
  void* server_state = nullptr;
  CHECK_EQ(SrpClientStart(client_config, &client_hello, &client_state), Status::Ok);
  CHECK_EQ(SrpServerStart(server_config, &server_hello, &server_state), Status::Ok);

  std::array<std::uint8_t, 256> tampered{};
  std::memcpy(tampered.data(), server_hello.B, server_hello.B_len);
  tampered[server_hello.B_len - 1] ^= 0x01;  // 只翻最后 1 个 bit

  std::uint8_t client_key[32] = {};
  std::uint8_t client_m1[32] = {};
  void* keep_alive = nullptr;
  const Status finish_status =
      SrpClientFinish(client_state, MakeSpan(tampered.data(), server_hello.B_len),
                      MakeSpan(server_hello.salt, sizeof(server_hello.salt)), client_key, client_m1,
                      &keep_alive);
  if (IsOk(finish_status)) {
    std::uint8_t server_key[32] = {};
    std::uint8_t server_m2[32] = {};
    bool server_ok = false;
    CHECK_EQ(SrpServerFinish(server_state, MakeSpan(client_hello.A, client_hello.A_len),
                             MakeSpan(client_m1, 32), server_key, server_m2, &server_ok),
             Status::Ok);
    CHECK(!server_ok);  // 篡改 B 后 M1 必须不匹配
  } else {
    CHECK_EQ(finish_status, Status::InvalidArgument);
  }

  SrpFree(client_state);
  SrpFree(server_state);
}

TEST(srp6a_rejects_zero_and_oversized_peers) {
  SrpConfig config = MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  std::array<std::uint8_t, 32> ephemeral_a{};
  std::array<std::uint8_t, 16> salt{};
  for (std::size_t index = 0; index < ephemeral_a.size(); ++index) {
    ephemeral_a[index] = static_cast<std::uint8_t>(0x41 + index);
  }
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(0xD0 + index);
  }
  SetEphemeral(&config, ephemeral_a);
  SetSalt(&config, salt);

  std::array<std::uint8_t, 256> zeros{};
  std::array<std::uint8_t, 257> oversized{};

  // B = 0：客户端必须拒绝。
  {
    SrpClientHello hello{};
    void* state = nullptr;
    CHECK_EQ(SrpClientStart(config, &hello, &state), Status::Ok);
    std::uint8_t key[32] = {};
    std::uint8_t proof[32] = {};
    void* keep_alive = nullptr;
    CHECK_EQ(SrpClientFinish(state, MakeSpan(zeros.data(), zeros.size()),
                             MakeSpan(salt.data(), salt.size()), key, proof, &keep_alive),
             Status::InvalidArgument);
    SrpFree(state);
  }

  // B 长度 257：超限必须拒绝（不是静默截断）。
  {
    SrpClientHello hello{};
    void* state = nullptr;
    CHECK_EQ(SrpClientStart(config, &hello, &state), Status::Ok);
    std::uint8_t key[32] = {};
    std::uint8_t proof[32] = {};
    void* keep_alive = nullptr;
    CHECK_EQ(SrpClientFinish(state, MakeSpan(oversized.data(), oversized.size()),
                             MakeSpan(salt.data(), salt.size()), key, proof, &keep_alive),
             Status::InvalidArgument);
    SrpFree(state);
  }

  // A = 0：服务端必须拒绝。
  {
    SrpServerHello hello{};
    void* state = nullptr;
    CHECK_EQ(SrpServerStart(config, &hello, &state), Status::Ok);
    std::uint8_t key[32] = {};
    std::uint8_t proof[32] = {};
    bool ok = true;
    CHECK_EQ(SrpServerFinish(state, MakeSpan(zeros.data(), zeros.size()),
                             MakeSpan(zeros.data(), 32), key, proof, &ok),
             Status::InvalidArgument);
    CHECK(!ok);
    SrpFree(state);
  }
}

// D-018：SRP 的随机源必须走平台 CSPRNG（crypto::RandomBytes），不得用 mt19937_64。
// 这里从产品路径取证：连续取样不同、非全零；未注入固定值时两次 SrpServerStart 的
// salt/B 都不同（如果某条分支漏改回常量，这条会立刻红）。
TEST(srp6a_random_source_is_csprng) {
  std::array<std::uint8_t, 32> first{};
  std::array<std::uint8_t, 32> second{};
  CHECK_EQ(RandomBytes(first.data(), first.size()), Status::Ok);
  CHECK_EQ(RandomBytes(second.data(), second.size()), Status::Ok);
  CHECK(std::memcmp(first.data(), second.data(), first.size()) != 0);
  CHECK(std::any_of(first.begin(), first.end(), [](std::uint8_t value) { return value != 0; }));

  const SrpConfig config =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  SrpServerHello hello_a{};
  SrpServerHello hello_b{};
  void* state_a = nullptr;
  void* state_b = nullptr;
  CHECK_EQ(SrpServerStart(config, &hello_a, &state_a), Status::Ok);
  CHECK_EQ(SrpServerStart(config, &hello_b, &state_b), Status::Ok);
  CHECK(std::memcmp(hello_a.salt, hello_b.salt, sizeof(hello_a.salt)) != 0);
  CHECK(std::memcmp(hello_a.B, hello_b.B, hello_a.B_len) != 0);
  SrpFree(state_a);
  SrpFree(state_b);
}

TEST(srp6a_fixed_ephemeral_is_reproducible) {
  SrpConfig client_config =
      MakeConfig("alice", "password123", SrpGroup::Rfc5054_2048, SrpHash::Sha256);
  SrpConfig server_config = client_config;
  std::array<std::uint8_t, 32> ephemeral_a{};
  std::array<std::uint8_t, 32> ephemeral_b{};
  std::array<std::uint8_t, 16> salt{};
  for (std::size_t index = 0; index < ephemeral_a.size(); ++index) {
    ephemeral_a[index] = static_cast<std::uint8_t>(0x55 + index);
    ephemeral_b[index] = static_cast<std::uint8_t>(0xAA + index);
  }
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(0xE0 + index);
  }
  SetEphemeral(&client_config, ephemeral_a);
  SetEphemeral(&server_config, ephemeral_b);
  SetSalt(&client_config, salt);
  SetSalt(&server_config, salt);

  HandshakeOutputs first;
  HandshakeOutputs second;
  CHECK(RunHandshake(client_config, server_config, &first));
  CHECK(RunHandshake(client_config, server_config, &second));
  CHECK(first.server_ok && second.server_ok);
  CHECK(std::memcmp(first.client_key.data(), second.client_key.data(), 32) == 0);
  CHECK(std::memcmp(first.client_m1.data(), second.client_m1.data(), 32) == 0);
  CHECK(std::memcmp(first.server_m2.data(), second.server_m2.data(), 32) == 0);
}
