// 自动解锁凭据文件（功能 2）的纯逻辑单测。
//
// 这一层最容易出的事故是「开关与记忆不同源」：文件里写着 enabled=true 却没有密文，
// 宿主每次锁屏都去试一次空口令；或者开关关掉时把密文一起删了，用户重开又要重学一次。
// 所以这里钉的不是字段存在，而是三件事：
//   1. 编解码往返一字不差，坏输入一律拒绝（不猜、不截断）；
//   2. 「已学习」与「有密文」永远同源；
//   3. 学习闸门只在「开着且还没学到」时放行 —— 解锁失败的那次绝不该走到这里。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/auto_unlock.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

std::vector<std::uint8_t> FakeSecret() {
  // 假密文：真实 DPAPI 输出是高熵字节，这里只要内容可区分、长度合法即可。
  return std::vector<std::uint8_t>{0x01, 0x02, 0x03, 0xFF, 0x00, 0x7F};
}

AutoUnlockCredential EmptyCredential() { return AutoUnlockCredential{}; }

AutoUnlockCredential LearnedCredential(bool enabled) {
  AutoUnlockCredential credential;
  credential.enabled = enabled;
  credential.learned = true;
  credential.secret = FakeSecret();
  return credential;
}

}  // namespace

TEST(unlock_auto_unlock_round_trips_every_field) {
  for (bool enabled : {false, true}) {
    for (bool learned : {false, true}) {
      AutoUnlockCredential credential;
      credential.enabled = enabled;
      credential.learned = learned;
      if (learned) {
        credential.secret = FakeSecret();
      }
      std::vector<std::uint8_t> encoded;
      CHECK(EncodeAutoUnlockFile(credential, &encoded) == Status::Ok);

      AutoUnlockCredential decoded;
      CHECK(DecodeAutoUnlockFile(MakeSpan(encoded.data(), encoded.size()), &decoded) == Status::Ok);
      CHECK_EQ(decoded.enabled, enabled);
      CHECK_EQ(decoded.learned, learned);
      CHECK_EQ(decoded.secret, credential.secret);
    }
  }
}

TEST(unlock_auto_unlock_off_keeps_learned_secret) {
  // 开关关掉只停用，不删记忆（用户 2026-12-19：重开不要求重学）。
  const AutoUnlockCredential credential = LearnedCredential(false);
  std::vector<std::uint8_t> encoded;
  CHECK(EncodeAutoUnlockFile(credential, &encoded) == Status::Ok);
  AutoUnlockCredential decoded;
  CHECK(DecodeAutoUnlockFile(MakeSpan(encoded.data(), encoded.size()), &decoded) == Status::Ok);
  CHECK(!decoded.enabled);
  CHECK(decoded.learned);
  CHECK_EQ(decoded.secret.size(), FakeSecret().size());
}

TEST(unlock_auto_unlock_rejects_bad_magic_and_version) {
  AutoUnlockCredential credential = LearnedCredential(true);
  std::vector<std::uint8_t> encoded;
  CHECK(EncodeAutoUnlockFile(credential, &encoded) == Status::Ok);

  std::vector<std::uint8_t> bad_magic = encoded;
  bad_magic[0] = static_cast<std::uint8_t>(bad_magic[0] ^ 0x20);
  AutoUnlockCredential decoded;
  CHECK(DecodeAutoUnlockFile(MakeSpan(bad_magic.data(), bad_magic.size()), &decoded) ==
        Status::InvalidArgument);

  std::vector<std::uint8_t> bad_version = encoded;
  bad_version[kAutoUnlockMagicBytes] = static_cast<std::uint8_t>(kAutoUnlockFileVersion + 1);
  CHECK(DecodeAutoUnlockFile(MakeSpan(bad_version.data(), bad_version.size()), &decoded) ==
        Status::InvalidArgument);
}

TEST(unlock_auto_unlock_rejects_truncated_trailing_and_oversized) {
  AutoUnlockCredential credential = LearnedCredential(true);
  std::vector<std::uint8_t> encoded;
  CHECK(EncodeAutoUnlockFile(credential, &encoded) == Status::Ok);

  AutoUnlockCredential decoded;
  // 少一个字节：长度字段与真实长度不符，必须拒绝而不是读越界。
  CHECK(DecodeAutoUnlockFile(MakeSpan(encoded.data(), encoded.size() - 1), &decoded) ==
        Status::InvalidArgument);
  // 尾部多一个字节：允许尾随字节等于允许「一个凭据 + 一段垃圾」被当成同一个文件。
  std::vector<std::uint8_t> trailing = encoded;
  trailing.push_back(0x00);
  CHECK(DecodeAutoUnlockFile(MakeSpan(trailing.data(), trailing.size()), &decoded) ==
        Status::InvalidArgument);
  // 空文件：未开启与坏文件是两件事，空文件属于后者。
  CHECK(DecodeAutoUnlockFile(ByteSpan{}, &decoded) == Status::InvalidArgument);

  AutoUnlockCredential oversized;
  oversized.enabled = true;
  oversized.learned = true;
  oversized.secret.assign(kMaxAutoUnlockSecretBytes + 1, 0x5A);
  std::vector<std::uint8_t> out;
  CHECK(EncodeAutoUnlockFile(oversized, &out) == Status::InvalidArgument);
}

TEST(unlock_auto_unlock_rejects_learned_without_secret) {
  // 「已学习」但密文为空 = 宿主会拿着空口令去撞账户锁定策略。编不出来，也解不出来。
  AutoUnlockCredential credential;
  credential.enabled = true;
  credential.learned = true;
  std::vector<std::uint8_t> out;
  CHECK(EncodeAutoUnlockFile(credential, &out) == Status::InvalidArgument);

  // 反过来：有密文但 learned=false 同样自相矛盾。
  AutoUnlockCredential secret_only;
  secret_only.enabled = true;
  secret_only.secret = FakeSecret();
  CHECK(EncodeAutoUnlockFile(secret_only, &out) == Status::InvalidArgument);
}

TEST(unlock_auto_unlock_learning_gate) {
  // 默认关闭：没有任何学习闸门。
  AutoUnlockCredential off;
  CHECK(!AutoUnlockLearningArmed(off));
  // 打开但还没学到：这正是「待学习」。
  AutoUnlockCredential armed;
  armed.enabled = true;
  CHECK(AutoUnlockLearningArmed(armed));
  // 已学到：不再重复覆盖（用户可能用另一个账户的口令解过锁，覆盖会把上一次的
  // 自动解锁悄悄改掉）。
  AutoUnlockCredential learned = LearnedCredential(true);
  CHECK(!AutoUnlockLearningArmed(learned));
  // 关掉记忆保留：也不学。
  CHECK(!AutoUnlockLearningArmed(LearnedCredential(false)));
}

TEST(unlock_auto_unlock_mark_learned_only_when_armed) {
  AutoUnlockCredential armed;
  armed.enabled = true;
  CHECK(AutoUnlockMarkLearned(&armed, FakeSecret()));
  CHECK(armed.learned);
  CHECK_EQ(armed.secret, FakeSecret());
  // 第二次不再改动。
  std::vector<std::uint8_t> other{0x09};
  CHECK(!AutoUnlockMarkLearned(&armed, other));
  CHECK_EQ(armed.secret, FakeSecret());

  // 关着的时候不学。
  AutoUnlockCredential off;
  CHECK(!AutoUnlockMarkLearned(&off, FakeSecret()));
  CHECK(!off.learned);
  CHECK(off.secret.empty());

  // 空密文不写（DPAPI 失败时上层会传空）。
  AutoUnlockCredential empty;
  empty.enabled = true;
  CHECK(!AutoUnlockMarkLearned(&empty, std::vector<std::uint8_t>{}));
  CHECK(!empty.learned);
}

TEST(unlock_auto_unlock_status_json_fields) {
  const std::string json = AutoUnlockStatusJson(LearnedCredential(true), /*available=*/true,
                                                "远程解锁服务正在运行", /*stale=*/true);
  CHECK(json.find("\"enabled\":true") != std::string::npos);
  CHECK(json.find("\"learned\":true") != std::string::npos);
  CHECK(json.find("\"available\":true") != std::string::npos);
  // stale 是「连续失败用满」的投影：设置页据此把状态行改成「口令可能已过期」。
  CHECK(json.find("\"stale\":true") != std::string::npos);
  CHECK(json.find("\"reason\":\"远程解锁服务正在运行\"") != std::string::npos);
  // 单行：Dart 侧按行切分。
  CHECK_EQ(json.find('\n'), json.size() - 1);
  // 密文不出现在状态里（长度也不行）：这一行会进日志。
  CHECK(json.find("secret") == std::string::npos);

  const std::string off = AutoUnlockStatusJson(EmptyCredential(), false, "未开启", false);
  CHECK(off.find("\"enabled\":false") != std::string::npos);
  CHECK(off.find("\"learned\":false") != std::string::npos);
  CHECK(off.find("\"stale\":false") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 平台层：DPAPI（机器域）与原子落盘。
//
// 这两个用例只在 Windows 上编：非 Windows 的构建里没有 auto_unlock_win.cpp。
// 它们不碰真实用户目录：临时文件建在 %TEMP% 下的唯一子目录，离开作用域就删掉
// （含断言失败的路径）—— 测试不许在用户机器上留下持久状态。
// ---------------------------------------------------------------------------
#ifdef _WIN32

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

#include "nycdesk/unlock/auto_unlock_win.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace {

// 唯一临时目录 + 自动清理：名字带进程号与一个随机后缀，失败路径也会走到析构。
class TempDir {
 public:
  TempDir() {
    std::error_code ignored;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ignored);
    const std::filesystem::path root =
        base.empty() ? std::filesystem::path(".") : base;
    // 随机后缀：同一台机器上并行跑两遍也不会撞名/删到别人的目录。
    static unsigned counter = 0;
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string suffix = "nycdesk-auto-unlock-test-" +
                               std::to_string(static_cast<long long>(stamp)) + "-" +
                               std::to_string(static_cast<unsigned long>(counter++));
    path_ = (root / suffix).string();
    std::filesystem::remove_all(path_, ignored);
    std::filesystem::create_directories(path_, ignored);
  }
  ~TempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  std::string File(const std::string& name) const { return path_ + "/" + name; }

 private:
  std::string path_;
};

}  // namespace

TEST(unlock_auto_unlock_dpapi_round_trip_and_tamper) {
  // 假口令：真实现里这是用户的 Windows 登录口令，测试绝不使用任何真实口令。
  const std::string password = "fake-password-测试-1234";
  std::vector<std::uint8_t> blob;
  std::string detail;
  CHECK(ProtectAutoUnlockSecret(password, &blob, &detail) == Status::Ok);
  CHECK(!blob.empty());
  // 密文里不许出现明文片段（DPAPI 正常工作的最低判据）。
  CHECK(std::string(blob.begin(), blob.end()).find("fake-password") == std::string::npos);

  std::string restored;
  CHECK(UnprotectAutoUnlockSecret(MakeSpan(blob.data(), blob.size()), &restored, &detail) ==
        Status::Ok);
  CHECK_EQ(restored, password);
  ZeroizeString(&restored);

  // 翻转一个字节：必须解不开，而不是解出一段垃圾。
  std::vector<std::uint8_t> tampered = blob;
  tampered[tampered.size() / 2] ^= 0x5A;
  std::string broken;
  CHECK(UnprotectAutoUnlockSecret(MakeSpan(tampered.data(), tampered.size()), &broken, &detail) !=
        Status::Ok);
}

TEST(unlock_auto_unlock_file_round_trip_creates_parent_and_replaces_atomically) {
  TempDir dir;
  const std::string path = dir.File("nested/auto-unlock.dat");
  std::string detail;

  // 首次写入：父目录不存在，必须自己建出来。
  AutoUnlockCredential credential;
  credential.enabled = true;
  std::vector<std::uint8_t> blob;
  CHECK(ProtectAutoUnlockSecret("fake-password", &blob, &detail) == Status::Ok);
  CHECK(AutoUnlockMarkLearned(&credential, blob));
  CHECK(SaveAutoUnlockCredential(path, credential, &detail) == Status::Ok);

  AutoUnlockCredential loaded;
  CHECK(LoadAutoUnlockCredential(path, &loaded, &detail) == Status::Ok);
  CHECK(loaded.enabled);
  CHECK(loaded.learned);
  CHECK_EQ(loaded.secret, blob);

  // 关掉开关（密文保留）：再写一次，读回来的 enabled 必须真的变了。
  loaded.enabled = false;
  CHECK(SaveAutoUnlockCredential(path, loaded, &detail) == Status::Ok);

  AutoUnlockCredential off;
  CHECK(LoadAutoUnlockCredential(path, &off, &detail) == Status::Ok);
  CHECK(!off.enabled);
  CHECK(off.learned);

  // 不存在的文件 = NotFound（「从未开启」），不是 IO 失败。
  AutoUnlockCredential missing;
  CHECK(LoadAutoUnlockCredential(dir.File("absent.dat"), &missing, &detail) == Status::NotFound);
}

// 「清除已学密码」与 stale 标记：整组动作在**临时目录**里做（凭据路径作为参数传入），
// 绝不碰 %LOCALAPPDATA%\NYCDesk 里用户真实的那一份。
TEST(unlock_auto_unlock_forget_removes_credential_and_stale_marker) {
  TempDir dir;
  const std::string credential_path = dir.File("auto-unlock.dat");
  std::string detail;

  AutoUnlockCredential credential;
  credential.enabled = true;
  std::vector<std::uint8_t> blob;
  CHECK(ProtectAutoUnlockSecret("fake-password", &blob, &detail) == Status::Ok);
  CHECK(AutoUnlockMarkLearned(&credential, blob));
  CHECK(SaveAutoUnlockCredential(credential_path, credential, &detail) == Status::Ok);

  // 宿主用满预算后写成 stale；forget 必须把两个都清掉（否则提示会一直挂在设置页）。
  MarkAutoUnlockStale(true, credential_path);
  CHECK(AutoUnlockMarkedStale(credential_path));

  CHECK(ForgetStoredAutoUnlock(&detail, credential_path) == Status::Ok);
  // 先读 detail 再 load：LoadAutoUnlockCredential 会按自己的结论改写同一个串。
  CHECK(detail.find("已清除") != std::string::npos);
  AutoUnlockCredential missing;
  CHECK(LoadAutoUnlockCredential(credential_path, &missing, &detail) == Status::NotFound);
  CHECK(!AutoUnlockMarkedStale(credential_path));

  // 幂等：没有可删的东西也算成功（用户连点两次不该看到错误）。
  CHECK(ForgetStoredAutoUnlock(&detail, credential_path) == Status::Ok);
  CHECK(detail.find("没有已学密码") != std::string::npos);

  // 路径没有目录成分（空环境变量拼出来的裸文件名）：拒绝对**当前工作目录**做删除。
  // 这一条是「清除已学密码」按钮绝不能误删别处文件的最后一道闸。
  CHECK(ForgetStoredAutoUnlock(&detail, "bare-name.dat") == Status::InvalidArgument);
  CHECK(detail.find("目录成分") != std::string::npos);
}

#endif  // _WIN32

// ctl `auto-unlock off` 首次调用不落盘（NYCD-352 F-11）：文件不存在且关开关时，
// 盘上本来就是关，新建一份 enabled=false 的文件只会制造「用户开过」的假象。
TEST(unlock_auto_unlock_save_decision_skips_noop_off) {
  CHECK(!AutoUnlockShouldSave(/*loaded_found=*/false, /*apply=*/true, /*enabled=*/false,
                              /*learned=*/false));
  CHECK(AutoUnlockShouldSave(/*loaded_found=*/false, /*apply=*/true, /*enabled=*/true,
                             /*learned=*/false));
  CHECK(AutoUnlockShouldSave(/*loaded_found=*/true, /*apply=*/true, /*enabled=*/false,
                             /*learned=*/false));
  CHECK(AutoUnlockShouldSave(/*loaded_found=*/true, /*apply=*/true, /*enabled=*/true,
                             /*learned=*/true));
  // status（apply=false）永远不落盘。
  CHECK(!AutoUnlockShouldSave(/*loaded_found=*/false, /*apply=*/false, /*enabled=*/false,
                              /*learned=*/false));
  CHECK(!AutoUnlockShouldSave(/*loaded_found=*/true, /*apply=*/false, /*enabled=*/true,
                              /*learned=*/true));
}
