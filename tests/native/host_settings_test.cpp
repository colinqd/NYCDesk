// 被控端本地设置（自设配对码）的读写契约：设置文件是我们唯一会长期保存"凭证"的地方之一，
// 所以每条失败路径都必须能区分「没设过」「读不出来」「格式不对」—— 三者在宿主那一侧
// 的正确反应不同（静默走随机码 / 大声告警后走随机码 / 大声告警后走随机码）。
//
// 这里不重复验 ACL：写入走 crypto::WriteFileAtomically，它的权限与原子性由
// pin_store_test / verifier_store_test 钉住（同一条实现）。本文件验的是"我们写进去的
// 内容与读回来的语义"。

#include <filesystem>
#include <string>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/secure_file.hpp"
#include "nycdesk/host_settings.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::host::ClearHostSettings;
using nycdesk::host::HostSettings;
using nycdesk::host::HostSettingsLoad;
using nycdesk::host::LoadHostSettings;
using nycdesk::host::SaveHostSettings;
using nycdesk::host::ValidPresetPairCode;
using nycdesk::test::CountEntries;
using nycdesk::test::MakeScratchDirectory;
using nycdesk::test::RemoveScratchDirectory;
using nycdesk::test::WriteRawFile;

// 每个用例用独立子目录：ctest 的 cwd 是构建目录，用例之间不共享文件。
struct ScratchSettings {
  std::filesystem::path directory;
  std::string path;
};

ScratchSettings MakeScratch(const std::string& name) {
  ScratchSettings scratch;
  scratch.directory = MakeScratchDirectory(name);
  scratch.path = (scratch.directory / "host-settings.json").string();
  return scratch;
}

TEST(host_settings_missing_file_is_not_an_error) {
  const ScratchSettings scratch = MakeScratch("host_settings_missing");
  CHECK(!scratch.path.empty());

  const auto result = LoadHostSettings(scratch.path);
  // 「没设过」不是故障：用户没传 --pair-code 时必须安静地走随机码（老行为）。
  CHECK(result.status == HostSettingsLoad::kMissing);
  CHECK(result.settings.pair_code.empty());
  CHECK(result.error.empty());

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_roundtrip_keeps_the_code) {
  const ScratchSettings scratch = MakeScratch("host_settings_roundtrip");

  const Status saved = SaveHostSettings(scratch.path, HostSettings{"123456"});
  CHECK(IsOk(saved));

  const auto loaded = LoadHostSettings(scratch.path);
  CHECK(loaded.status == HostSettingsLoad::kLoaded);
  CHECK(loaded.settings.pair_code == "123456");
  CHECK(loaded.error.empty());

  // 覆盖写：改码是"前一个失效、后一个生效"，文件里只该留下一份。
  CHECK(IsOk(SaveHostSettings(scratch.path, HostSettings{"654321"})));
  const auto rewritten = LoadHostSettings(scratch.path);
  CHECK(rewritten.status == HostSettingsLoad::kLoaded);
  CHECK(rewritten.settings.pair_code == "654321");
  // 目录里只能有设置文件本身（原子写的临时文件必须已被替换/删除，不能留残骸）。
  CHECK(CountEntries(scratch.directory) == 1);

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_corrupt_json_is_reported_not_ignored) {
  const ScratchSettings scratch = MakeScratch("host_settings_corrupt");
  CHECK(WriteRawFile(scratch.path, "{\"pair_code\": \"123456\""));  // 少一个右括号

  const auto loaded = LoadHostSettings(scratch.path);
  CHECK(loaded.status == HostSettingsLoad::kUnreadable);
  CHECK(!loaded.error.empty());
  CHECK(loaded.settings.pair_code.empty());

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_rejects_malformed_codes) {
  const ScratchSettings scratch = MakeScratch("host_settings_malformed");

  // 文件里写着长度不对 / 含非法字符 / 空串 / 非字符串，都算"文件不可用"，不许当成"没设过"
  // 悄悄放过去：后者会让用户永远不知道自己设的码为什么没生效。
  // 注意 "12a456" 这类 6 位字母数字**是**合法码（受理侧 36 字符、长度 6 或 8），所以这里用
  // 长度 7 与下划线当反例。
  const char* const bodies[] = {
      "{\"version\":1,\"pair_code\":\"12345\"}",
      "{\"version\":1,\"pair_code\":\"12a4567\"}",
      "{\"version\":1,\"pair_code\":\"12_456\"}",
      "{\"version\":1,\"pair_code\":\"1234567\"}",
      "{\"version\":1,\"pair_code\":\"\"}",
      "{\"version\":1,\"pair_code\":123456}",
  };
  for (const char* body : bodies) {
    CHECK(WriteRawFile(scratch.path, body));
    const auto loaded = LoadHostSettings(scratch.path);
    CHECK(loaded.status == HostSettingsLoad::kUnreadable);
    CHECK(loaded.settings.pair_code.empty());
  }

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_rejects_unknown_version) {
  const ScratchSettings scratch = MakeScratch("host_settings_version");
  CHECK(WriteRawFile(scratch.path, "{\"version\":99,\"pair_code\":\"123456\"}"));

  // 未来格式不猜：读不懂就报"读不懂"，让用户看见告警，而不是按旧格式硬解。
  const auto loaded = LoadHostSettings(scratch.path);
  CHECK(loaded.status == HostSettingsLoad::kUnreadable);

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_file_without_code_means_unset) {
  const ScratchSettings scratch = MakeScratch("host_settings_no_code");
  CHECK(WriteRawFile(scratch.path, "{\"version\":1}"));

  const auto loaded = LoadHostSettings(scratch.path);
  // 文件存在但没有 pair_code：等价于"没设过"，不该告警（告警必须留给真故障）。
  CHECK(loaded.status == HostSettingsLoad::kMissing);
  CHECK(loaded.error.empty());

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_clear_is_idempotent) {
  const ScratchSettings scratch = MakeScratch("host_settings_clear");

  CHECK(IsOk(SaveHostSettings(scratch.path, HostSettings{"111111"})));
  CHECK(IsOk(ClearHostSettings(scratch.path)));
  CHECK(LoadHostSettings(scratch.path).status == HostSettingsLoad::kMissing);
  // 第二次清除（文件已经不在了）仍然是成功：--reset-pair-code 必须能重复执行。
  CHECK(IsOk(ClearHostSettings(scratch.path)));

  RemoveScratchDirectory(scratch.directory);
}

TEST(host_settings_refuses_to_save_malformed_code) {
  const ScratchSettings scratch = MakeScratch("host_settings_refuse");

  // 空码不是"保存了一个空设置"：那种状态用 ClearHostSettings 表达。
  CHECK(SaveHostSettings(scratch.path, HostSettings{""}) == Status::InvalidArgument);
  CHECK(SaveHostSettings(scratch.path, HostSettings{"12345"}) == Status::InvalidArgument);
  CHECK(LoadHostSettings(scratch.path).status == HostSettingsLoad::kMissing);

  RemoveScratchDirectory(scratch.directory);
}

// 自设码的两种格式（P2）：新码 8 位字母数字，旧码 6 位纯数字（迁移期继续受理）。
//
// 入参是**用户在命令行/输入框里打的样子**，所以带连字符、空格、小写都算合法；
// 规范形式由 NormalizePairCode 给出（与服务器、与主控端同一套，向量在
// tests/fixtures/paircode_vectors.json）。
TEST(host_settings_pair_code_formats) {
  CHECK(ValidPresetPairCode("000000"));
  CHECK(ValidPresetPairCode("987654"));
  CHECK(ValidPresetPairCode("ABCD-1234"));
  CHECK(ValidPresetPairCode("abcd1234"));
  CHECK(ValidPresetPairCode("A1B2 C3D4"));
  CHECK(!ValidPresetPairCode(""));
  CHECK(!ValidPresetPairCode("12345"));
  CHECK(!ValidPresetPairCode("1234567"));
  CHECK(ValidPresetPairCode("12345a"));  // 6 位字母数字也是合法输入（受理侧 36 字符）
  CHECK(!ValidPresetPairCode(" 12345"));
  CHECK(!ValidPresetPairCode("１２３４５６"));  // 全角数字不是 ASCII 数字
  // 受理侧是 A-Z0-9 全部 36 个（生成侧才去掉 0/O/1/I/L）：用户打进来的码不许被判成"格式不对"。
  CHECK(ValidPresetPairCode("ABCDI234"));
  CHECK(ValidPresetPairCode("ABCDO234"));
  CHECK(ValidPresetPairCode("ABCD0234"));
  CHECK(ValidPresetPairCode("ab12cd"));
  CHECK(!ValidPresetPairCode("ABCD_1234"));  // 下划线不算分隔符，规范化后长度 9
  CHECK(!ValidPresetPairCode("ABCD12345"));  // 长度 9
}

// 落盘与读回都是规范形式：文件是用户会拿记事本打开看的东西，也是下一条路径比较的依据。
//
// 反例（保存原样、读回原样）：用户设 abcd-1234、宿主注册成 ABCD1234（服务器规范化），
// 重启后从文件读回 abcd-1234 再注册 —— 看起来同一个码，实际两处各说一套，调试时对不上账。
TEST(host_settings_stores_normalized_pair_code) {
  const ScratchSettings scratch = MakeScratch("host_settings_normalize");

  CHECK(IsOk(SaveHostSettings(scratch.path, HostSettings{"abcd-1234"})));
  const auto loaded = LoadHostSettings(scratch.path);
  CHECK(loaded.status == HostSettingsLoad::kLoaded);
  CHECK(loaded.settings.pair_code == "ABCD1234");

  // 手写的旧码带空格/连字符：读进来必须换成规范形式，而不是判成"文件坏了"。
  CHECK(WriteRawFile(scratch.path, "{\"version\":1,\"pair_code\":\"123 695\"}"));
  const auto legacy = LoadHostSettings(scratch.path);
  CHECK(legacy.status == HostSettingsLoad::kLoaded);
  CHECK(legacy.settings.pair_code == "123695");

  RemoveScratchDirectory(scratch.directory);
}

}  // namespace
