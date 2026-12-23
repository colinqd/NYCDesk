// 「经信令连被控端」的失败口径（NYCD-178）：阶段 + Status + 服务端码 → 一句能照做的话。
//
// 钉住的是**用户看到什么**，不是内部枚举：
//   1. 五种失败态各自落到不同的分类（服务器不可达 / pin 不符 / 码不对 / 未注册 / 超时），
//      这是界面文案与 CLI 日志能分开的前提；
//   2. 身份类失败（pin 不符、链不完整）**绝不**被归成网络故障 —— 归错会让人去重连一个
//      永远不会成功的连接（CREW 2026-11-26 的 NYCD-34 教训）；
//   3. 服务端明确给过码时以它为准（PAIR_CODE_INVALID / RATE_LIMITED / RELAY_REQUIRED）；
//   4. 参数校验：pin 必须是 64 位 hex，地址里不许带端口 —— 这两条在拨号之前就要拒，
//      否则用户看到的是"证书不匹配"或"名字解析失败"，指向的地方都不对。
//
// 反证方式：把每条断言对应的分类改错（例如把 PinMismatch 归成 kServerUnreachable），
// 本文件必须变红；文案断言取的是"必须出现的词"，改文案时也会红。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/signaling/bootstrap_outcome.hpp"

namespace {

using nycdesk::Status;
using nycdesk::signaling::AdvisoryConnectMayContinue;
using nycdesk::signaling::BootstrapStage;
using nycdesk::signaling::ClassifySignalingFailure;
using nycdesk::signaling::SignalingFailure;
using nycdesk::signaling::SignalingFailureText;
using nycdesk::signaling::ValidateSignalingArguments;

const char* kPin = "b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f";

// 文案里必须出现的词：分类对了但话说错了，用户照样不知道下一步做什么。
void CheckTextMentions(SignalingFailure failure, const char* needle) {
  const std::string text = SignalingFailureText(failure);
  CHECK(text.find(needle) != std::string::npos);
}

TEST(signaling_bootstrap_dial_pin_mismatch_is_identity_not_network) {
  const SignalingFailure failure =
      ClassifySignalingFailure(BootstrapStage::kDial, Status::PinMismatch, {});
  CHECK(failure == SignalingFailure::kServerPinMismatch);
  // 必须点名 pin 与"不会退回不校验"：这两件事决定用户是去改配置还是去查网络。
  CheckTextMentions(failure, "pin");
  CheckTextMentions(failure, "不会退回不校验");
}

TEST(signaling_bootstrap_dial_chain_incomplete_is_not_pin_mismatch) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kDial, Status::ChainIncomplete, {}) ==
        SignalingFailure::kServerChainIncomplete);
  // 链不完整与 pin 不符的处置不同：前者是服务端证书文件没带链，后者是换了服务器。
  CHECK(ClassifySignalingFailure(BootstrapStage::kDial, Status::ChainIncomplete, {}) !=
        SignalingFailure::kServerPinMismatch);
}

TEST(signaling_bootstrap_dial_unreachable_and_timeout_are_distinct) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kDial, Status::IoError, {}) ==
        SignalingFailure::kServerUnreachable);
  CHECK(ClassifySignalingFailure(BootstrapStage::kDial, Status::Timeout, {}) ==
        SignalingFailure::kTimeout);
  CheckTextMentions(SignalingFailure::kServerUnreachable, "信令服务器");
}

TEST(signaling_bootstrap_lookup_pair_code_rejected) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Internal, "PAIR_CODE_INVALID") ==
        SignalingFailure::kPairCodeRejected);
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Internal, "PAIR_CODE_EXPIRED") ==
        SignalingFailure::kPairCodeRejected);
  // 服务端不区分"码错"与"那台被控端已不在"：文案必须同时覆盖，不许替用户断言码打错了。
  CheckTextMentions(SignalingFailure::kPairCodeRejected, "不在服务器上");
}

TEST(signaling_bootstrap_lookup_rate_limited) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Internal, "RATE_LIMITED") ==
        SignalingFailure::kRateLimited);
  // 限流不是"码错"：让用户去要新码只会白跑一趟。
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Internal, "RATE_LIMITED") !=
        SignalingFailure::kPairCodeRejected);
}

TEST(signaling_bootstrap_lookup_link_drop_is_server_unreachable) {
  // lookup 期间链路断了：这是服务器没了，不是码不对。
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::IoError, {}) ==
        SignalingFailure::kServerUnreachable);
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Timeout, {}) ==
        SignalingFailure::kTimeout);
}

TEST(signaling_bootstrap_candidate_no_address_is_device_not_registered) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kCandidate, Status::NotFound, {}) ==
        SignalingFailure::kDeviceNotRegistered);
  CheckTextMentions(SignalingFailure::kDeviceNotRegistered, "没有向这台服务器上报可用地址");
  // 与"码不对"必须分开：前者要确认被控端还在跑，后者要新码。
  CHECK(ClassifySignalingFailure(BootstrapStage::kCandidate, Status::NotFound, {}) !=
        SignalingFailure::kPairCodeRejected);
}

TEST(signaling_bootstrap_candidate_race_failure_is_peer_unreachable) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kCandidate, Status::IoError, {}) ==
        SignalingFailure::kPeerUnreachable);
  CheckTextMentions(SignalingFailure::kPeerUnreachable, "中继");
}

TEST(signaling_bootstrap_connect_identity_rejected) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kConnect, Status::Internal, "IDENTITY_CHANGED") ==
        SignalingFailure::kIdentityRejected);
  CHECK(ClassifySignalingFailure(BootstrapStage::kConnect, Status::Internal, "AUTH_FAILED") ==
        SignalingFailure::kIdentityRejected);
  CheckTextMentions(SignalingFailure::kIdentityRejected, "重新启动");
}

TEST(signaling_bootstrap_advisory_connect_never_washes_identity_rejection) {
  // 非身份类 connect 失败：advisory 允许继续直连（CLI 老语义）。
  CHECK(AdvisoryConnectMayContinue(true, false));
  // 身份类拒绝（AUTH_FAILED / IDENTITY_CHANGED）：advisory 不许洗白，必须短路。
  CHECK(!AdvisoryConnectMayContinue(true, true));
  // 非 advisory 路径本来就不继续。
  CHECK(!AdvisoryConnectMayContinue(false, false));
  CHECK(!AdvisoryConnectMayContinue(false, true));
}

TEST(signaling_bootstrap_relay_unavailable) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kRelay, Status::Internal, "RELAY_REQUIRED") ==
        SignalingFailure::kRelayUnavailable);
  CHECK(ClassifySignalingFailure(BootstrapStage::kRelay, Status::Timeout, {}) ==
        SignalingFailure::kTimeout);
}

TEST(signaling_bootstrap_register_failure_is_not_fatal) {
  // 身份登记失败不致命（会话仍可走"不带 pub_key"的老路径），所以它不该被报成失败。
  CHECK(ClassifySignalingFailure(BootstrapStage::kRegister, Status::Internal, {}) ==
        SignalingFailure::kNone);
}

TEST(signaling_bootstrap_success_has_no_failure) {
  CHECK(ClassifySignalingFailure(BootstrapStage::kNone, Status::Ok, {}) == SignalingFailure::kNone);
  CHECK(ClassifySignalingFailure(BootstrapStage::kLookup, Status::Ok, "PAIR_CODE_INVALID") ==
        SignalingFailure::kNone);
}

TEST(signaling_bootstrap_arguments_accept_the_real_shape) {
  SignalingFailure why = SignalingFailure::kInternal;
  CHECK(ValidateSignalingArguments("100.27.204.28", 8443, "A1B2C3D4", kPin, &why));
  CHECK(why == SignalingFailure::kNone);
  // 大小写不敏感：manifest 里的 pin 可能是大写，形状判定不该因此拒。
  CHECK(ValidateSignalingArguments("signal.example.com", 443, "123456",
                                   "B4DDA2D562468A1EF4BACE50BD49B6CC7D7BCAFC5AA009C22D6512CD683D5D9F",
                                   nullptr));
}

TEST(signaling_bootstrap_arguments_reject_missing_pieces) {
  SignalingFailure why = SignalingFailure::kNone;
  CHECK(!ValidateSignalingArguments("", 8443, "A1B2C3D4", kPin, &why));
  CHECK(why == SignalingFailure::kInvalidArguments);
  CHECK(!ValidateSignalingArguments("100.27.204.28", 0, "A1B2C3D4", kPin, &why));
  CHECK(!ValidateSignalingArguments("100.27.204.28", 8443, "", kPin, &why));
  // 空 pin = 没有服务端身份。这条**必须**在拨号前拒：放过去就只剩"连不上就不校验"这条路。
  CHECK(!ValidateSignalingArguments("100.27.204.28", 8443, "A1B2C3D4", "", &why));
  CHECK(why == SignalingFailure::kInvalidArguments);
}

TEST(signaling_bootstrap_arguments_reject_wrong_shapes) {
  SignalingFailure why = SignalingFailure::kNone;
  // 地址里带端口：会被 getaddrinfo 当成主机名，报出来的错与真正的问题隔了一层。
  CHECK(!ValidateSignalingArguments("100.27.204.28:8443", 8443, "A1B2C3D4", kPin, &why));
  // pin 形状不对：交给 TLS 层会变成"证书不匹配"，把人引去查服务器证书。
  CHECK(!ValidateSignalingArguments("100.27.204.28", 8443, "A1B2C3D4", "b4dda2d5", &why));
  CHECK(!ValidateSignalingArguments("100.27.204.28", 8443, "A1B2C3D4",
                                    "z4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f",
                                    &why));
}

}  // namespace
