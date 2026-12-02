// 宿主单实例的**纯字符串**契约：锁名、元数据格式、参数摘要。
//
// 这些字段是桌面壳判断「接管 / 一键重起」的唯一依据，所以这里钉的不是"能读回来"，
// 而是三条会被写歪的口径：
//   1. 同一作用域 → 同一锁名；换档位（prod/test）→ 一定不同的锁名；
//   2. 参数摘要逐项敏感（少一个参数就是另一套配置，必须判为不可接管）；
//   3. 元数据只含身份盘点，不含任何凭证（配对码在设置文件里，不在这里再存一份）。

#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/platform/host_instance.hpp"

namespace {

using nycdesk::platform::FormatHostInstanceOwner;
using nycdesk::platform::HostInstanceArgumentsDigest;
using nycdesk::platform::HostInstanceRequest;
using nycdesk::platform::MakeHostInstanceOwner;
using nycdesk::platform::HostInstanceLockName;
using nycdesk::platform::HostInstanceMetadataFileName;
using nycdesk::platform::HostInstanceOwner;
using nycdesk::platform::HostInstanceScopeKey;
using nycdesk::platform::HostProfile;
using nycdesk::platform::ParseHostInstanceOwner;

HostInstanceOwner MakeOwner() {
  HostInstanceOwner owner;
  owner.pid = 4321;
  // 生命周期归属：桌面壳起的宿主带着它的 PID，手工起的没有（0）。
  owner.parent_pid = 9876;
  owner.start_time = 133456789012345678ULL;
  owner.profile = "prod";
  owner.scope_key = HostInstanceScopeKey("prod|C:\\Users\\u\\AppData\\Local\\NYCDesk\\identity");
  owner.exe_path = "C:\\pkg\\nycdesk_host.exe";
  owner.exe_size = 12345678;
  owner.exe_mtime_ms = 1764500000123ULL;
  owner.port = 7812;
  owner.args_sha256 = std::string(64, 'a');
  return owner;
}

}  // namespace

TEST(host_instance_scope_key_is_stable_and_profile_sensitive) {
  const std::string scope = "prod|C:\\Users\\u\\AppData\\Local\\NYCDesk\\identity";
  const std::string key = HostInstanceScopeKey(scope);
  CHECK(key.size() == 16);
  CHECK(key == HostInstanceScopeKey(scope));
  CHECK(key != HostInstanceScopeKey("test|7812"));

  const std::string lock_prod = HostInstanceLockName(key, HostProfile::kProduction);
  const std::string lock_test = HostInstanceLockName(key, HostProfile::kTest);
  CHECK(lock_prod == "NYCDesk.Host.prod." + key);
  CHECK(lock_prod != lock_test);
  CHECK(HostInstanceMetadataFileName(key, HostProfile::kProduction) ==
        "host-instance-prod-" + key + ".lock");
}

TEST(host_instance_metadata_round_trips_all_identity_fields) {
  const HostInstanceOwner owner = MakeOwner();
  const std::string text = FormatHostInstanceOwner(owner);
  HostInstanceOwner parsed;
  CHECK(ParseHostInstanceOwner(text, &parsed));
  CHECK(parsed.pid == owner.pid);
  CHECK(parsed.parent_pid == owner.parent_pid);
  CHECK(parsed.start_time == owner.start_time);
  CHECK(parsed.profile == "prod");
  CHECK(parsed.scope_key == owner.scope_key);
  CHECK(parsed.exe_path == owner.exe_path);
  CHECK(parsed.exe_size == owner.exe_size);
  CHECK(parsed.exe_mtime_ms == owner.exe_mtime_ms);
  CHECK(parsed.port == 7812);
  CHECK(parsed.args_sha256 == owner.args_sha256);
}

TEST(host_instance_metadata_rejects_what_cannot_be_trusted) {
  HostInstanceOwner owner = MakeOwner();
  std::string text = FormatHostInstanceOwner(owner);

  HostInstanceOwner parsed;
  CHECK(!ParseHostInstanceOwner("", &parsed));
  CHECK(!ParseHostInstanceOwner("schema=2\nprofile=prod\npid=5\n", &parsed));
  CHECK(!ParseHostInstanceOwner("schema=1\nprofile=prod\n", &parsed));   // 没有 pid
  CHECK(!ParseHostInstanceOwner("schema=1\nprofile=camera\npid=5\n", &parsed));  // 没有这种档位

  // CRLF 是 Windows 上最常见的叉子：写的人用 \n，读的人遇到 \r\n 也要认。
  std::string crlf;
  for (char character : text) {
    if (character == '\n') {
      crlf += "\r\n";
    } else {
      crlf += character;
    }
  }
  CHECK(ParseHostInstanceOwner(crlf, &parsed));
  CHECK(parsed.pid == owner.pid);
}

TEST(host_instance_metadata_parent_pid_is_optional) {
  // 2026-12-02 之前的记录没有这一行：解析出来必须是 0（"没有生命周期绑定"），
  // 这样桌面壳按孤儿去判，而不是把整份记录当成损坏丢掉。
  HostInstanceOwner parsed;
  CHECK(ParseHostInstanceOwner("schema=1\nprofile=prod\npid=4321\nport=7812\n", &parsed));
  CHECK(parsed.parent_pid == 0);

  // 手工起的宿主（没有 --parent-pid）写下来也是 0，与旧记录同形；
  // 桌面壳起的宿主带着它的 PID，孤儿判定才有依据。
  HostInstanceRequest request;
  request.profile = HostProfile::kProduction;
  request.scope = "prod|C:\\id";
  request.exe_path = "C:\\pkg\\nycdesk_host.exe";
  request.port = 7812;
  const std::string scope_key = HostInstanceScopeKey(request.scope);
  CHECK(MakeHostInstanceOwner(request, scope_key, 11, 0, 0, 0).parent_pid == 0);
  request.parent_pid = 4242;
  const HostInstanceOwner managed = MakeHostInstanceOwner(request, scope_key, 11, 0, 0, 0);
  CHECK(managed.parent_pid == 4242);
  CHECK(FormatHostInstanceOwner(managed).find("parent_pid=4242\n") != std::string::npos);
}

TEST(host_instance_metadata_carries_no_credential_fields) {
  const std::string text = FormatHostInstanceOwner(MakeOwner());
  CHECK(text.find("pair_code") == std::string::npos);
  CHECK(text.find("password") == std::string::npos);
}

TEST(host_instance_argument_digest_is_exact) {
  const std::string digest =
      HostInstanceArgumentsDigest({"serve", "listen", "0.0.0.0:7812"});
  CHECK(digest.size() == 64);
  for (char character : digest) {
    CHECK((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'));
  }
  CHECK(digest == HostInstanceArgumentsDigest({"serve", "listen", "0.0.0.0:7812"}));
  // 少一个参数 / 换一个值 / 顺序变了，都必须判为另一套配置。
  CHECK(digest != HostInstanceArgumentsDigest({"serve", "listen"}));
  CHECK(digest != HostInstanceArgumentsDigest({"serve", "listen", "0.0.0.0:7813"}));
  CHECK(digest != HostInstanceArgumentsDigest({"listen", "serve", "0.0.0.0:7812"}));
  // 分隔符必须参与摘要：否则 {"ab","c"} 与 {"a","bc"} 会撞成同一串。
  CHECK(HostInstanceArgumentsDigest({"ab", "c"}) != HostInstanceArgumentsDigest({"a", "bc"}));
}
