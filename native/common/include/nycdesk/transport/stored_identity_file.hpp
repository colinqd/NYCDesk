// 持久身份文件（NYCD-171）：位置与落盘纪律，两个平台共用一份。
//
// 为什么在 common：这里没有一行平台 API —— 文件格式（PKCS#12）由各自的 TLS 实现读写，
// 但「文件叫什么、怎么写才不留半成品、怎么删才幂等」是同一张表。两边各写一份的结果
// 一定是「一边静默重建、另一边报错」这种漂移，而它恰好是身份类缺陷最难在事后发现的地方。

#ifndef NYCDESK_TRANSPORT_STORED_IDENTITY_FILE_HPP_
#define NYCDESK_TRANSPORT_STORED_IDENTITY_FILE_HPP_

#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 身份文件 = `<base_path>.pfx`（PKCS#12：证书 + 私钥同一个文件）。
// 为什么是单个文件：用户处置身份时只需要记住「备份/删除这一个文件」；两个文件会带来
// 「只剩一半」这种必须拒绝、又必须解释的状态。
std::string StoredIdentityPath(const std::string& base_path);

// 文件是否存在（不打开、不解析：存在但坏掉是另一条路径，必须能被区分出来）。
bool StoredIdentityFileExists(const std::string& path);

// 原子写 + 权限收窄（走 crypto::WriteFileAtomically 的同一套 DACL/0600 口径）。
Status WriteStoredIdentityFile(const std::string& path, std::string_view content);

// 删除身份文件。本来就不存在返回 Ok（清理动作用户会重复点）。
Status DeleteStoredIdentityFile(const std::string& base_path, std::string* error);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_STORED_IDENTITY_FILE_HPP_
