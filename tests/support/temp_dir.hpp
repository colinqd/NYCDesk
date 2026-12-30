// 每个用例独占的临时目录：%TEMP%\nycdesk-<prefix>-<pid>-<随机 8 hex>。
//
// 为什么抽出来：stored_identity 与 tls_identity_lifetime 各贴一份同体的「pid + 随机后缀」
// 目录名生成，dup 门禁按 94 token 记了一次重复。这类样板抽掉之后，新增用例不再吃 dup 额度。
// 随机后缀不是洁癖：同一进程里前后两个用例撞上同名目录会互相删掉对方的身份文件。

#ifndef NYCDESK_TESTS_SUPPORT_TEMP_DIR_HPP_
#define NYCDESK_TESTS_SUPPORT_TEMP_DIR_HPP_

#include <windows.h>

#include <bcrypt.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace nycdesk {
namespace test_support {

// 返回已创建（尽力）的目录绝对路径（结尾无分隔符）；取不到 %TEMP% 时退回当前目录。
inline std::string MakeTempDir(const char* prefix) {
  char root[MAX_PATH] = {0};
  const DWORD length = ::GetTempPathA(MAX_PATH, root);
  std::uint32_t nonce = 0;
  (void)::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  char name[128] = {0};
  std::snprintf(name, sizeof(name), "nycdesk-%s-%lu-%08lx", prefix,
                static_cast<unsigned long>(::GetCurrentProcessId()),
                static_cast<unsigned long>(nonce));
  std::string directory = std::string(length != 0 ? root : ".\\") + name;
  (void)::CreateDirectoryA(directory.c_str(), nullptr);
  return directory;
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_TEMP_DIR_HPP_
