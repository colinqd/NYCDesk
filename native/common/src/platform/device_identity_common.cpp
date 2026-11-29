// 设备标识的**纯字符串**派生：与平台无关，两端必须逐字节一致。
//
// 为什么从两个平台实现里搬出来：服务端按 device_id 认设备，而它由公钥指纹派生。
// 两份实现里只要有一份把截断长度或大小写写歪，表现就是「同一台机器换了名字」——
// 服务端会当成新设备，用户看到的是 TOFU 冲突或重复配对，而日志里一切正常。

#include "nycdesk/platform/device_identity.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace nycdesk {
namespace platform {
namespace {

// 指纹前 16 个 hex 字符（= 前 8 字节的 SHA-256）。取不满时按实际长度取，
// 这样「指纹还没算出来」的路径不会抛异常，也不会生成一个比前缀还短的空 id。
std::string FingerprintHead(const std::string& fingerprint_hex) {
  const std::size_t take = std::min<std::size_t>(16, fingerprint_hex.size());
  return fingerprint_hex.substr(0, take);
}

}  // namespace

std::string DeviceIdFromFingerprint(const std::string& prefix, const std::string& fingerprint_hex) {
  return prefix + "-" + FingerprintHead(fingerprint_hex);
}

std::string ShortFingerprint(const std::string& fingerprint_hex) {
  return FingerprintHead(fingerprint_hex);
}

}  // namespace platform
}  // namespace nycdesk
