// 设备身份密钥对（Windows）ctest 用例。
//
// 对着设计稿 §7 的验收项写，每条都验"用户会看到的结果"，而不是"函数返回了成功"：
//   1. 首次生成 → 持久化进 CNG 容器 → 重新加载得到**逐字节相同**的公钥与同一指纹；
//   2. **私钥导出被拒**：容器内的私钥不可导出（`NCryptExportKey` 返回失败），
//      这是"导出策略 = 0"唯一能自证的方式（只看我们写过那个属性不够，要实际导一次）；
//   3. 容器被删（身份丢失）→ 下次加载重新生成 → 指纹**变化**（"换了身份"必须是可见事件）；
//   4. 纯函数口径：日志只打指纹前 8 字节、device_id 由指纹派生、容器名跨大小写稳定。
//
// 不做的事：不验证"另一个 Windows 用户打不开这个容器"——那需要第二条交互式用户会话，
// 本机没有；证据只能到"MS_KEY_STORAGE_PROVIDER 是每用户密钥库"这一层，报告里如实标注。

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>
#include <ncrypt.h>

#include <cstdio>
#include <string>
#include <vector>

#include "device_identity.hpp"

namespace {

using nycdesk::platform::ContainerNameForDirectory;
using nycdesk::platform::DefaultIdentityDirectory;
using nycdesk::platform::DeleteDeviceIdentity;
using nycdesk::platform::DeviceIdFromFingerprint;
using nycdesk::platform::IdentityResult;
using nycdesk::platform::IdentityStatus;
using nycdesk::platform::LoadOrCreateDeviceIdentity;
using nycdesk::platform::ShortFingerprint;

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

// 每个用例用一个独立的身份目录 → 一个独立的密钥容器，用例之间不会互相踩。
// 名字里带 pid，多个 ctest 并发跑也不会撞。
std::string TempIdentityDir(const char* tag) {
  char buffer[256] = {};
  std::snprintf(buffer, sizeof(buffer), "C:\\Windows\\Temp\\nycdesk-identity-%s-%lu",
                tag, static_cast<unsigned long>(::GetCurrentProcessId()));
  return buffer;
}

void DropContainer(const std::string& directory) {
  std::string ignored;
  DeleteDeviceIdentity(directory, &ignored);
}

// 用例 1：首次生成 → 重新加载同一把公钥 / 同一指纹，且导出策略确实是 0。
void TestCreateThenReloadSameKey() {
  const std::string directory = TempIdentityDir("reload");
  DropContainer(directory);

  const IdentityResult created = LoadOrCreateDeviceIdentity(directory);
  CHECK(created.status == IdentityStatus::kCreated);
  CHECK(created.error.empty());
  CHECK(created.identity.public_key_spki.size() == 91);
  CHECK(created.identity.fingerprint_sha256_hex.size() == 64);
  // SPKI 外层必须是 SEQUENCE(0x30)、长度 0x59 —— 91 字节的固定头，说明不是别的容器。
  CHECK(!created.identity.public_key_spki.empty() &&
        created.identity.public_key_spki[0] == 0x30 &&
        created.identity.public_key_spki[1] == 0x59);
  CHECK(!created.identity.container_name.empty());
  // 0 = 私钥不可导出。
  CHECK(created.identity.export_policy == 0);

  const IdentityResult loaded = LoadOrCreateDeviceIdentity(directory);
  CHECK(loaded.status == IdentityStatus::kLoaded);
  CHECK(loaded.identity.public_key_spki == created.identity.public_key_spki);
  CHECK(loaded.identity.fingerprint_sha256_hex == created.identity.fingerprint_sha256_hex);
  CHECK(loaded.identity.container_name == created.identity.container_name);
  CHECK(loaded.identity.export_policy == 0);

  DropContainer(directory);
}

// 用例 2：私钥不可导出 —— 真的去导一次，必须失败。
void TestPrivateKeyExportIsDenied() {
  const std::string directory = TempIdentityDir("noexport");
  DropContainer(directory);

  const IdentityResult created = LoadOrCreateDeviceIdentity(directory);
  CHECK(created.status == IdentityStatus::kCreated);

  NCRYPT_PROV_HANDLE provider = 0;
  CHECK(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) >= 0);
  if (provider != 0) {
    const std::wstring wide(created.identity.container_name.begin(),
                            created.identity.container_name.end());
    NCRYPT_KEY_HANDLE key = 0;
    CHECK(NCryptOpenKey(provider, &key, wide.c_str(), 0, 0) >= 0);
    if (key != 0) {
      // 两种最常见的私钥导出形态都必须被拒：CNG 私有 blob 与 PKCS#8。
      const LONG ecc = NCryptExportKey(key, 0, BCRYPT_ECCPRIVATE_BLOB, nullptr, nullptr, 0, nullptr, 0);
      const LONG pkcs8 =
          NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, nullptr, nullptr, 0, nullptr, 0);
      CHECK(ecc < 0);
      CHECK(pkcs8 < 0);
      // 反过来，公钥导出必须仍然可用：否则"不可导出"会挡住正常功能。
      DWORD public_length = 0;
      CHECK(NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, nullptr, 0, &public_length, 0) >=
            0);
      CHECK(public_length == 72);
      NCryptFreeObject(key);
    }
    NCryptFreeObject(provider);
  }

  DropContainer(directory);
}

// 用例 3：容器被删 → 重新生成 → 指纹变化（身份丢失是可见事件，不是静默沿用）。
void TestDeletedContainerYieldsNewIdentity() {
  const std::string directory = TempIdentityDir("regen");
  DropContainer(directory);

  const IdentityResult first = LoadOrCreateDeviceIdentity(directory);
  CHECK(first.status == IdentityStatus::kCreated);

  std::string error;
  CHECK(DeleteDeviceIdentity(directory, &error));
  CHECK(error.empty());

  const IdentityResult second = LoadOrCreateDeviceIdentity(directory);
  CHECK(second.status == IdentityStatus::kCreated);
  CHECK(second.identity.public_key_spki != first.identity.public_key_spki);
  CHECK(second.identity.fingerprint_sha256_hex != first.identity.fingerprint_sha256_hex);

  DropContainer(directory);
}

// 用例 4：纯函数口径（日志只打前 8 字节；device_id 从指纹派生；容器名跨大小写稳定）。
void TestDerivationHelpers() {
  const std::string fingerprint =
      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  CHECK(ShortFingerprint(fingerprint) == "0123456789abcdef");
  CHECK(DeviceIdFromFingerprint("nycdesk-host", fingerprint) == "nycdesk-host-0123456789abcdef");
  CHECK(DeviceIdFromFingerprint("nycdesk-viewer", "abc") == "nycdesk-viewer-abc");

  const std::string default_dir = DefaultIdentityDirectory();
  CHECK(default_dir.find("NYCDesk") != std::string::npos);
  CHECK(default_dir.find("identity") != std::string::npos);

  // Windows 路径大小写不敏感：同一个目录的两种写法必须映射到同一个容器，
  // 否则"换个大小写启动"就会悄悄变成另一台设备。
  CHECK(ContainerNameForDirectory("C:\\Users\\DHL\\AppData\\Local\\NYCDesk\\identity") ==
        ContainerNameForDirectory("c:\\users\\dhl\\appdata\\local\\nycdesk\\identity"));
  CHECK(ContainerNameForDirectory("C:/a/b") == ContainerNameForDirectory("C:\\a\\b"));
  CHECK(ContainerNameForDirectory("C:\\a\\b") != ContainerNameForDirectory("C:\\a\\c"));
}

}  // namespace

int main() {
  TestCreateThenReloadSameKey();
  TestPrivateKeyExportIsDenied();
  TestDeletedContainerYieldsNewIdentity();
  TestDerivationHelpers();

  // 收尾兜底：每个用例自己首尾都 DropContainer 过了，但 CNG 容器是**每用户持久**的，
  // 上面任何一次删除失败（容器仍被句柄占用、或中途 CHECK 失败把流程带走）就会把它
  // 永久留在用户的 KSP 里 —— 这正是 CREW.md「测试不许在用户机器上留持久状态」那条。
  // 所以这里按本进程用过的目录再删一遍，并且**失败也要继续删下一个**。
  // 三个目录名都由 TempIdentityDir(tag) 决定（含本进程 pid），不涉及任何别人的容器。
  for (const char* tag : {"reload", "noexport", "regen"}) {
    std::string ignored;
    (void)DeleteDeviceIdentity(TempIdentityDir(tag), &ignored);
  }

  if (g_failures != 0) {
    std::fprintf(stderr, "device_identity: %d 项失败\n", g_failures);
    return 1;
  }
  std::printf("device_identity: 全部用例通过\n");
  return 0;
}
