// TOFU pin 存储测试：先写后读、篡改 1 位判 false、空文件/坏内容必须报错。
//
// 用系统临时目录下的独立子目录，测试结束删除；不依赖仓库内任何固定路径。

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/pin_store.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::crypto::LoadOrCreate;
using nycdesk::crypto::Verify;

const char* kPinA = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
// 只改最后一位（0->1）：一个 bit 的篡改也必须判 false。
const char* kPinTampered = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a09";

std::filesystem::path MakeScratchDirectory() {
  // 用当前工作目录下的固定子目录，而不是系统 TEMP：本仓库的命令执行环境对
  // `%TEMP%` 的写入策略不一致（同一二进制在 ctest 与手工 shell 下行为不同），
  // 测试不该依赖宿主临时目录的权限。ctest 的 cwd 是构建目录，天然可写。
  std::error_code error;
  const std::filesystem::path cwd = std::filesystem::current_path(error);
  CHECK(!error);
  const std::filesystem::path directory = cwd / "nycdesk_pin_store_scratch";
  std::filesystem::remove_all(directory, error);
  error.clear();
  std::filesystem::create_directories(directory, error);
  CHECK(!error);
  return directory;
}

void WriteRaw(const std::filesystem::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
  output.close();
  CHECK(static_cast<bool>(output) || output.eof());
}

}  // namespace

TEST(pin_store_load_or_create_then_verify) {
  const std::filesystem::path directory = MakeScratchDirectory();
  const std::string path = (directory / "pin.txt").string();

  bool matched = false;
  CHECK_EQ(Verify(path, kPinA, &matched), Status::NotFound);
  CHECK(!matched);

  CHECK_EQ(LoadOrCreate(path, kPinA, &matched), Status::Ok);
  CHECK(matched);  // 首次信任

  CHECK_EQ(Verify(path, kPinA, &matched), Status::Ok);
  CHECK(matched);

  // 大小写归一化：大写观察值应与小写文件相等。
  CHECK_EQ(Verify(path, "9F86D081884C7D659A2FEAA0C55AD015A3BF4F1B2B0B822CD15D6C15B0F00A08",
                   &matched),
           Status::Ok);
  CHECK(matched);

  // 篡改 1 位：Ok 但 matched=false，文件内容不被改写。
  CHECK_EQ(Verify(path, kPinTampered, &matched), Status::Ok);
  CHECK(!matched);
  CHECK_EQ(LoadOrCreate(path, kPinTampered, &matched), Status::Ok);
  CHECK(!matched);
  CHECK_EQ(Verify(path, kPinA, &matched), Status::Ok);
  CHECK(matched);

  std::error_code error;
  std::filesystem::remove_all(directory, error);
}

TEST(pin_store_rejects_empty_and_malformed_files) {
  const std::filesystem::path directory = MakeScratchDirectory();
  const std::string empty_path = (directory / "empty.txt").string();
  const std::string short_path = (directory / "short.txt").string();
  const std::string multiline_path = (directory / "multiline.txt").string();

  WriteRaw(empty_path, "");
  bool matched = true;
  const Status empty_status = Verify(empty_path, kPinA, &matched);
  CHECK(!IsOk(empty_status));
  CHECK(!matched);

  WriteRaw(short_path, "9f86d081\n");
  CHECK(!IsOk(Verify(short_path, kPinA, &matched)));

  WriteRaw(multiline_path, std::string(kPinA) + "\n" + kPinA + "\n");
  CHECK(!IsOk(Verify(multiline_path, kPinA, &matched)));

  // 空文件也不能被 LoadOrCreate 静默覆盖（必须报错）。
  CHECK(!IsOk(LoadOrCreate(empty_path, kPinA, &matched)));

  std::error_code error;
  std::filesystem::remove_all(directory, error);
}

TEST(pin_store_validates_observed_hex) {
  const std::filesystem::path directory = MakeScratchDirectory();
  const std::string path = (directory / "pin.txt").string();
  bool matched = true;

  CHECK_EQ(Verify(path, "abc", &matched), Status::InvalidArgument);
  CHECK_EQ(LoadOrCreate(path, std::string(64, 'z'), &matched), Status::InvalidArgument);

  std::error_code error;
  std::filesystem::remove_all(directory, error);
}
