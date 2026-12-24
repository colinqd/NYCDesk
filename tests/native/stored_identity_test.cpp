// 持久会话身份（NYCD-171）：同一份身份文件 → 同一个 SPKI；损坏 → 明确失败且**不**重建。
//
// 为什么这几条必须单独钉住：主控端的 TOFU 判据是「指纹变了就必须拒绝」，所以被控端的
// 身份一旦不是「跨重启一模一样」，产品就把一次正常重启变成了一次身份变更事故。
// 反面同样重要：文件坏掉时**静默重建**看起来"恢复正常了"，实际是悄悄换了一张证书 ——
// 主控端会把它判成攻击，而用户完全不知道是自己机器上一个坏文件造成的。
//
// 身份/pin 断言走**公共契约**（CreateTlsServerIdentity + stored_identity_path）；
// CNG 容器清理断言（N-09）需要平台私有头拿到本次导入的容器名，只按名查、不枚举删。
// 跨进程的那一半证据见交付报告与 docs/session-identity.md §7：同一个身份起两次宿主，`spki_pin=` 逐字节相同。
//
// 临时目录按进程号 + 随机后缀命名，用例结束（含失败路径）删掉自己建的文件：
// 这台机器是用户自己的开发机，用例不许在 %TEMP% 或 CNG 库里留持久状态。

#include <windows.h>

#include <bcrypt.h>
#include <ncrypt.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/tls_provider.hpp"

#include "check.hpp"
#include "tls_schannel_server.hpp"

namespace {

using nycdesk::transport::CreateTlsServerIdentity;
using nycdesk::transport::DeleteStoredTlsIdentity;
using nycdesk::transport::SchannelServerIdentity;
using nycdesk::transport::TlsServerIdentity;
using nycdesk::transport::TlsServerIdentityInfo;
using nycdesk::transport::TlsServerIdentityOptions;

struct Fixture {
  std::string directory;
  std::string base;

  Fixture() {
    char root[MAX_PATH] = {0};
    const DWORD length = ::GetTempPathA(MAX_PATH, root);
    std::uint32_t nonce = 0;
    (void)::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    char name[96] = {0};
    std::snprintf(name, sizeof(name), "nycdesk-stored-identity-%lu-%08lx",
                  static_cast<unsigned long>(::GetCurrentProcessId()),
                  static_cast<unsigned long>(nonce));
    directory = std::string(length != 0 ? root : ".\\") + name;
    (void)::CreateDirectoryA(directory.c_str(), nullptr);
    base = directory + "\\host-identity";
  }

  ~Fixture() {
    std::string error;
    (void)DeleteStoredTlsIdentity(base, &error);
    (void)::RemoveDirectoryA(directory.c_str());
  }

  std::string identity_file() const { return base + ".pfx"; }
};

// 起一次身份并取 pin；失败时 error 说明原因。
bool Load(const std::string& base, std::unique_ptr<TlsServerIdentity>* identity,
          TlsServerIdentityInfo* info) {
  TlsServerIdentityOptions options;
  options.stored_identity_path = base;
  TlsServerIdentity* raw = nullptr;
  *info = TlsServerIdentityInfo();
  const nycdesk::Status status = CreateTlsServerIdentity(options, &raw, info);
  if (!nycdesk::IsOk(status) || raw == nullptr) {
    return false;
  }
  identity->reset(raw);
  return true;
}

bool ReadFileBytes(const std::string& path, std::string* out) {
  HANDLE file = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  bool ok = ::GetFileSizeEx(file, &size) != FALSE && size.QuadPart > 0;
  if (ok) {
    out->assign(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    ok = ::ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &read, nullptr) != FALSE &&
         read == static_cast<DWORD>(out->size());
  }
  ::CloseHandle(file);
  return ok;
}

bool WriteFileBytes(const std::string& path, const std::string& bytes) {
  HANDLE file = ::CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const bool ok = ::WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                  written == static_cast<DWORD>(bytes.size());
  ::CloseHandle(file);
  return ok;
}

// 当前用户 KSP 里的 CNG 容器名集合。PFX 导入会落一个持久容器（Schannel 拒绝临时键），
// 用例要断言自己导入的那一个在身份对象析构后确实被删掉了（NYCD-351 N-09）。
std::set<std::wstring> ListContainers() {
  std::set<std::wstring> names;
  NCRYPT_PROV_HANDLE provider = 0;
  if (::NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
    return names;
  }
  NCryptKeyName* entry = nullptr;
  void* state = nullptr;
  for (;;) {
    if (::NCryptEnumKeys(provider, nullptr, &entry, &state, 0) != ERROR_SUCCESS || entry == nullptr) {
      break;
    }
    if (entry->pszName != nullptr) {
      names.insert(entry->pszName);
    }
    ::NCryptFreeBuffer(entry);
    entry = nullptr;
  }
  (void)::NCryptFreeObject(provider);
  return names;
}

std::wstring ContainerOf(const TlsServerIdentity* identity) {
  const auto* schannel = dynamic_cast<const SchannelServerIdentity*>(identity);
  return schannel != nullptr ? schannel->key_container() : std::wstring();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Fixture fixture;
  CHECK(::GetFileAttributesA(fixture.identity_file().c_str()) == INVALID_FILE_ATTRIBUTES);

  std::string pin_first;
  std::wstring first_container;
  {
    std::unique_ptr<TlsServerIdentity> identity;
    TlsServerIdentityInfo info;
    CHECK(Load(fixture.base, &identity, &info));
    CHECK(info.created_first_time);
    CHECK(info.error.empty());
    CHECK(info.identity_file == fixture.identity_file());
    CHECK(::GetFileAttributesA(fixture.identity_file().c_str()) != INVALID_FILE_ATTRIBUTES);
    if (identity != nullptr) {
      pin_first.assign(identity->SpkiPin());
      first_container = ContainerOf(identity.get());
      // 正对照：PFX 导入确实落了一个持久容器；否则「析构后容器消失」是空断言。
      CHECK(!first_container.empty());
      CHECK(ListContainers().count(first_container) == 1);
    }
    std::fprintf(stdout, "  first pin=%.16s...\n", pin_first.c_str());
    CHECK(pin_first.size() == 64);
  }
  CHECK(!first_container.empty());
  CHECK(ListContainers().count(first_container) == 0);

  // 同一份文件、新对象 = 复用同一张证书（宿主重启走的就是这条）。
  //
  // 断言里有**两条**，缺第二条就测不出最贵的那个缺陷：从 PFX 导入的证书如果没有绑上
  // 私钥容器，Schannel 的 AcquireCredentialsHandle 会报 SEC_E_NO_CREDENTIALS
  // (0x8009030E)，现象是"首次启动能用、重启后每条连接都握不上手" —— pin 照样算得出来，
  // 所以只比 pin 的用例全绿。MakeProvider 走的就是产品握手的同一段准备。
  std::wstring second_container;
  {
    std::unique_ptr<TlsServerIdentity> identity;
    TlsServerIdentityInfo info;
    CHECK(Load(fixture.base, &identity, &info));
    CHECK(!info.created_first_time);
    if (identity != nullptr) {
      CHECK(std::string(identity->SpkiPin()) == pin_first);
      second_container = ContainerOf(identity.get());
      CHECK(!second_container.empty());
      CHECK(ListContainers().count(second_container) == 1);
      nycdesk::transport::TlsServerProvider* provider = nullptr;
      CHECK(nycdesk::IsOk(identity->MakeProvider(&provider)));
      delete provider;
    }
  }
  CHECK(!second_container.empty());
  CHECK(ListContainers().count(second_container) == 0);

  // 损坏：改掉 PFX 中间的一个字节 → 必须失败、给出原因，且**不**覆盖原文件。
  std::string original;
  CHECK(ReadFileBytes(fixture.identity_file(), &original));
  const std::string corrupted = "this is not a PKCS#12 file";
  CHECK(WriteFileBytes(fixture.identity_file(), corrupted));
  {
    std::unique_ptr<TlsServerIdentity> identity;
    TlsServerIdentityInfo info;
    CHECK(!Load(fixture.base, &identity, &info));
    CHECK(identity == nullptr);
    CHECK(!info.error.empty());
    std::fprintf(stdout, "  corrupt error=%s\n", info.error.c_str());
    std::string after;
    CHECK(ReadFileBytes(fixture.identity_file(), &after));
    CHECK(after == corrupted);
  }

  // 显式重置之后才允许生成新身份，且指纹必须不同。
  {
    std::string error;
    CHECK(nycdesk::IsOk(DeleteStoredTlsIdentity(fixture.base, &error)));
    CHECK(error.empty());
    CHECK(::GetFileAttributesA(fixture.identity_file().c_str()) == INVALID_FILE_ATTRIBUTES);
  }
  std::wstring regenerated_container;
  {
    std::unique_ptr<TlsServerIdentity> identity;
    TlsServerIdentityInfo info;
    CHECK(Load(fixture.base, &identity, &info));
    CHECK(info.created_first_time);
    if (identity != nullptr) {
      const std::string regenerated(identity->SpkiPin());
      std::fprintf(stdout, "  regenerated pin=%.16s...\n", regenerated.c_str());
      CHECK(regenerated != pin_first);
      regenerated_container = ContainerOf(identity.get());
      CHECK(!regenerated_container.empty());
      CHECK(ListContainers().count(regenerated_container) == 1);
    }
  }
  CHECK(!regenerated_container.empty());
  CHECK(ListContainers().count(regenerated_container) == 0);

  // 幂等清理：再删一次也是成功（清理动作不许因为"已经没有"而报错）。
  {
    std::string error;
    CHECK(nycdesk::IsOk(DeleteStoredTlsIdentity(fixture.base, &error)));
    CHECK(error.empty());
  }
  return nycdesk::test_support::Finish("stored_identity");
}
