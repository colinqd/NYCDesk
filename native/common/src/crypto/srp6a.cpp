// SRP-6a 状态机实现（RFC 5054）。
//
// 事实来源：tests/hil/srp/rfc5054-reference.txt（组参数与附录 B 向量均从该文件逐字拷贝）。
// K 的定义与 RFC 5054 §2.6 的差异、SHA-1 仅用于 KAT、随机数短板，均写在 srp6a.hpp 头注释。

#include "nycdesk/crypto/srp6a.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "nycdesk/crypto/sha2.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::size_t kMaxUsernameBytes = 255;
constexpr std::size_t kMaxPasswordBytes = 1024;
constexpr std::size_t kMaxSaltBytes = 64;
constexpr std::size_t kEphemeralBytes = 32;

const char* kRfc5054N1024Hex =
    "EEAF0AB9ADB38DD69C33F80AFA8FC5E86072618775FF3C0B9EA2314C"
    "9C256576D674DF7496EA81D3383B4813D692C6E0E0D5D8E250B98BE4"
    "8E495C1D6089DAD15DC7D7B46154D6B6CE8EF4AD69B15D4982559B29"
    "7BCF1885C529F566660E57EC68EDBC3C05726CC02FD4CBF4976EAA9A"
    "FD5138FE8376435B9FC61D2FC0EB06E3";

const char* kRfc5054N2048Hex =
    "AC6BDB41324A9A9BF166DE5E1389582FAF72B6651987EE07FC319294"
    "3DB56050A37329CBB4A099ED8193E0757767A13DD52312AB4B03310D"
    "CD7F48A9DA04FD50E8083969EDB767B0CF6095179A163AB3661A05FB"
    "D5FAAAE82918A9962F0B93B855F97993EC975EEAA80D740ADBF4FF74"
    "7359D041D5C33EA71D281E446B14773BCA97B43A23FB801676BD207A"
    "436C6481F1D2B9078717461A5B9D32E688F87748544523B524B0D57D"
    "5EA77A2775D2ECFA032CFBDBF52FB3786160279004E57AE6AF874E73"
    "03CE53299CCC041C7BC308D82A5698F3A8D0C38271AE35F8E9DBFBB6"
    "94B5C803D89F7AE435DE236D525F54759B65E372FCD68EF20FA7111F"
    "9E4AFF73";

struct GroupParams {
  BigUint modulus;
  BigUint generator;
  std::size_t modulus_bytes{0};
};

struct HashOutput {
  std::array<std::uint8_t, 32> bytes{};
  std::size_t len{0};
};

std::size_t HashLength(SrpHash hash) { return hash == SrpHash::Sha1 ? 20 : 32; }

void SecureZero(void* data, std::size_t size) {
  volatile std::uint8_t* cursor = static_cast<volatile std::uint8_t*>(data);
  for (std::size_t index = 0; index < size; ++index) {
    cursor[index] = 0;
  }
}

Status LoadGroup(SrpGroup group, GroupParams* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  const char* hex = group == SrpGroup::Rfc5054_1024 ? kRfc5054N1024Hex : kRfc5054N2048Hex;
  Status status = BigUint::FromHex(hex, &out->modulus);
  if (!IsOk(status)) {
    return status;
  }
  status = BigUint::FromHex("02", &out->generator);
  if (!IsOk(status)) {
    return status;
  }
  out->modulus_bytes = group == SrpGroup::Rfc5054_1024 ? 128 : 256;
  return Status::Ok;
}

Status ValidateConfig(const SrpConfig& config) {
  if (config.username.empty() || config.username.size() > kMaxUsernameBytes) {
    return Status::InvalidArgument;
  }
  // I 与 P 用 ':' 连接后哈希，用户名里出现 ':' 会产生二义性（"a:b" + "c" 与 "a" + "b:c"）。
  if (config.username.find(':') != std::string_view::npos) {
    return Status::InvalidArgument;
  }
  if (config.password.empty() || config.password.size() > kMaxPasswordBytes) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

Status ValidateSalt(ByteSpan salt) {
  if (salt.size == 0 || salt.size > kMaxSaltBytes || salt.data == nullptr) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

HashOutput HashBytes(SrpHash hash, ByteSpan input) {
  HashOutput out;
  if (hash == SrpHash::Sha1) {
    const Sha1Digest digest = Sha1(input);
    std::copy(digest.begin(), digest.end(), out.bytes.begin());
    out.len = digest.size();
  } else {
    const Sha256Digest digest = Sha256(input);
    std::copy(digest.begin(), digest.end(), out.bytes.begin());
    out.len = digest.size();
  }
  return out;
}

std::vector<std::uint8_t> PadTo(const BigUint& value, std::size_t length) {
  const std::array<std::uint8_t, kBigUintBytes> full = value.ToBytes();
  return std::vector<std::uint8_t>(
      full.begin() + static_cast<std::ptrdiff_t>(kBigUintBytes - length), full.end());
}

void AppendHash(std::vector<std::uint8_t>* target, const HashOutput& hash) {
  target->insert(target->end(), hash.bytes.begin(),
                 hash.bytes.begin() + static_cast<std::ptrdiff_t>(hash.len));
}

void AppendSpan(std::vector<std::uint8_t>* target, ByteSpan span) {
  if (span.size != 0) {
    target->insert(target->end(), span.data, span.data + span.size);
  }
}

void AppendVector(std::vector<std::uint8_t>* target, const std::vector<std::uint8_t>& bytes) {
  AppendSpan(target, MakeSpan(bytes.data(), bytes.size()));
}

HashOutput ComputeNameGeneratorXor(const GroupParams& params, SrpHash hash) {
  const std::vector<std::uint8_t> n_bytes = PadTo(params.modulus, params.modulus_bytes);
  const std::vector<std::uint8_t> g_bytes = PadTo(params.generator, params.modulus_bytes);
  const HashOutput hashed_n = HashBytes(hash, MakeSpan(n_bytes.data(), n_bytes.size()));
  const HashOutput hashed_g = HashBytes(hash, MakeSpan(g_bytes.data(), g_bytes.size()));
  HashOutput out;
  out.len = hashed_n.len;
  for (std::size_t index = 0; index < out.len; ++index) {
    out.bytes[index] = static_cast<std::uint8_t>(hashed_n.bytes[index] ^ hashed_g.bytes[index]);
  }
  return out;
}

HashOutput ComputeUserHash(SrpHash hash, std::string_view username) {
  return HashBytes(hash, MakeSpan(reinterpret_cast<const std::uint8_t*>(username.data()),
                                  username.size()));
}

// 对端传来的 A/B：长度 1..256、数值 < N 且 != 0。B % N == 0（含 B=0、B=N）一律拒绝。
Status ParsePeerValue(ByteSpan bytes, const GroupParams& params, BigUint* out) {
  if (bytes.size == 0 || bytes.size > kBigUintBytes || bytes.data == nullptr) {
    return Status::InvalidArgument;
  }
  Status status = BigUint::FromBytes(bytes, out);
  if (!IsOk(status)) {
    return status;
  }
  if (out->IsZero() || out->Compare(params.modulus) >= 0) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

std::uint64_t SeedFromRandomDevice() {
  std::random_device device;
  return (static_cast<std::uint64_t>(device()) << 32) ^ static_cast<std::uint64_t>(device());
}

// ⚠ 非 CSPRNG：仅保证测试可运行。生产必须换成平台 CSPRNG（见头注释与报告）。
void FillRandomBytes(std::uint8_t* out, std::size_t size) {
  static thread_local std::mt19937_64 engine(SeedFromRandomDevice());
  for (std::size_t offset = 0; offset < size; offset += 8) {
    const std::uint64_t word = engine();
    const std::size_t take = std::min<std::size_t>(8, size - offset);
    std::memcpy(out + offset, &word, take);
  }
}

Status FillEphemeral(const SrpConfig& config, BigUint* out) {
  std::array<std::uint8_t, kEphemeralBytes> raw{};
  if (config.use_fixed_ephemeral) {
    raw = config.ephemeral_secret;
  } else {
    do {
      FillRandomBytes(raw.data(), raw.size());
    } while (std::all_of(raw.begin(), raw.end(), [](std::uint8_t value) { return value == 0; }));
  }
  const Status status = BigUint::FromBytes(MakeSpan(raw.data(), raw.size()), out);
  SecureZero(raw.data(), raw.size());
  return status;
}

void FillSalt(const SrpConfig& config, std::array<std::uint8_t, 16>* out) {
  if (config.use_fixed_salt) {
    *out = config.fixed_salt;
  } else {
    FillRandomBytes(out->data(), out->size());
  }
}

void StoreHash(const HashOutput& hash, std::uint8_t out[32]) {
  std::memset(out, 0, 32);
  std::memcpy(out, hash.bytes.data(), hash.len);
}

// ---------------------------------------------------------------------------
// 状态对象
// ---------------------------------------------------------------------------

struct SrpStateBase {
  enum class Kind : std::uint8_t { Client, Server };
  explicit SrpStateBase(Kind state_kind) : kind(state_kind) {}
  virtual ~SrpStateBase() = default;
  virtual void Wipe() = 0;

  Kind kind;
};

struct ClientState final : SrpStateBase {
  ClientState() : SrpStateBase(Kind::Client) {}

  void Wipe() override {
    if (!username.empty()) {
      SecureZero(username.data(), username.size());
    }
    if (!password.empty()) {
      SecureZero(password.data(), password.size());
    }
    SecureZero(&a, sizeof(a));
    SecureZero(&A, sizeof(A));
    SecureZero(&k, sizeof(k));
    SecureZero(&name_generator_xor, sizeof(name_generator_xor));
    SecureZero(m1.bytes.data(), m1.bytes.size());
    SecureZero(expected_m2.bytes.data(), expected_m2.bytes.size());
  }

  std::string username;
  std::string password;
  SrpGroup group{SrpGroup::Rfc5054_2048};
  SrpHash hash{SrpHash::Sha256};
  GroupParams params;
  BigUint k;
  BigUint a;
  BigUint A;
  HashOutput name_generator_xor;
  bool finished{false};
  HashOutput m1;
  HashOutput expected_m2;
};

struct ServerState final : SrpStateBase {
  ServerState() : SrpStateBase(Kind::Server) {}

  void Wipe() override {
    if (!username.empty()) {
      SecureZero(username.data(), username.size());
    }
    if (!password.empty()) {
      SecureZero(password.data(), password.size());
    }
    SecureZero(&b, sizeof(b));
    SecureZero(&B, sizeof(B));
    SecureZero(&v, sizeof(v));
    SecureZero(&k, sizeof(k));
    SecureZero(name_generator_xor.bytes.data(), name_generator_xor.bytes.size());
  }

  std::string username;
  std::string password;
  SrpGroup group{SrpGroup::Rfc5054_2048};
  SrpHash hash{SrpHash::Sha256};
  GroupParams params;
  BigUint k;
  BigUint v;
  BigUint b;
  BigUint B;
  std::array<std::uint8_t, 16> salt{};
  HashOutput name_generator_xor;
  bool finished{false};
};

SrpConfig ConfigOf(const ClientState& state) {
  SrpConfig config;
  config.username = state.username;
  config.password = state.password;
  config.group = state.group;
  config.hash = state.hash;
  return config;
}

SrpConfig ConfigOf(const ServerState& state) {
  SrpConfig config;
  config.username = state.username;
  config.password = state.password;
  config.group = state.group;
  config.hash = state.hash;
  return config;
}

HashOutput ComputeProofM1(const HashOutput& name_generator_xor, SrpHash hash,
                          std::string_view username, ByteSpan salt,
                          const std::vector<std::uint8_t>& padded_a,
                          const std::vector<std::uint8_t>& padded_b, const HashOutput& key) {
  std::vector<std::uint8_t> material;
  AppendHash(&material, name_generator_xor);
  AppendHash(&material, ComputeUserHash(hash, username));
  AppendSpan(&material, salt);
  AppendVector(&material, padded_a);
  AppendVector(&material, padded_b);
  AppendHash(&material, key);
  return HashBytes(hash, MakeSpan(material.data(), material.size()));
}

HashOutput ComputeProofM2(SrpHash hash, const std::vector<std::uint8_t>& padded_a,
                          const HashOutput& m1, const HashOutput& key) {
  std::vector<std::uint8_t> material;
  AppendVector(&material, padded_a);
  AppendHash(&material, m1);
  AppendHash(&material, key);
  return HashBytes(hash, MakeSpan(material.data(), material.size()));
}

}  // namespace

// ---------------------------------------------------------------------------
// KAT 用内部量
// ---------------------------------------------------------------------------

namespace srp_detail {

Status ComputeK(const SrpConfig& config, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  const Status status = ValidateConfig(config);
  if (!IsOk(status)) {
    return status;
  }
  GroupParams params;
  Status result = LoadGroup(config.group, &params);
  if (!IsOk(result)) {
    return result;
  }
  std::vector<std::uint8_t> buffer = PadTo(params.modulus, params.modulus_bytes);
  const std::vector<std::uint8_t> generator = PadTo(params.generator, params.modulus_bytes);
  AppendSpan(&buffer, MakeSpan(generator.data(), generator.size()));
  const HashOutput digest = HashBytes(config.hash, MakeSpan(buffer.data(), buffer.size()));
  return BigUint::FromBytes(MakeSpan(digest.bytes.data(), digest.len), out);
}

Status ComputeX(const SrpConfig& config, ByteSpan salt, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  Status status = ValidateConfig(config);
  if (!IsOk(status)) {
    return status;
  }
  status = ValidateSalt(salt);
  if (!IsOk(status)) {
    return status;
  }
  std::vector<std::uint8_t> inner;
  AppendSpan(&inner, MakeSpan(reinterpret_cast<const std::uint8_t*>(config.username.data()),
                              config.username.size()));
  inner.push_back(static_cast<std::uint8_t>(':'));
  AppendSpan(&inner, MakeSpan(reinterpret_cast<const std::uint8_t*>(config.password.data()),
                              config.password.size()));
  const HashOutput inner_hash = HashBytes(config.hash, MakeSpan(inner.data(), inner.size()));

  std::vector<std::uint8_t> outer;
  AppendSpan(&outer, salt);
  AppendHash(&outer, inner_hash);
  const HashOutput digest = HashBytes(config.hash, MakeSpan(outer.data(), outer.size()));
  return BigUint::FromBytes(MakeSpan(digest.bytes.data(), digest.len), out);
}

Status ComputeV(const SrpConfig& config, ByteSpan salt, BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  GroupParams params;
  Status status = LoadGroup(config.group, &params);
  if (!IsOk(status)) {
    return status;
  }
  BigUint exponent;
  status = ComputeX(config, salt, &exponent);
  if (!IsOk(status)) {
    return status;
  }
  return BigUint::PowMod(params.generator, exponent, params.modulus, out);
}

Status ComputeU(const SrpConfig& config, const BigUint& a_value, const BigUint& b_value,
                BigUint* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  const Status status = ValidateConfig(config);
  if (!IsOk(status)) {
    return status;
  }
  GroupParams params;
  Status result = LoadGroup(config.group, &params);
  if (!IsOk(result)) {
    return result;
  }
  if (a_value.IsZero() || b_value.IsZero() || a_value.Compare(params.modulus) >= 0 ||
      b_value.Compare(params.modulus) >= 0) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> buffer = PadTo(a_value, params.modulus_bytes);
  const std::vector<std::uint8_t> padded_b = PadTo(b_value, params.modulus_bytes);
  AppendSpan(&buffer, MakeSpan(padded_b.data(), padded_b.size()));
  const HashOutput digest = HashBytes(config.hash, MakeSpan(buffer.data(), buffer.size()));
  BigUint value;
  const Status parse_status =
      BigUint::FromBytes(MakeSpan(digest.bytes.data(), digest.len), &value);
  if (!IsOk(parse_status)) {
    return parse_status;
  }
  if (value.IsZero()) {
    return Status::InvalidArgument;  // RFC 5054：u = 0 必须中止
  }
  *out = value;
  return Status::Ok;
}

Status ComputeClientPremaster(const SrpConfig& config, ByteSpan salt, ByteSpan ephemeral_a,
                              const BigUint& server_B, BigUint* out) {
  if (out == nullptr || ephemeral_a.size != kEphemeralBytes || ephemeral_a.data == nullptr) {
    return Status::InvalidArgument;
  }
  GroupParams params;
  Status status = LoadGroup(config.group, &params);
  if (!IsOk(status)) {
    return status;
  }
  if (server_B.IsZero() || server_B.Compare(params.modulus) >= 0) {
    return Status::InvalidArgument;
  }
  BigUint a_value;
  status = BigUint::FromBytes(ephemeral_a, &a_value);
  if (!IsOk(status)) {
    return status;
  }
  if (a_value.IsZero()) {
    return Status::InvalidArgument;
  }
  BigUint client_A;
  status = BigUint::PowMod(params.generator, a_value, params.modulus, &client_A);
  if (!IsOk(status)) {
    return status;
  }
  BigUint k;
  status = ComputeK(config, &k);
  if (!IsOk(status)) {
    return status;
  }
  BigUint x;
  status = ComputeX(config, salt, &x);
  if (!IsOk(status)) {
    return status;
  }
  BigUint u;
  status = ComputeU(config, client_A, server_B, &u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint gx;
  status = BigUint::PowMod(params.generator, x, params.modulus, &gx);
  if (!IsOk(status)) {
    return status;
  }
  BigUint k_gx;
  status = BigUint::MulMod(k, gx, params.modulus, &k_gx);
  if (!IsOk(status)) {
    return status;
  }
  BigUint base;
  status = BigUint::SubMod(server_B, k_gx, params.modulus, &base);
  if (!IsOk(status)) {
    return status;
  }
  if (base.IsZero()) {
    return Status::InvalidArgument;
  }
  BigUint ux;
  status = BigUint::Mul(u, x, &ux);
  if (!IsOk(status)) {
    return status;
  }
  BigUint exponent;
  status = BigUint::Add(ux, a_value, &exponent);
  if (!IsOk(status)) {
    return status;
  }
  return BigUint::PowMod(base, exponent, params.modulus, out);
}

Status ComputeServerPremaster(const SrpConfig& config, ByteSpan salt, ByteSpan ephemeral_b,
                              const BigUint& client_A, BigUint* out) {
  if (out == nullptr || ephemeral_b.size != kEphemeralBytes || ephemeral_b.data == nullptr) {
    return Status::InvalidArgument;
  }
  GroupParams params;
  Status status = LoadGroup(config.group, &params);
  if (!IsOk(status)) {
    return status;
  }
  if (client_A.IsZero() || client_A.Compare(params.modulus) >= 0) {
    return Status::InvalidArgument;
  }
  BigUint b_value;
  status = BigUint::FromBytes(ephemeral_b, &b_value);
  if (!IsOk(status)) {
    return status;
  }
  if (b_value.IsZero()) {
    return Status::InvalidArgument;
  }
  BigUint k;
  status = ComputeK(config, &k);
  if (!IsOk(status)) {
    return status;
  }
  BigUint v;
  status = ComputeV(config, salt, &v);
  if (!IsOk(status)) {
    return status;
  }
  BigUint gb;
  status = BigUint::PowMod(params.generator, b_value, params.modulus, &gb);
  if (!IsOk(status)) {
    return status;
  }
  BigUint k_v;
  status = BigUint::MulMod(k, v, params.modulus, &k_v);
  if (!IsOk(status)) {
    return status;
  }
  BigUint B;
  status = BigUint::AddMod(k_v, gb, params.modulus, &B);
  if (!IsOk(status)) {
    return status;
  }
  BigUint u;
  status = ComputeU(config, client_A, B, &u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint v_pow_u;
  status = BigUint::PowMod(v, u, params.modulus, &v_pow_u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint base;
  status = BigUint::MulMod(client_A, v_pow_u, params.modulus, &base);
  if (!IsOk(status)) {
    return status;
  }
  if (base.IsZero()) {
    return Status::InvalidArgument;
  }
  return BigUint::PowMod(base, b_value, params.modulus, out);
}

}  // namespace srp_detail

// ---------------------------------------------------------------------------
// 状态机
// ---------------------------------------------------------------------------

Status SrpClientStart(const SrpConfig& config, SrpClientHello* out, void** state) {
  if (out == nullptr || state == nullptr) {
    return Status::InvalidArgument;
  }
  *state = nullptr;
  Status status = ValidateConfig(config);
  if (!IsOk(status)) {
    return status;
  }
  std::unique_ptr<ClientState> client(new ClientState());
  client->username.assign(config.username.data(), config.username.size());
  client->password.assign(config.password.data(), config.password.size());
  client->group = config.group;
  client->hash = config.hash;
  status = LoadGroup(config.group, &client->params);
  if (!IsOk(status)) {
    return status;
  }
  status = srp_detail::ComputeK(config, &client->k);
  if (!IsOk(status)) {
    return status;
  }
  status = FillEphemeral(config, &client->a);
  if (!IsOk(status)) {
    return status;
  }
  if (client->a.IsZero()) {
    return Status::InvalidArgument;
  }
  status = BigUint::PowMod(client->params.generator, client->a, client->params.modulus,
                           &client->A);
  if (!IsOk(status)) {
    return status;
  }
  if (client->A.IsZero()) {
    return Status::Internal;
  }
  client->name_generator_xor = ComputeNameGeneratorXor(client->params, client->hash);

  const std::vector<std::uint8_t> a_bytes = PadTo(client->A, client->params.modulus_bytes);
  std::memset(out, 0, sizeof(*out));
  std::memcpy(out->A, a_bytes.data(), a_bytes.size());
  out->A_len = static_cast<std::uint16_t>(client->params.modulus_bytes);

  *state = client.release();
  return Status::Ok;
}

Status SrpClientFinish(void* state, ByteSpan server_B, ByteSpan salt,
                       std::uint8_t session_key[32], std::uint8_t proof_m1[32],
                       void** keep_alive) {
  if (state == nullptr || keep_alive == nullptr || session_key == nullptr ||
      proof_m1 == nullptr) {
    return Status::InvalidArgument;
  }
  *keep_alive = nullptr;
  auto* client = static_cast<ClientState*>(state);
  if (client->kind != SrpStateBase::Kind::Client || client->finished) {
    return Status::InvalidArgument;
  }
  Status status = ValidateSalt(salt);
  if (!IsOk(status)) {
    return status;
  }
  BigUint B;
  status = ParsePeerValue(server_B, client->params, &B);
  if (!IsOk(status)) {
    return status;
  }

  const SrpConfig config = ConfigOf(*client);
  BigUint x;
  status = srp_detail::ComputeX(config, salt, &x);
  if (!IsOk(status)) {
    return status;
  }
  BigUint u;
  status = srp_detail::ComputeU(config, client->A, B, &u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint gx;
  status = BigUint::PowMod(client->params.generator, x, client->params.modulus, &gx);
  if (!IsOk(status)) {
    return status;
  }
  BigUint k_gx;
  status = BigUint::MulMod(client->k, gx, client->params.modulus, &k_gx);
  if (!IsOk(status)) {
    return status;
  }
  BigUint base;
  status = BigUint::SubMod(B, k_gx, client->params.modulus, &base);
  if (!IsOk(status)) {
    return status;
  }
  if (base.IsZero()) {
    return Status::InvalidArgument;  // RFC 5054：B - k*g^x == 0 时中止
  }
  BigUint ux;
  status = BigUint::Mul(u, x, &ux);
  if (!IsOk(status)) {
    return status;
  }
  BigUint exponent;
  status = BigUint::Add(ux, client->a, &exponent);
  if (!IsOk(status)) {
    return status;
  }
  BigUint premaster;
  status = BigUint::PowMod(base, exponent, client->params.modulus, &premaster);
  if (!IsOk(status)) {
    return status;
  }

  const std::vector<std::uint8_t> padded_s = PadTo(premaster, client->params.modulus_bytes);
  const HashOutput key = HashBytes(client->hash, MakeSpan(padded_s.data(), padded_s.size()));

  const std::vector<std::uint8_t> padded_a = PadTo(client->A, client->params.modulus_bytes);
  const std::vector<std::uint8_t> padded_b = PadTo(B, client->params.modulus_bytes);
  const HashOutput m1 = ComputeProofM1(client->name_generator_xor, client->hash,
                                       client->username, salt, padded_a, padded_b, key);
  const HashOutput m2 = ComputeProofM2(client->hash, padded_a, m1, key);

  StoreHash(key, session_key);
  StoreHash(m1, proof_m1);
  client->m1 = m1;
  client->expected_m2 = m2;
  client->finished = true;
  *keep_alive = client;
  return Status::Ok;
}

Status SrpServerStart(const SrpConfig& config, SrpServerHello* out, void** state) {
  if (out == nullptr || state == nullptr) {
    return Status::InvalidArgument;
  }
  *state = nullptr;
  Status status = ValidateConfig(config);
  if (!IsOk(status)) {
    return status;
  }
  std::unique_ptr<ServerState> server(new ServerState());
  server->username.assign(config.username.data(), config.username.size());
  server->password.assign(config.password.data(), config.password.size());
  server->group = config.group;
  server->hash = config.hash;
  status = LoadGroup(config.group, &server->params);
  if (!IsOk(status)) {
    return status;
  }
  status = srp_detail::ComputeK(config, &server->k);
  if (!IsOk(status)) {
    return status;
  }
  FillSalt(config, &server->salt);

  const SrpConfig view = ConfigOf(*server);
  status = srp_detail::ComputeV(view, MakeSpan(server->salt.data(), server->salt.size()),
                                 &server->v);
  if (!IsOk(status)) {
    return status;
  }
  if (server->v.IsZero()) {
    return Status::Internal;
  }
  status = FillEphemeral(config, &server->b);
  if (!IsOk(status)) {
    return status;
  }
  if (server->b.IsZero()) {
    return Status::InvalidArgument;
  }
  BigUint gb;
  status = BigUint::PowMod(server->params.generator, server->b, server->params.modulus, &gb);
  if (!IsOk(status)) {
    return status;
  }
  BigUint k_v;
  status = BigUint::MulMod(server->k, server->v, server->params.modulus, &k_v);
  if (!IsOk(status)) {
    return status;
  }
  status = BigUint::AddMod(k_v, gb, server->params.modulus, &server->B);
  if (!IsOk(status)) {
    return status;
  }
  if (server->B.IsZero()) {
    return Status::Internal;  // RFC 5054：B % N == 0 时中止
  }
  server->name_generator_xor = ComputeNameGeneratorXor(server->params, server->hash);

  const std::vector<std::uint8_t> b_bytes = PadTo(server->B, server->params.modulus_bytes);
  std::memset(out, 0, sizeof(*out));
  std::memcpy(out->B, b_bytes.data(), b_bytes.size());
  out->B_len = static_cast<std::uint16_t>(server->params.modulus_bytes);
  std::memcpy(out->salt, server->salt.data(), server->salt.size());

  *state = server.release();
  return Status::Ok;
}

Status SrpServerFinish(void* state, ByteSpan client_A, ByteSpan client_m1,
                       std::uint8_t session_key[32], std::uint8_t proof_m2[32], bool* ok) {
  if (state == nullptr || session_key == nullptr || proof_m2 == nullptr || ok == nullptr) {
    return Status::InvalidArgument;
  }
  *ok = false;
  auto* server = static_cast<ServerState*>(state);
  if (server->kind != SrpStateBase::Kind::Server || server->finished) {
    return Status::InvalidArgument;
  }
  if (client_m1.size != HashLength(server->hash) || client_m1.data == nullptr) {
    return Status::InvalidArgument;
  }
  BigUint A;
  Status status = ParsePeerValue(client_A, server->params, &A);
  if (!IsOk(status)) {
    return status;
  }

  const SrpConfig view = ConfigOf(*server);
  BigUint u;
  status = srp_detail::ComputeU(view, A, server->B, &u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint v_pow_u;
  status = BigUint::PowMod(server->v, u, server->params.modulus, &v_pow_u);
  if (!IsOk(status)) {
    return status;
  }
  BigUint base;
  status = BigUint::MulMod(A, v_pow_u, server->params.modulus, &base);
  if (!IsOk(status)) {
    return status;
  }
  if (base.IsZero()) {
    return Status::InvalidArgument;
  }
  BigUint premaster;
  status = BigUint::PowMod(base, server->b, server->params.modulus, &premaster);
  if (!IsOk(status)) {
    return status;
  }

  const std::vector<std::uint8_t> padded_s = PadTo(premaster, server->params.modulus_bytes);
  const HashOutput key = HashBytes(server->hash, MakeSpan(padded_s.data(), padded_s.size()));
  const std::vector<std::uint8_t> padded_a = PadTo(A, server->params.modulus_bytes);
  const std::vector<std::uint8_t> padded_b = PadTo(server->B, server->params.modulus_bytes);

  const HashOutput m1 = ComputeProofM1(server->name_generator_xor, server->hash, server->username,
                                       MakeSpan(server->salt.data(), server->salt.size()),
                                       padded_a, padded_b, key);
  const bool matched = ConstantTimeEqual(client_m1, MakeSpan(m1.bytes.data(), m1.len));
  const HashOutput m2 = ComputeProofM2(server->hash, padded_a, m1, key);

  StoreHash(key, session_key);
  StoreHash(m2, proof_m2);
  server->finished = true;
  *ok = matched;
  return Status::Ok;
}

Status SrpClientVerifyServer(void* state, ByteSpan m2, bool* ok) {
  if (state == nullptr || ok == nullptr) {
    return Status::InvalidArgument;
  }
  *ok = false;
  auto* client = static_cast<ClientState*>(state);
  if (client->kind != SrpStateBase::Kind::Client || !client->finished ||
      m2.size != client->expected_m2.len || m2.data == nullptr) {
    return Status::InvalidArgument;
  }
  *ok = ConstantTimeEqual(m2, MakeSpan(client->expected_m2.bytes.data(),
                                       client->expected_m2.len));
  return Status::Ok;
}

void SrpFree(void* state) {
  if (state == nullptr) {
    return;
  }
  auto* base = static_cast<SrpStateBase*>(state);
  if (base->kind == SrpStateBase::Kind::Client) {
    auto* client = static_cast<ClientState*>(state);
    client->Wipe();
    delete client;
  } else {
    auto* server = static_cast<ServerState*>(state);
    server->Wipe();
    delete server;
  }
}

}  // namespace crypto
}  // namespace nycdesk
