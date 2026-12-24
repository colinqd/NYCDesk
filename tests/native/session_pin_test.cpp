// 会话 pin 取值规则：manifest 权威、pin_store 下级（W1.5）。
//
// 这组用例要钉住的是**优先级**，不是"能不能读文件"：
//   1. manifest 给了 session_pins → 只用它，本机记录再新再旧都不参与判定（冲突只作证据）；
//   2. manifest 没给 → 才读本机记录；没有记录就明确失败，不许猜、不许"先连上再记"；
//   3. 登记只在 manifest 没给值时发生，且已有记录只比对、绝不覆盖。
//
// 为什么这几条值得单测：两种错法都会"看起来能用"——
// 让记录压过 manifest，运维换了 session_pins 会永久连不上（现象是 pin 不符，无从解释）；
// 让 manifest 静默覆盖记录，本机被改过的那行就永远没人看得见。

#include <filesystem>
#include <string>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "pin_race_fixture.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/pin_store.hpp"
#include "nycdesk/crypto/session_pin.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::crypto::ChooseSessionPin;
using nycdesk::crypto::Read;
using nycdesk::crypto::RecordSessionPin;
using nycdesk::crypto::SessionPinDecision;
using nycdesk::crypto::SessionPinSource;
using nycdesk::test::MakeScratchDirectory;
using nycdesk::test::RemoveScratchDirectory;

const char* kManifestPin = "1111111111111111111111111111111111111111111111111111111111111111";
const char* kStoredPin = "2222222222222222222222222222222222222222222222222222222222222222";
const char* kUpperPin = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

std::string StorePath(const std::filesystem::path& dir) {
  return (dir / "session.pin").string();
}

TEST(pin_store_manifest_wins_over_recorded_pin) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_manifest_wins");
  const std::string store = StorePath(dir);
  // 本机先记下另一个值（模拟"换过部署"或"记录被改过"）。
  bool matched = false;
  bool first_use = false;
  CHECK_EQ(RecordSessionPin(store, kStoredPin, &matched, &first_use), Status::Ok);
  CHECK(matched);
  CHECK(first_use);

  SessionPinDecision decision;
  CHECK_EQ(ChooseSessionPin({kManifestPin}, store, &decision), Status::Ok);
  CHECK_EQ(decision.pins.size(), static_cast<std::size_t>(1));
  CHECK(decision.pins[0] == kManifestPin);
  CHECK(decision.source == SessionPinSource::kManifest);
  // 冲突要如实报出来（日志用），但**不能**改变决定。
  CHECK(decision.store_conflict);

  // 记录里的值没被 manifest 覆盖掉：它是证据，也是"这台机器见过另一张证书"的事实。
  std::string stored;
  CHECK_EQ(Read(store, &stored), Status::Ok);
  CHECK(stored == kStoredPin);
  RemoveScratchDirectory(dir);
}

TEST(pin_store_manifest_values_are_normalised_and_validated) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_normalise");
  SessionPinDecision decision;
  CHECK_EQ(ChooseSessionPin({kUpperPin}, "", &decision), Status::Ok);
  CHECK(decision.pins[0] == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  CHECK(!decision.store_conflict);  // 没给 store 路径就没有可冲突的对象

  SessionPinDecision bad;
  CHECK_EQ(ChooseSessionPin({"not-a-pin"}, "", &bad), Status::InvalidArgument);
  RemoveScratchDirectory(dir);
}

TEST(pin_store_used_only_when_manifest_is_silent) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_store_fallback");
  const std::string store = StorePath(dir);
  bool matched = false;
  bool first_use = false;
  CHECK_EQ(RecordSessionPin(store, kStoredPin, &matched, &first_use), Status::Ok);

  SessionPinDecision decision;
  CHECK_EQ(ChooseSessionPin({}, store, &decision), Status::Ok);
  CHECK(decision.pins.size() == 1);
  CHECK(decision.pins[0] == kStoredPin);
  CHECK(decision.source == SessionPinSource::kStore);
  CHECK(!decision.store_conflict);
  RemoveScratchDirectory(dir);
}

TEST(pin_store_missing_record_is_not_guessed) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_missing");
  SessionPinDecision decision;
  // manifest 没给 + 没有记录：明确 NotFound（调用方据此报错），不是"返回空集合继续连"。
  CHECK_EQ(ChooseSessionPin({}, StorePath(dir), &decision), Status::NotFound);
  CHECK(decision.pins.empty());
  // 连路径都没给同样是 NotFound：不能因为"没配路径"就当成"不需要身份"。
  CHECK_EQ(ChooseSessionPin({}, "", &decision), Status::NotFound);
  RemoveScratchDirectory(dir);
}

TEST(pin_store_corrupt_record_is_reported_not_ignored) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_corrupt");
  const std::string store = StorePath(dir);
  nycdesk::test::WriteRawFile(store, "not-a-pin\n");
  SessionPinDecision decision;
  // 损坏 ≠ 不存在：前者可能是有人改过，必须上抛。
  CHECK_EQ(ChooseSessionPin({}, store, &decision), Status::InvalidArgument);
  RemoveScratchDirectory(dir);
}

TEST(pin_store_record_never_overwrites) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_no_overwrite");
  const std::string store = StorePath(dir);
  bool matched = false;
  bool first_use = false;
  CHECK_EQ(RecordSessionPin(store, kStoredPin, &matched, &first_use), Status::Ok);
  CHECK(first_use);

  // 第二次登记同一个值：既不是首次，也不算不匹配。
  CHECK_EQ(RecordSessionPin(store, kStoredPin, &matched, &first_use), Status::Ok);
  CHECK(matched);
  CHECK(!first_use);

  // 登记另一个值：判定不匹配，且文件保持原样（后来者不能改写先前的身份）。
  CHECK_EQ(RecordSessionPin(store, kManifestPin, &matched, &first_use), Status::Ok);
  CHECK(!matched);
  CHECK(!first_use);
  std::string stored;
  CHECK_EQ(Read(store, &stored), Status::Ok);
  CHECK(stored == kStoredPin);
  RemoveScratchDirectory(dir);
}

// NYCD-350 F-07：并发首连同一 pin 时，只有真正写入的那一方是 first_use。
// 旧实现把 LoadOrCreate 的 matched 同时当 first_use，抢锁失败但比对通过的线程也会报
// first_use=true（日志/语义把「别人写下的首次信任」误报成自己的）。
TEST(pin_store_concurrent_record_same_pin_has_single_first_use) {
  const std::filesystem::path dir = MakeScratchDirectory("session_pin_concurrent_first_use");
  const std::string store = StorePath(dir);
  constexpr int kThreads = 8;
  const nycdesk::test::PinRaceOutcome race = nycdesk::test::RunConcurrentPinRace(
      kThreads, [&store](int, bool* matched, bool* first_use) {
        return RecordSessionPin(store, kStoredPin, matched, first_use);
      });
  CHECK_EQ(race.ok, kThreads);
  CHECK_EQ(race.matched, kThreads);  // 同一 pin：所有线程都必须比对通过
  CHECK_EQ(race.first_use, 1);       // 首次信任只有写下去的那一方
  RemoveScratchDirectory(dir);
}

TEST(session_pin_sha256_hex_validation_rejects_empty_and_malformed) {
  // --tls-client-pin 的 fail-closed 判据（NYCD-351 N-04）：空串/长度不对/非 hex 一律拒。
  CHECK(!nycdesk::IsSha256PinHex(""));
  CHECK(!nycdesk::IsSha256PinHex("a"));
  CHECK(!nycdesk::IsSha256PinHex(std::string(63, 'a')));
  CHECK(!nycdesk::IsSha256PinHex(std::string(65, 'a')));
  CHECK(!nycdesk::IsSha256PinHex(std::string(64, 'g')));
  CHECK(!nycdesk::IsSha256PinHex(std::string(64, ' ')));
  CHECK(!nycdesk::IsSha256PinHex(" " + std::string(63, 'a')));
  // 正对照：大小写十六进制、全数字都必须认。
  CHECK(nycdesk::IsSha256PinHex(std::string(64, '0')));
  CHECK(nycdesk::IsSha256PinHex(std::string(64, 'a')));
  CHECK(nycdesk::IsSha256PinHex(std::string(64, 'F')));
  CHECK(nycdesk::IsSha256PinHex(kManifestPin));
  CHECK(nycdesk::IsSha256PinHex(kUpperPin));
}

}  // namespace
