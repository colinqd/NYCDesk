// TOFU（Trust On First Use）证书 pin 存储。
//
// 用途：首次连接记录服务端证书的 SHA-256（64 位十六进制，一行），后续连接比对。
// 不静默：文件存在但读不了（权限/IO）返回错误；内容不是恰好一行 64 位 hex 也返回错误。
//
// P1-4 加固后语义（详见 secure_file.hpp）：
//   * 写入是原子的（同目录临时文件 + rename），读者不会看到半截文件；
//   * 并发首连用跨进程 FileLock 串行化，持锁后复查——已有 pin 只比对、绝不覆盖；
//     等锁超时返回 Status::Busy（不是静默跳过）；
//   * 文件 ACL 收紧到当前用户可写（Windows DACL / POSIX 0600），设置失败即 IoError。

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
//
// `created`（可选）只在**本次调用真的写入了文件**时为 true。并发首连时另一个进程
// 抢先写入相同 pin：matched=true 但 created=false —— 调用方据此区分「我写下的首次
// 信任」与「别人写下的、我只是比对通过」（NYCD-350 F-07）。
Status LoadOrCreate(const std::string& path, std::string_view observed_hex, bool* matched,
                    bool* created = nullptr);

// 只校验不创建：文件不存在返回 NotFound；内容损坏返回 InvalidArgument；读写失败返回 IoError。
// 测试辅助：仅 tests/native/pin_store_test.cpp 使用；生产路径只走 LoadOrCreate / Read。
Status Verify(const std::string& path, std::string_view observed_hex, bool* matched);

// 只读出记录（不比对、不创建）：文件不存在返回 NotFound；内容损坏返回 InvalidArgument。
//
// 为什么需要它：「manifest 没给会话身份时用本机记录去拨号」这件事要先知道记录是什么，
// 而那一刻的 observed 还不存在（握手还没发生）。没有这个入口，调用方只能退化成
// 「先不校验连一次再比对」——那是零防护的首连，不是 TOFU。
Status Read(const std::string& path, std::string* pin);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_PIN_STORE_HPP_
