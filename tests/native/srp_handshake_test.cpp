// E2：会话层 SRP 握手状态机测试。
//
// 覆盖点：正确配对码双向通过、错配对码宿主拒绝、同 nonce 重放被拒、
// M1/M2 被篡改必须失败。传输编排（Channel 时序）由 tools/test/smoke-e2e-srp.ps1 覆盖。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/srp_handshake.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::protocol::AuthChallenge;
using nycdesk::protocol::AuthResponse;
using nycdesk::protocol::Hello;
using nycdesk::protocol::Start;
using nycdesk::session::SrpClientHandshake;
using nycdesk::session::SrpHostHandshake;

// 跑一遍完整四拍，返回两端各自的认证结论。
struct ScriptResult {
  Status host_hello_status{Status::Internal};
  Status host_finish_status{Status::Internal};
  Status client_finish_status{Status::Internal};
  Status client_verify_status{Status::Internal};
  bool host_ok{false};
  bool client_ok{false};
  bool replayed{false};
  AuthResponse response{};
  Start start{};
};

ScriptResult RunScript(const std::string& host_code, const std::string& client_code) {
  ScriptResult result;
  SrpHostHandshake host;
  SrpClientHandshake client(client_code);

  result.host_hello_status = host.Begin(host_code);
  Hello hello{};
  if (!IsOk(result.host_hello_status) || !IsOk(client.Begin(&hello))) {
    return result;
  }

  AuthChallenge challenge{};
  result.host_hello_status = host.OnClientHello(hello, &challenge, &result.replayed);
  if (!IsOk(result.host_hello_status)) {
    return result;
  }
  result.client_finish_status = client.OnAuthChallenge(challenge, &result.response);
  if (!IsOk(result.client_finish_status)) {
    return result;
  }
  result.host_finish_status = host.OnAuthResponse(result.response, &result.start, &result.host_ok);
  if (!IsOk(result.host_finish_status) || !result.host_ok) {
    return result;
  }
  result.client_verify_status = client.OnStart(result.start, &result.client_ok);
  return result;
}

}  // namespace

TEST(srp_handshake_roundtrip_succeeds) {
  const ScriptResult result = RunScript("123456", "123456");
  CHECK(IsOk(result.host_hello_status));
  CHECK(IsOk(result.client_finish_status));
  CHECK(IsOk(result.host_finish_status));
  CHECK(IsOk(result.client_verify_status));
  CHECK(result.host_ok);
  CHECK(result.client_ok);
  CHECK(result.response.proof.size() == 32);
  CHECK(result.start.proof_m2.size() == 32);
  CHECK(result.response.srp_nonce.size() == 8);
}

TEST(srp_handshake_wrong_code_is_rejected) {
  const ScriptResult result = RunScript("123456", "654321");
  CHECK(IsOk(result.host_finish_status));
  CHECK(!result.host_ok);
  CHECK(result.start.proof_m2.empty());
}

TEST(srp_handshake_replay_same_nonce_rejected) {
  SrpHostHandshake host;
  CHECK(IsOk(host.Begin("123456")));
  SrpClientHandshake client("123456");
  Hello hello{};
  CHECK(IsOk(client.Begin(&hello)));
  CHECK(hello.srp_nonce.size() == 8);

  AuthChallenge first{};
  bool replayed = false;
  CHECK(IsOk(host.OnClientHello(hello, &first, &replayed)));
  CHECK(!replayed);

  // 原样重放同一条 hello：nonce 已被窗口记录，必须在 SRP 运算前拒绝。
  AuthChallenge second{};
  CHECK(!IsOk(host.OnClientHello(hello, &second, &replayed)));
  CHECK(replayed);
}

TEST(srp_handshake_tampered_m1_is_rejected) {
  SrpHostHandshake host;
  SrpClientHandshake client("123456");
  CHECK(IsOk(host.Begin("123456")));
  Hello hello{};
  CHECK(IsOk(client.Begin(&hello)));
  AuthChallenge challenge{};
  bool replayed = false;
  CHECK(IsOk(host.OnClientHello(hello, &challenge, &replayed)));
  AuthResponse response{};
  CHECK(IsOk(client.OnAuthChallenge(challenge, &response)));
  response.proof[0] = static_cast<std::uint8_t>(response.proof[0] ^ 0xFFu);

  Start start{};
  bool auth_ok = true;
  CHECK(IsOk(host.OnAuthResponse(response, &start, &auth_ok)));
  CHECK(!auth_ok);
}

TEST(srp_handshake_nonce_mismatch_is_protocol_error) {
  SrpHostHandshake host;
  SrpClientHandshake client("123456");
  CHECK(IsOk(host.Begin("123456")));
  Hello hello{};
  CHECK(IsOk(client.Begin(&hello)));
  AuthChallenge challenge{};
  bool replayed = false;
  CHECK(IsOk(host.OnClientHello(hello, &challenge, &replayed)));
  AuthResponse response{};
  CHECK(IsOk(client.OnAuthChallenge(challenge, &response)));
  response.srp_nonce.assign(8, 0);
  response.srp_nonce[7] = 0x7F;

  Start start{};
  bool auth_ok = true;
  CHECK(!IsOk(host.OnAuthResponse(response, &start, &auth_ok)));
}

TEST(srp_handshake_client_rejects_tampered_m2) {
  SrpHostHandshake host;
  SrpClientHandshake client("123456");
  CHECK(IsOk(host.Begin("123456")));
  Hello hello{};
  CHECK(IsOk(client.Begin(&hello)));
  AuthChallenge challenge{};
  bool replayed = false;
  CHECK(IsOk(host.OnClientHello(hello, &challenge, &replayed)));
  AuthResponse response{};
  CHECK(IsOk(client.OnAuthChallenge(challenge, &response)));
  Start start{};
  bool host_ok = false;
  CHECK(IsOk(host.OnAuthResponse(response, &start, &host_ok)));
  CHECK(host_ok);
  start.proof_m2[0] = static_cast<std::uint8_t>(start.proof_m2[0] ^ 0xFFu);
  bool client_ok = true;
  CHECK(IsOk(client.OnStart(start, &client_ok)));
  CHECK(!client_ok);
}
