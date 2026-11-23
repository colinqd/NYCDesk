// TOFU（Trust On First Use）证书 pin 存储。
//
// 用途：首次连接记录服务端证书的 SHA-256（64 位十六进制，一行），后续连接比对。
// 不静默：文件存在但读不了（权限/IO）返回错误；内容不是恰好一行 64 位 hex 也返回错误。
//
// 本阶段只做「本地文件 + 单进程」语义：
//   * 没有文件锁；并发首连的竞态由上层串行化（见报告的风险项）。
//   * 没有平台相关的文件权限设置（0600 / ACL 由 P1-4 接 Schannel 时补）。

#ifndef NYCDESK_CRYPTO_PIN_STORE_HPP_
#define NYCDESK_CRYPTO_PIN_STORE_HPP_

#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

// 若 path 不存在则创建并写入 observed_hex，*matched = true（首次信任）。
// 若已存在则比对：相等 *matched = true，不等 *matched = false（Status 仍为 Ok）。
// observed_hex 必须是 64 个十六进制字符；否则 InvalidArgument。
Status LoadOrCreate(const std::string& path, std::string_view observed_hex, bool* matched);

// 只校验不创建：文件不存在返回 NotFound；内容损坏返回 InvalidArgument；读写失败返回 IoError。
Status Verify(const std::string& path, std::string_view observed_hex, bool* matched);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_PIN_STORE_HPP_
