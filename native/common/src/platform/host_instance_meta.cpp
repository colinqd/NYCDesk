// 宿主单实例的**纯字符串**层：锁名、元数据格式、参数摘要。
//
// 为什么这些不放在平台实现里各写一份：桌面壳（Dart）要按同一套规则算出"我会传的参数"，
// 才能判断在跑的那个宿主是不是"本版本、同配置"。两份实现里只要有一份把分隔符或大小写
// 写歪，接管就永远不成立——而现象只是"每次都提示版本不符"，看起来像没修好。

#include "nycdesk/platform/host_instance.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/path_util.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/crypto/secure_file.hpp"

namespace nycdesk {
namespace platform {
namespace {

constexpr const char kSchemaVersion[] = "1";
// argv 元素之间的分隔符：命令行里不可能出现 0x1F，用它连接后 hex 编码不会互相吞。
constexpr char kArgumentSeparator = '\x1f';

std::string HexEncode(const crypto::Sha256Digest& digest) {
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2);
  for (unsigned char byte : digest) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

// 8 字节 FNV-1a。选它而不是 SHA-256：作用域摘要只用于"同不动同、异不撞"，不做安全边界，
// 而平台层没有共同的密码学实现可供 common 调用。
std::uint64_t Fnv1a64(const std::string& text) {
  std::uint64_t hash = 1469598103934665603ULL;
  for (unsigned char byte : text) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  return hash;
}

std::string Field(const std::string& key, const std::string& value) {
  return key + "=" + value + "\n";
}

std::string g_metadata_directory;
std::string g_metadata_file;
int g_pid = 0;

}  // namespace

const char* HostProfileName(HostProfile profile) {
  return profile == HostProfile::kTest ? "test" : "prod";
}

std::string HostInstanceScopeKey(const std::string& scope) {
  char buffer[17] = {};
  std::snprintf(buffer, sizeof(buffer), "%016llx",
                static_cast<unsigned long long>(Fnv1a64(scope)));
  return std::string(buffer);
}

std::string HostInstanceLockName(const std::string& scope_key, HostProfile profile) {
  return std::string("NYCDesk.Host.") + HostProfileName(profile) + "." + scope_key;
}

std::string HostInstanceMetadataFileName(const std::string& scope_key, HostProfile profile) {
  return std::string("host-instance-") + HostProfileName(profile) + "-" + scope_key + ".lock";
}

std::string HostInstanceArgumentsDigest(const std::vector<std::string>& arguments) {
  std::string joined;
  for (std::size_t index = 0; index < arguments.size(); ++index) {
    if (index != 0) {
      joined.push_back(kArgumentSeparator);
    }
    joined += arguments[index];
  }
  const crypto::Sha256Digest digest = crypto::Sha256(crypto::AsByteSpan(joined));
  return HexEncode(digest);
}

std::string FormatHostInstanceOwner(const HostInstanceOwner& owner) {
  std::string text;
  text += Field("schema", kSchemaVersion);
  text += Field("profile", owner.profile);
  text += Field("pid", std::to_string(owner.pid));
  // 生命周期归属：0 = 手工起的（没有 --parent-pid）。桌面壳据此判"孤儿"，
  // 缺这一行的旧记录解析出来也是 0，判定自然退化成"没有绑定"。
  text += Field("parent_pid", std::to_string(owner.parent_pid));
  text += Field("start_time", std::to_string(owner.start_time));
  text += Field("scope_key", owner.scope_key);
  text += Field("exe", owner.exe_path);
  text += Field("exe_size", std::to_string(owner.exe_size));
  text += Field("exe_mtime", std::to_string(owner.exe_mtime_ms));
  text += Field("port", std::to_string(owner.port));
  text += Field("args_sha256", owner.args_sha256);
  return text;
}

bool ParseHostInstanceOwner(const std::string& text, HostInstanceOwner* owner) {
  if (owner == nullptr) {
    return false;
  }
  HostInstanceOwner parsed;
  bool schema_ok = false;
  std::size_t begin = 0;
  while (begin < text.size()) {
    std::size_t end = text.find('\n', begin);
    if (end == std::string::npos) {
      end = text.size();
    }
    std::string line = text.substr(begin, end - begin);
    begin = end + 1;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const std::size_t split = line.find('=');
    if (split == std::string::npos) {
      continue;
    }
    const std::string key = line.substr(0, split);
    const std::string value = line.substr(split + 1);
    if (key == "schema") {
      schema_ok = (value == kSchemaVersion);
    } else if (key == "profile") {
      parsed.profile = value;
    } else if (key == "pid") {
      parsed.pid = std::atoi(value.c_str());
    } else if (key == "parent_pid") {
      parsed.parent_pid = std::atoi(value.c_str());
    } else if (key == "start_time") {
      parsed.start_time = std::strtoull(value.c_str(), nullptr, 10);
    } else if (key == "scope_key") {
      parsed.scope_key = value;
    } else if (key == "exe") {
      parsed.exe_path = value;
    } else if (key == "exe_size") {
      parsed.exe_size = std::strtoull(value.c_str(), nullptr, 10);
    } else if (key == "exe_mtime") {
      parsed.exe_mtime_ms = std::strtoull(value.c_str(), nullptr, 10);
    } else if (key == "port") {
      parsed.port = static_cast<std::uint16_t>(std::atoi(value.c_str()));
    } else if (key == "args_sha256") {
      parsed.args_sha256 = value;
    }
  }
  // profile 只认两个值：留一个"别的串"会让桌面壳把它当成既非生产也非测试，判定落空。
  if (!schema_ok || parsed.pid <= 0 ||
      (parsed.profile != "prod" && parsed.profile != "test")) {
    return false;
  }
  *owner = parsed;
  return true;
}

bool ReadHostInstanceOwnerFile(const std::string& metadata_directory,
                               const std::string& file_name, HostInstanceOwner* owner) {
  if (owner == nullptr || file_name.empty()) {
    return false;
  }
  std::string text;
  if (!IsOk(crypto::ReadWholeFile(JoinPath(metadata_directory, file_name), &text))) {
    return false;
  }
  return ParseHostInstanceOwner(text, owner);
}

bool ReadHostInstanceOwner(const std::string& metadata_directory, HostProfile profile,
                           const std::string& scope, HostInstanceOwner* owner) {
  if (owner == nullptr || scope.empty()) {
    return false;
  }
  const std::string file = HostInstanceMetadataFileName(HostInstanceScopeKey(scope), profile);
  return ReadHostInstanceOwnerFile(metadata_directory, file, owner);
}

bool WriteHostInstanceOwner(const std::string& metadata_directory, const std::string& file_name,
                            const HostInstanceOwner& owner) {
  if (metadata_directory.empty() || file_name.empty()) {
    return false;
  }
  std::error_code ignored;
  std::filesystem::create_directories(metadata_directory, ignored);
  return IsOk(crypto::WriteFileAtomically(JoinPath(metadata_directory, file_name),
                                          FormatHostInstanceOwner(owner)));
}

void RemoveHostInstanceOwnerFile(const std::string& metadata_directory,
                                 const std::string& file_name, int pid) {
  HostInstanceOwner existing;
  if (!ReadHostInstanceOwnerFile(metadata_directory, file_name, &existing) || existing.pid != pid) {
    return;
  }
  std::error_code ignored;
  std::filesystem::remove(JoinPath(metadata_directory, file_name), ignored);
}

void RememberHostInstanceMetadata(const HostInstanceRequest& request, const std::string& scope_key,
                                  int pid) {
  g_metadata_directory = request.metadata_directory;
  g_metadata_file = HostInstanceMetadataFileName(scope_key, request.profile);
  g_pid = pid;
}

void ForgetHostInstanceMetadata() {
  if (!g_metadata_file.empty()) {
    RemoveHostInstanceOwnerFile(g_metadata_directory, g_metadata_file, g_pid);
    g_metadata_file.clear();
    g_metadata_directory.clear();
  }
  g_pid = 0;
}

bool AnyLiveProductionOwner(const std::string& metadata_directory,
                            const std::function<bool(const HostInstanceOwner&)>& is_live,
                            HostInstanceOwner* owner) {
  if (metadata_directory.empty() || !is_live) {
    return false;
  }
  std::error_code error;
  std::filesystem::directory_iterator it(metadata_directory, error);
  const std::filesystem::directory_iterator end;
  while (!error && it != end) {
    const std::string name = it->path().filename().u8string();
    ++it;
    if (name.rfind("host-instance-prod-", 0) != 0 || name.size() < 5 ||
        name.compare(name.size() - 5, 5, ".lock") != 0) {
      continue;
    }
    HostInstanceOwner candidate;
    if (!ReadHostInstanceOwnerFile(metadata_directory, name, &candidate)) {
      continue;
    }
    if (is_live(candidate)) {
      if (owner != nullptr) {
        *owner = candidate;
      }
      return true;
    }
  }
  return false;
}

HostInstanceOwner MakeHostInstanceOwner(const HostInstanceRequest& request,
                                        const std::string& scope_key, int pid,
                                        std::uint64_t start_time, std::uint64_t exe_size,
                                        std::uint64_t exe_mtime_ms) {
  HostInstanceOwner owner;
  owner.pid = pid;
  owner.parent_pid = request.parent_pid;
  owner.start_time = start_time;
  owner.profile = HostProfileName(request.profile);
  owner.scope_key = scope_key;
  owner.exe_path = request.exe_path;
  owner.exe_size = exe_size;
  owner.exe_mtime_ms = exe_mtime_ms;
  owner.port = request.port;
  owner.args_sha256 = request.args_sha256;
  return owner;
}

HostInstanceResult CompleteHostInstanceAcquisition(
    const HostInstanceRequest& request, const std::string& scope_key, int pid,
    std::uint64_t start_time, std::uint64_t exe_size, std::uint64_t exe_mtime_ms,
    bool (*is_live)(const HostInstanceOwner&)) {
  HostInstanceResult result;
  result.self_pid = pid;
  const std::string file_name = HostInstanceMetadataFileName(scope_key, request.profile);
  HostInstanceOwner previous;
  const bool adopted = ReadHostInstanceOwnerFile(request.metadata_directory, file_name,
                                                 &previous) &&
                       is_live != nullptr && !is_live(previous);
  if (adopted) {
    result.stale_pid = previous.pid;
  }
  const HostInstanceOwner self = MakeHostInstanceOwner(request, scope_key, pid, start_time,
                                                       exe_size, exe_mtime_ms);
  if (!WriteHostInstanceOwner(request.metadata_directory, file_name, self)) {
    // 单实例已经成立（互斥在手），但记录写不下去：桌面壳无法自动接管。
    // 这属于降级而不是失败，交给调用方决定要不要在日志里告警。
    result.reason = "metadata_write_failed";
  }
  result.kind = adopted ? HostInstanceResult::Kind::kAdopted
                        : HostInstanceResult::Kind::kAcquired;
  result.owner = self;
  return result;
}

HostInstanceResult HostInstanceRefusedByHolder(const HostInstanceRequest& request,
                                               bool (*is_live)(const HostInstanceOwner&),
                                               const char* missing_reason) {
  HostInstanceResult result;
  result.kind = HostInstanceResult::Kind::kRefused;
  HostInstanceOwner holder;
  if (!ReadHostInstanceOwner(request.metadata_directory, request.profile, request.scope,
                             &holder)) {
    // 锁被占却读不到记录：可能是别的版本，也可能是记录还没落盘。
    // 不冒险接管（会顶掉一个可能是用户的会话），把"不明持有者"如实报上去。
    result.reason = missing_reason != nullptr ? missing_reason : "held_without_metadata";
    return result;
  }
  result.owner = holder;
  if (is_live != nullptr && is_live(holder)) {
    result.reason = request.profile == HostProfile::kTest ? "another_test_instance"
                                                         : "another_instance";
  } else {
    // 互斥仍被持有，但记录里的 PID 已经对不上：持有者身份不明，同样不接管。
    result.reason = "holder_unverified";
  }
  return result;
}

bool HostInstancePrecheck(const HostInstanceRequest& request, bool already_held,
                          bool (*is_live)(const HostInstanceOwner&),
                          HostInstanceResult* result) {
  if (already_held) {
    result->kind = HostInstanceResult::Kind::kUnavailable;
    result->reason = "already_acquired";
    return true;
  }
  if (request.metadata_directory.empty() || request.scope.empty()) {
    result->kind = HostInstanceResult::Kind::kUnavailable;
    result->reason = request.metadata_directory.empty() ? "no_app_data_directory" : "empty_scope";
    return true;
  }
  return HostInstanceTestProfileBlocked(request, is_live, result);
}

bool HostInstanceTestProfileBlocked(const HostInstanceRequest& request,
                                    bool (*is_live)(const HostInstanceOwner&),
                                    HostInstanceResult* result) {
  if (result == nullptr || request.profile != HostProfile::kTest) {
    return false;
  }
  HostInstanceOwner production;
  if (!AnyLiveProductionOwner(request.metadata_directory, is_live, &production)) {
    return false;
  }
  result->kind = HostInstanceResult::Kind::kRefused;
  result->reason = "production_running";
  result->owner = production;
  return true;
}

}  // namespace platform
}  // namespace nycdesk
