// SRP verifier 落盘测试：与 srp6a 的 v 同源、格式往返、随机 salt、损坏/迁移/失败语义。

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/bignum.hpp"
#include "nycdesk/crypto/secure_file.hpp"
#include "nycdesk/crypto/srp6a.hpp"
#include "nycdesk/crypto/verifier_store.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::crypto::BigUint;
using nycdesk::crypto::ComputeVerifier;
using nycdesk::crypto::CreateVerifierFile;
using nycdesk::crypto::kVerifierSaltBytes;
using nycdesk::crypto::LoadVerifier;
using nycdesk::crypto::ReadWholeFile;
using nycdesk::crypto::SaveVerifier;
using nycdesk::crypto::SrpGroup;
using nycdesk::crypto::SrpHash;
using nycdesk::crypto::SrpVerifierRecord;
using nycdesk::crypto::srp_detail::ComputeV;
using nycdesk::test::CountEntries;
using nycdesk::test::MakeScratchDirectory;
using nycdesk::test::RemoveScratchDirectory;
using nycdesk::test::WriteRawFile;

nycdesk::crypto::SrpConfig MakeConfig(const char* password) {
  nycdesk::crypto::SrpConfig config{};
  config.username = "nycdesk";
  config.password = password;
  config.group = SrpGroup::Rfc5054_2048;
  config.hash = SrpHash::Sha256;
  return config;
}

std::array<std::uint8_t, kVerifierSaltBytes> MakeSalt() {
  std::array<std::uint8_t, kVerifierSaltBytes> salt{};
  for (std::size_t index = 0; index < salt.size(); ++index) {
    salt[index] = static_cast<std::uint8_t>(index * 7 + 3);
  }
  return salt;
}

// 往 valid 文件内容里替换一次；找不到返回 false（测试自身写错时立刻暴露）。
bool ReplaceOnce(std::string* text, const std::string& needle, const std::string& replacement) {
  const std::size_t position = text->find(needle);
  if (position == std::string::npos) {
    return false;
  }
  text->replace(position, needle.size(), replacement);
  return true;
}

std::size_t CountNewlines(const std::string& text) {
  std::size_t count = 0;
  for (char character : text) {
    if (character == '\n') {
      ++count;
    }
  }
  return count;
}

}  // namespace

TEST(verifier_store_compute_matches_srp_and_roundtrips) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_verifier_store_roundtrip");
  const std::string path = (directory / "verifier.txt").string();
  CHECK(!directory.empty());

  const auto config = MakeConfig("123456");
  const auto salt = MakeSalt();

  SrpVerifierRecord computed{};
  CHECK_EQ(ComputeVerifier(config, salt, &computed), Status::Ok);
  CHECK_EQ(computed.group, SrpGroup::Rfc5054_2048);
  CHECK_EQ(computed.hash, SrpHash::Sha256);
  CHECK(computed.salt == salt);

  // 与 crypto/srp6a 的 v = g^x mod N 同源（同一 salt 必须逐字节一致）。
  BigUint expected;
  CHECK_EQ(ComputeV(config, MakeSpan(salt.data(), salt.size()), &expected), Status::Ok);
  CHECK(expected.ToBytes() == computed.verifier);

  CHECK_EQ(SaveVerifier(path, computed), Status::Ok);

  SrpVerifierRecord loaded{};
  CHECK_EQ(LoadVerifier(path, &loaded), Status::Ok);
  CHECK(loaded.salt == computed.salt);
  CHECK(loaded.verifier == computed.verifier);
  CHECK_EQ(loaded.group, SrpGroup::Rfc5054_2048);
  CHECK_EQ(loaded.hash, SrpHash::Sha256);

  // 文件是 v1 五行格式；原子写不残留临时文件/锁目录。
  std::string content;
  CHECK_EQ(ReadWholeFile(path, &content), Status::Ok);
  CHECK(content.rfind("NYCVERIFIER 1\n", 0) == 0);
  CHECK_EQ(CountNewlines(content), static_cast<std::size_t>(5));
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));

  RemoveScratchDirectory(directory);
}

TEST(verifier_store_create_uses_random_salt_and_overwrites) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_verifier_store_create");
  const std::string path = (directory / "verifier.txt").string();
  CHECK(!directory.empty());
  const auto config = MakeConfig("654321");

  SrpVerifierRecord first{};
  CHECK_EQ(CreateVerifierFile(path, config, &first), Status::Ok);
  SrpVerifierRecord second{};
  CHECK_EQ(CreateVerifierFile(path, config, &second), Status::Ok);

  // salt 来自 CSPRNG：两次生成不能相同（128 位碰撞概率可忽略）。
  CHECK(first.salt != second.salt);
  CHECK(first.verifier != second.verifier);

  SrpVerifierRecord loaded{};
  CHECK_EQ(LoadVerifier(path, &loaded), Status::Ok);
  CHECK(loaded.salt == second.salt);  // 后写覆盖前写
  CHECK(loaded.verifier == second.verifier);

  // 覆盖写同样只留目标文件。
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));

  RemoveScratchDirectory(directory);
}

TEST(verifier_store_rejects_corrupt_and_incompatible_files) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_verifier_store_corrupt");
  const std::string good_path = (directory / "good.txt").string();
  const std::string bad_path = (directory / "bad.txt").string();
  CHECK(!directory.empty());

  CHECK_EQ(LoadVerifier(bad_path, nullptr), Status::InvalidArgument);
  SrpVerifierRecord record{};
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::NotFound);

  const auto config = MakeConfig("123456");
  CHECK_EQ(CreateVerifierFile(good_path, config, &record), Status::Ok);
  std::string valid;
  CHECK_EQ(ReadWholeFile(good_path, &valid), Status::Ok);
  const std::size_t salt_pos = valid.find("salt ") + 5;
  const std::size_t verifier_pos = valid.find("verifier ") + 9;
  CHECK(salt_pos > 5);
  CHECK(verifier_pos > 9);

  // 空文件 / 坏魔数 / 版本不认识 / 版本非数字：区分「损坏」与「未来版本」。
  CHECK(WriteRawFile(bad_path, ""));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  std::string text = valid;
  CHECK_EQ(LoadVerifier(good_path, &record), Status::Ok);  // 合法文件仍可读

  CHECK(ReplaceOnce(&text, "NYCVERIFIER", "NYCVERIFIEQ"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid;
  CHECK(ReplaceOnce(&text, "NYCVERIFIER 1", "NYCVERIFIER 2"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::NotSupported);

  text = valid;
  CHECK(ReplaceOnce(&text, "NYCVERIFIER 1", "NYCVERIFIER x"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  // 非生产组 / sha1 只用于 KAT：必须 NotSupported，不能静默按 2048+sha256 读。
  text = valid;
  CHECK(ReplaceOnce(&text, "group rfc5054-2048", "group rfc5054-1024"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::NotSupported);

  text = valid;
  CHECK(ReplaceOnce(&text, "group rfc5054-2048", "group rfc5054-4096"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::NotSupported);

  text = valid;
  CHECK(ReplaceOnce(&text, "hash sha256", "hash sha1"));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::NotSupported);

  // 字段损坏：非 hex / 长度不对 / v=0 / 多行。
  text = valid;
  text[salt_pos] = 'z';
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid;
  text.erase(salt_pos + kVerifierSaltBytes * 2 - 1, 1);  // salt 只剩 31 个 hex 字符
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid;
  text.erase(verifier_pos + 511, 1);  // verifier 只剩 511 个 hex 字符
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid;
  text.replace(verifier_pos, 512, std::string(512, '0'));  // v = 0 不可能由 ComputeV 产生
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid + "extra line\n";
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  text = valid;
  CHECK(ReplaceOnce(&text, "\nhash ", "\n\nhash "));
  CHECK(WriteRawFile(bad_path, text));
  CHECK_EQ(LoadVerifier(bad_path, &record), Status::InvalidArgument);

  // 合法文件没有被上述操作影响。
  CHECK_EQ(LoadVerifier(good_path, &record), Status::Ok);

  RemoveScratchDirectory(directory);
}

TEST(verifier_store_rejects_non_production_parameters) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_verifier_store_params");
  const std::string path = (directory / "verifier.txt").string();
  CHECK(!directory.empty());
  const auto salt = MakeSalt();

  auto config = MakeConfig("123456");
  config.hash = SrpHash::Sha1;
  SrpVerifierRecord record{};
  CHECK_EQ(ComputeVerifier(config, salt, &record), Status::NotSupported);
  CHECK_EQ(CreateVerifierFile(path, config, &record), Status::NotSupported);

  config = MakeConfig("123456");
  config.group = SrpGroup::Rfc5054_1024;
  CHECK_EQ(ComputeVerifier(config, salt, &record), Status::NotSupported);

  // 保存时也要拒绝：格式只承载生产组/sha256。
  SrpVerifierRecord unsupported{};
  unsupported.group = SrpGroup::Rfc5054_1024;
  CHECK_EQ(SaveVerifier(path, unsupported), Status::NotSupported);
  unsupported.group = SrpGroup::Rfc5054_2048;
  unsupported.hash = SrpHash::Sha1;
  CHECK_EQ(SaveVerifier(path, unsupported), Status::NotSupported);
  CHECK_EQ(LoadVerifier(path, &record), Status::NotFound);  // 拒绝时不能落半成品

  RemoveScratchDirectory(directory);
}
