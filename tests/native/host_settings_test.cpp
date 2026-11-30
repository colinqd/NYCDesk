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

  // 文件里写着 5 位 / 非数字 / 空串，都算"文件不可用"，不许当成"没设过"悄悄放过去：
  // 后者会让用户永远不知道自己设的码为什么没生效。
  const char* const bodies[] = {
      "{\"version\":1,\"pair_code\":\"12345\"}",
      "{\"version\":1,\"pair_code\":\"12a456\"}",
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

TEST(host_settings_accepts_only_six_digits) {
  CHECK(ValidPresetPairCode("000000"));
  CHECK(ValidPresetPairCode("987654"));
  CHECK(!ValidPresetPairCode(""));
  CHECK(!ValidPresetPairCode("12345"));
  CHECK(!ValidPresetPairCode("1234567"));
  CHECK(!ValidPresetPairCode("12345a"));
  CHECK(!ValidPresetPairCode(" 12345"));
  CHECK(!ValidPresetPairCode("１２３４５６"));  // 全角数字不是 ASCII 数字
}

}  // namespace
