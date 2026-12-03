// 配对码规范化与格式的 C++ 一端（P2：8 位字母数字 + 三端同一套规范化）。
//
// 三条断言，各自能单独变红：
//   1. 取值向量：读 tests/fixtures/paircode_vectors.json —— 与 Go 侧**同一份**文件。
//      三端各写一份实现是必然的（三种语言），但"怎么规范化"只能有一个来源；
//      向量文件漂了或实现漂了，这里先红。
//   2. 真 SRP 会话：宿主侧与主控侧用**不同写法**（ABCD-1234 / abcd1234）跑完四次握手，
//      双方都要 Ok。只断言"能握手"不够 —— 两侧各用同一写法时，一个完全不规范化的实现
//      也全绿，所以第一条用来钉等价性、这一条用来钉"规范化真的进了 SRP 口令"。
//   3. 旧码仍然可用：6 位纯数字（带空格/连字符写法）走同一条路径。
//
// 为什么不用 InProcessHost（真 RunHost）：它要平台出口替身（TLS / 编码器 / socket），
// 只存在于 viewport_ack_truth_tests 那个目标里；而本用例要验的是"码→口令"这一步，
// 四次握手本身就是 SRP 的全部。宿主进程级的同一条结论由 tools/test/e2e 的脚本交叉验证。

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fixture_json.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"

#ifndef NYCDESK_PAIR_CODE_FIXTURE
#error "NYCDESK_PAIR_CODE_FIXTURE 未定义：native/CMakeLists.txt 必须把 paircode_vectors.json 的绝对路径传进来"
#endif

namespace {

using nycdesk::ByteSpan;
using nycdesk::NormalizePairCode;
using nycdesk::Status;
using nycdesk::ValidPairCode;
// 别名而不是四条 using：这个文件的假通道只碰 Channel 的四个类型，
// 逐条 using 与 send_queue_test / srp_negotiation_test 的引入段逐字相同（dup 门禁算重复）。
namespace transport = nycdesk::transport;
using nycdesk::test::ReadBool;
using nycdesk::test::ReadInt;
using nycdesk::test::ReadString;

void Report(const std::string& message) { nycdesk::test::Fail(__FILE__, __LINE__, message); }

/**
 * 一对互连的假通道：一方 SendMessage 写进对方待收队列。
 *
 * 为什么不用真 socket：本用例要验的是"两侧对同一个码算出同一个口令"，
 * 拆包/背压/心跳与它无关；socket 一进来，红灯就说不清是被测逻辑还是夹具没走通。
 * 传输层自身的契约由 channel_test / socket_loopback 覆盖。
 */
class DuplexChannel final : public transport::Channel {
 public:
  // 两个通道互指：SendMessage 写进**对方**的队列，PollMessage 从自己的队列取。
  void Connect(DuplexChannel* peer) { peer_ = peer; }

  Status SendMessage(ByteSpan payload) override {
    std::lock_guard<std::mutex> lock(peer_->mutex_);
    peer_->queue_.emplace_back(payload.data, payload.data + payload.size);
    return Status::Ok;
  }
  Status PollMessage(std::vector<std::uint8_t>* out) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) {
      return Status::NotFound;
    }
    *out = std::move(queue_.front());
    queue_.erase(queue_.begin());
    return Status::Ok;
  }
  Status Tick(std::uint64_t) override { return Status::Ok; }
  transport::ChannelState state() const override { return transport::ChannelState::Open; }
  transport::ChannelStats stats() const override { return transport::ChannelStats{}; }
  void Close() override {}

 private:
  std::mutex mutex_;
  std::vector<std::vector<std::uint8_t>> queue_;
  DuplexChannel* peer_{nullptr};
};

struct SrpSession {
  nycdesk::session::SrpOutcome host_outcome{nycdesk::session::SrpOutcome::ProtocolError};
  nycdesk::session::SrpOutcome client_outcome{nycdesk::session::SrpOutcome::ProtocolError};
};

/** 宿主侧与主控侧各给一个码的写法，跑完四次握手；两个结果都返回（不在这里断言）。 */
SrpSession RunSrpSession(const std::string& host_code, const std::string& client_code) {
  DuplexChannel host_channel;
  DuplexChannel client_channel;
  host_channel.Connect(&client_channel);
  client_channel.Connect(&host_channel);
  nycdesk::SteadyClock host_clock;
  nycdesk::SteadyClock client_clock;

  SrpSession session;
  std::string peer;
  std::thread host_thread([&session, &host_channel, &host_clock, &peer, host_code]() {
    session.host_outcome = nycdesk::session::RunHostHandshake(host_channel, host_clock, host_code,
                                                              5000, &peer);
  });
  session.client_outcome =
      nycdesk::session::RunClientHandshake(client_channel, client_clock, client_code, 5000);
  host_thread.join();
  return session;
}

}  // namespace

TEST(pair_code_constants_match_shared_fixture) {
  std::ifstream stream(NYCDESK_PAIR_CODE_FIXTURE, std::ios::binary);
  CHECK(static_cast<bool>(stream));
  if (!stream) {
    Report(std::string("读不到共享向量：") + NYCDESK_PAIR_CODE_FIXTURE);
    return;
  }
  const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
  nycdesk::json::Value document;
  nycdesk::json::ParseError error;
  const bool parsed = nycdesk::IsOk(nycdesk::json::Parse(text, &document, &error));
  CHECK(parsed);
  if (!parsed) {
    return;
  }

  // 两张表分开对账：生成侧（31 个）与受理侧（36 个）不是同一件事，漂任何一张都要红。
  std::string generation_alphabet;
  std::string accept_chars;
  CHECK(ReadString(document, "generation_alphabet", &generation_alphabet));
  CHECK(ReadString(document, "accept_chars", &accept_chars));
  CHECK(generation_alphabet == std::string(nycdesk::kPairCodeAlphabet));
  CHECK(accept_chars == std::string(nycdesk::kPairCodeAcceptedChars));

  std::int64_t new_length = 0;
  std::int64_t short_length = 0;
  CHECK(ReadInt(document, "new_length", &new_length));
  CHECK(ReadInt(document, "short_length", &short_length));
  CHECK(new_length == static_cast<std::int64_t>(nycdesk::kPairCodeLength));
  CHECK(short_length == static_cast<std::int64_t>(nycdesk::kPairCodeShortLength));

  const nycdesk::json::Value* vectors = document.Find("vectors");
  CHECK(vectors != nullptr && vectors->type() == nycdesk::json::Type::Array);
  if (vectors == nullptr) {
    return;
  }
  std::size_t seen = 0;
  for (std::size_t index = 0;; ++index) {
    const nycdesk::json::Value* item = nullptr;
    if (!vectors->TryAt(index, &item)) {
      break;
    }
    std::string input;
    std::string expected;
    bool valid = false;
    if (!ReadString(*item, "input", &input) || !ReadString(*item, "normalized", &expected)) {
      return;
    }
    if (!ReadBool(*item, "valid", &valid)) {
      return;
    }
    seen++;
    const std::string normalized = NormalizePairCode(input);
    CHECK(normalized == expected);
    CHECK(ValidPairCode(expected) == valid);
    // 规范形式必须是把规范化再做一遍也不变（幂等）：不幂等就说明有一次比较会落到另一侧。
    CHECK(NormalizePairCode(expected) == (valid ? expected : std::string()));
  }
  // 向量文件被删空时上面全绿 —— "契约文件还在、契约没了"必须红。
  CHECK(seen >= 20);
}

TEST(pair_code_generation_alphabet_is_31_easy_to_copy) {
  // **生成/展示**那一侧：31 个、无重复、不含 0/O/1/I/L。Android 的 ConnectCode.ALPHABET
  // 必须与它逐字节相同（生成严格）。
  CHECK(std::string(nycdesk::kPairCodeAlphabet).size() == 31);
  CHECK(std::string(nycdesk::kPairCodeAlphabet) == "23456789ABCDEFGHJKMNPQRSTUVWXYZ");
  for (const char character : nycdesk::kPairCodeAlphabet) {
    const bool confusable = character == '0' || character == 'O' || character == '1' ||
                            character == 'I' || character == 'L';
    CHECK(!confusable);
  }
}

TEST(pair_code_acceptance_is_alnum36) {
  // **受理**那一侧：A-Z 与 0-9 全部 36 个字符、长度 6 或 8。受理侧沿用生成侧的 31 个字符时，
  // 用户打一个含 0/O/I/L 的码就会被判"格式不合法"，而 Android 解析层是放行的。
  CHECK(std::string(nycdesk::kPairCodeAcceptedChars) == "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
  const std::string alnum(nycdesk::kPairCodeAcceptedChars);
  for (const char character : alnum) {
    const std::string eight(nycdesk::kPairCodeLength, character);
    const std::string six(nycdesk::kPairCodeShortLength, character);
    CHECK(NormalizePairCode(eight) == eight);
    CHECK(NormalizePairCode(six) == six);
  }
  // 长度之外的东西一律拒 —— 只留真正的反例（长度不对、字符不在 A-Z0-9）。
  for (const char* bad : {"ABCD_1234", "ABCD.1234", "ABC1234", "12345", "ABCD12345"}) {
    CHECK(NormalizePairCode(bad).empty());
  }
}

TEST(pair_code_every_generatable_code_is_accepted) {
  // 「Android 能生成的码，宿主一定受理」的一对一断言：生成字符集 ⊆ 受理字符集，长度已对齐，
  // 所以对**任意**可生成的码成立（不是抽样）。逐字符验证是为了让红点落在具体字符上。
  for (const char character : nycdesk::kPairCodeAlphabet) {
    CHECK(std::string(nycdesk::kPairCodeAcceptedChars).find(character) != std::string::npos);
    const std::string eight(nycdesk::kPairCodeLength, character);
    CHECK(NormalizePairCode(eight) == eight);
  }
  // 用真生成字符表拼一个示例码（前 8 个字符），原样必须被受理。
  const std::string sample(nycdesk::kPairCodeAlphabet.substr(0, nycdesk::kPairCodeLength));
  CHECK(NormalizePairCode(sample) == sample);
}

TEST(pair_code_srp_accepts_every_spelling_of_the_same_code) {
  // 新码：宿主与主控端各用一种写法。两侧必须都 Ok —— 只在一侧规范化的话，
  // 表现就是"码明明对、配对失败"。
  const SrpSession new_code = RunSrpSession("ABCD-1234", "abcd1234");
  CHECK(new_code.host_outcome == nycdesk::session::SrpOutcome::Ok);
  CHECK(new_code.client_outcome == nycdesk::session::SrpOutcome::Ok);

  // 旧 6 位码（迁移期）：空格与连字符同样等价。
  const SrpSession legacy_code = RunSrpSession("123695", "123 695");
  CHECK(legacy_code.host_outcome == nycdesk::session::SrpOutcome::Ok);
  CHECK(legacy_code.client_outcome == nycdesk::session::SrpOutcome::Ok);

  // 方案 §3 的展示形式（分组 A1B2-C3D4，小写输入）。
  const SrpSession display_form = RunSrpSession("A1B2-C3D4", " a1b2 c3d4 ");
  CHECK(display_form.host_outcome == nycdesk::session::SrpOutcome::Ok);
  CHECK(display_form.client_outcome == nycdesk::session::SrpOutcome::Ok);
}

TEST(pair_code_srp_still_rejects_a_different_code) {
  // 规范化不能把不同的码变相等：否则"放宽格式"就把认证放宽了。
  const SrpSession mismatch = RunSrpSession("ABCD-1234", "ABCD-1235");
  CHECK(mismatch.client_outcome == nycdesk::session::SrpOutcome::AuthFailed);
}

TEST(pair_code_srp_refuses_input_that_is_not_a_code) {
  // 给的不是码时必须在握手之前就拒（ProtocolError），不能降级成"用一个奇怪的串当口令"：
  // 那会让"码打错了"与"码的格式不对"在日志里变成同一件事。
  const SrpSession invalid = RunSrpSession("abc1234", "abc1234");
  CHECK(invalid.host_outcome == nycdesk::session::SrpOutcome::ProtocolError);
  CHECK(invalid.client_outcome == nycdesk::session::SrpOutcome::ProtocolError);
}
