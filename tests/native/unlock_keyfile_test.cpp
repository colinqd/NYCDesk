// 会话密钥文件单测：生成 → 读回、损坏文件不被"修补"、缺失是 NotFound 而不是崩溃。
//
// 这一层的关键不是「能读能写」，而是**失败时不许猜**：16 字节的文件既可能是写了一半，
// 也可能是别人放的；补齐/截断都会把「身份不可用」变成一个看起来正常的密钥。

#include <cstdint>
#include <filesystem>
#include <string>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

std::filesystem::path FreshDir(const std::string& name) {
  return test::MakeScratchDirectory(name);
}

}  // namespace

TEST(unlock_keyfile_create_and_reload) {
  const std::filesystem::path dir = FreshDir("unlock-keyfile-roundtrip");
  CHECK(!dir.empty());
  const std::string path = (dir / "session-1.key").string();

  HmacKey created;
  CHECK(CreateSessionKey(path, &created) == Status::Ok);
  CHECK(std::filesystem::exists(path));
  CHECK_EQ(static_cast<std::size_t>(std::filesystem::file_size(path)), kSessionKeyBytes);
  // 原子写不应留下临时文件。
  CHECK_EQ(test::CountEntries(dir), static_cast<std::size_t>(1));

  HmacKey loaded;
  CHECK(LoadSessionKey(path, &loaded) == Status::Ok);
  CHECK(created.bytes == loaded.bytes);

  // 每次生成都必须是新密钥（两次相同说明随机源没接上）。
  HmacKey second;
  CHECK(CreateSessionKey(path, &second) == Status::Ok);
  CHECK(!(created.bytes == second.bytes));
  test::RemoveScratchDirectory(dir);
}

TEST(unlock_keyfile_missing_is_not_an_error_to_swallow) {
  const std::filesystem::path dir = FreshDir("unlock-keyfile-missing");
  CHECK(!dir.empty());
  HmacKey key;
  CHECK(LoadSessionKey((dir / "nope.key").string(), &key) == Status::NotFound);
  test::RemoveScratchDirectory(dir);
}

TEST(unlock_keyfile_corrupt_size_is_rejected) {
  const std::filesystem::path dir = FreshDir("unlock-keyfile-corrupt");
  CHECK(!dir.empty());
  const std::filesystem::path path = dir / "session-2.key";
  CHECK(test::WriteRawFile(path, std::string(16, 'x')));
  HmacKey key;
  // 既不是「补齐到 32」也不是「读前 32」——必须失败。
  CHECK(LoadSessionKey(path.string(), &key) == Status::Internal);

  CHECK(test::WriteRawFile(path, std::string(64, 'x')));
  CHECK(LoadSessionKey(path.string(), &key) == Status::Internal);
  test::RemoveScratchDirectory(dir);
}

TEST(unlock_keyfile_hex_roundtrip) {
  HmacKey key;
  for (std::size_t index = 0; index < key.bytes.size(); ++index) {
    key.bytes[index] = static_cast<std::uint8_t>(index * 7 + 3);
  }
  const std::string hex = KeyToHex(key);
  CHECK_EQ(hex.size(), static_cast<std::size_t>(64));
  HmacKey parsed;
  CHECK(ParseHexKey(hex, &parsed));
  CHECK(key.bytes == parsed.bytes);
}

TEST(unlock_keyfile_default_path_is_per_session) {
  const std::string first = KeyPathForSession(1);
  const std::string second = KeyPathForSession(2);
  CHECK(!first.empty());
  CHECK(first != second);
  CHECK(first.find("session-1.key") != std::string::npos);
  CHECK(!DefaultKeyDirectory().empty());
}
