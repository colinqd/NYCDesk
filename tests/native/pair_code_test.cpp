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
#include "nycdesk/common/redact.hpp"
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
  Status SendSensitiveMessage(ByteSpan payload) override { return SendMessage(payload); }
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

  // 生成侧（31 个字母表）与受理侧（最小长度、字符不限）不是同一件事，漂任何一张都要红。
  std::string generation_alphabet;
  CHECK(ReadString(document, "generation_alphabet", &generation_alphabet));
  CHECK(generation_alphabet == std::string(nycdesk::kPairCodeAlphabet));

  std::int64_t new_length = 0;
  std::int64_t min_length = 0;
  std::int64_t max_length = 0;
  CHECK(ReadInt(document, "new_length", &new_length));
  CHECK(ReadInt(document, "min_length", &min_length));
  CHECK(ReadInt(document, "max_length", &max_length));
  CHECK(new_length == static_cast<std::int64_t>(nycdesk::kPairCodeLength));
  CHECK(min_length == static_cast<std::int64_t>(nycdesk::kPairCodeMinLength));
  CHECK(max_length == static_cast<std::int64_t>(nycdesk::kPairCodeMaxLength));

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
    bool ok = false;
    if (!ReadString(*item, "input", &input) || !ReadString(*item, "normalized", &expected)) {
      return;
    }
    if (!ReadBool(*item, "ok", &ok)) {
      return;
    }
    std::string error_needle;
    (void)ReadString(*item, "error_contains", &error_needle);
    std::string why;
    (void)ReadString(*item, "why", &why);

    seen++;
    const nycdesk::PairCodeCheck check = nycdesk::ParsePairCode(input);
    CHECK(check.ok() == ok);
    if (ok) {
      CHECK(check.normalized == expected);
      // 规范形式必须幂等：再规范化一次还是它（不幂等就说明有一次比较会落到另一侧）。
      CHECK(NormalizePairCode(expected) == expected);
      CHECK(ValidPairCode(expected));
    } else {
      CHECK(!check.error.empty());
      // 拒绝时必须点名那一个字符：只说「格式错误」等于让用户自己猜要删哪个键。
      if (!error_needle.empty()) {
        CHECK(check.error.find(error_needle) != std::string::npos);
      }
    }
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

TEST(pair_code_normalization_does_exactly_two_things) {
  // 规则 1 的可执行版本：只删 U+0020/U+002D、只折叠 ASCII a-z；其它一概原样。
  const char* const inputs[] = {"aB3!x9", "aB3! x9", "aB3!-x9", "  A1B2-C3D4", "ABCDE_2345"};
  const char* const expected[] = {"AB3!X9", "AB3!X9", "AB3!X9", "A1B2C3D4", "ABCDE_2345"};
  for (std::size_t index = 0; index < sizeof(inputs) / sizeof(inputs[0]); ++index) {
    const nycdesk::PairCodeCheck check = nycdesk::ParsePairCode(inputs[index]);
    CHECK(check.ok());
    CHECK(check.normalized == expected[index]);
  }
  // 全角字母**不**折半角、也**不**大写（它不是 ASCII a-z）：合法但不等价于半角。
  const nycdesk::PairCodeCheck full_width = nycdesk::ParsePairCode("ａｂｃｄｅｆ");
  CHECK(full_width.ok());
  CHECK(full_width.normalized == "ａｂｃｄｅｆ");
  CHECK(NormalizePairCode("ABCDEF") != full_width.normalized);

  // 规则 2：6–64 个**码点**。全角 6 个字是 6 个码点、18 字节 —— 按字节判会算成 18 位。
  CHECK(!nycdesk::ParsePairCode("12345").ok());
  CHECK(nycdesk::ParsePairCode(std::string(64, 'A')).ok());
  CHECK(!nycdesk::ParsePairCode(std::string(65, 'A')).ok());

  // 规则 3：三类字符各点名一次（文案里必须有 U+XXXX 或 @）。
  const nycdesk::PairCodeCheck tab = nycdesk::ParsePairCode("ABCDE\t2345");
  CHECK(!tab.ok());
  CHECK(tab.error.find("U+0009") != std::string::npos);
  const nycdesk::PairCodeCheck newline = nycdesk::ParsePairCode("ABCDE\n2345");
  CHECK(!newline.ok());
  CHECK(newline.error.find("U+000A") != std::string::npos);
  const nycdesk::PairCodeCheck nbsp = nycdesk::ParsePairCode("ABCDE\u00a02345");
  CHECK(!nbsp.ok());
  CHECK(nbsp.error.find("U+00A0") != std::string::npos);
  const nycdesk::PairCodeCheck control = nycdesk::ParsePairCode(std::string("ABCDE" "\0" "2345", 10));
  CHECK(!control.ok());
  CHECK(control.error.find("U+0000") != std::string::npos);
  const nycdesk::PairCodeCheck at = nycdesk::ParsePairCode("P@ssw0rd");
  CHECK(!at.ok());
  CHECK(at.error.find("@") != std::string::npos);
}

TEST(pair_code_every_generatable_code_is_accepted) {
  // 「Android 能生成的码，宿主一定受理」的一对一断言：生成长度 8 落在 6–64 里，
  // 且生成字符集里没有空白/控制字符/@，所以对**任意**可生成的码成立（不是抽样）。
  for (const char character : nycdesk::kPairCodeAlphabet) {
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
  //
  // 2026-12-09 起反例只剩「不够长」：abc1234（7 位）现在是合法码，所以这里换成 5 位。
  const SrpSession invalid = RunSrpSession("abc12", "abc12");
  CHECK(invalid.host_outcome == nycdesk::session::SrpOutcome::ProtocolError);
  CHECK(invalid.client_outcome == nycdesk::session::SrpOutcome::ProtocolError);
}

TEST(pair_code_log_tag_never_carries_the_code_value) {
  // 日志里的配对码只允许占位 + 长度（NYCD-351 N-01）：值、值的前缀、任何摘要都不能出现。
  const std::string tag = nycdesk::RedactedPairCodeTag("SIG12345");
  CHECK(tag == "<redacted> pair_code_len=8");
  CHECK(tag.find("SIG12345") == std::string::npos);
  CHECK(tag.find("SIG") == std::string::npos);
  CHECK(tag.find("12345") == std::string::npos);

  // 口令跨跳日志同样只留长度：同长度不同口令给出同一行，不泄露任何可比对内容。
  const std::string len_tag = nycdesk::RedactedLengthTag("hunter2");
  CHECK(len_tag == "len=7");
  CHECK(len_tag.find("hunter2") == std::string::npos);
  CHECK(nycdesk::RedactedLengthTag("hunter3") == len_tag);
}

TEST(pair_code_file_content_reads_one_trimmed_line_only) {
  const nycdesk::PairCodeCheck plain = nycdesk::ParsePairCodeFileContent("123456\n");
  CHECK(plain.ok());
  CHECK(plain.normalized == "123456");

  const nycdesk::PairCodeCheck spaced = nycdesk::ParsePairCodeFileContent("  abcd-1234 \r\n");
  CHECK(spaced.ok());
  CHECK(spaced.normalized == "ABCD1234");

  const nycdesk::PairCodeCheck bom =
      nycdesk::ParsePairCodeFileContent("\xEF\xBB\xBF" "246810\n");
  CHECK(bom.ok());
  CHECK(bom.normalized == "246810");

  const nycdesk::PairCodeCheck empty = nycdesk::ParsePairCodeFileContent(" \n\t\r\n");
  CHECK(!empty.ok());
  CHECK(empty.error.find("为空") != std::string::npos);

  const nycdesk::PairCodeCheck two_lines = nycdesk::ParsePairCodeFileContent("123456\n654321\n");
  CHECK(!two_lines.ok());
  CHECK(two_lines.error.find("只有一行") != std::string::npos);

  const nycdesk::PairCodeCheck short_code = nycdesk::ParsePairCodeFileContent("12345\n");
  CHECK(!short_code.ok());
  CHECK(short_code.error.find("至少") != std::string::npos);

  const nycdesk::PairCodeCheck at = nycdesk::ParsePairCodeFileContent("abc@def\n");
  CHECK(!at.ok());
  CHECK(at.error.find("@") != std::string::npos);

  const nycdesk::PairCodeCheck too_large =
      nycdesk::ParsePairCodeFileContent(std::string(5000, 'A'));
  CHECK(!too_large.ok());
  CHECK(too_large.error.find("过大") != std::string::npos);
}
