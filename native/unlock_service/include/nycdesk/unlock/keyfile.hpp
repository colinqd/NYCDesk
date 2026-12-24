// 会话密钥的交付方式：宿主写文件、服务读文件、**密钥永不上管道**。
//
// 为什么是文件而不是「管道里握一次手」：服务是 SYSTEM，宿主是普通用户，两者之间没有
// 预先共享的秘密；如果第一次就在管道里协商密钥，那么任何能连上管道并抢先一步的进程
// 都能完成同一次协商（TOFU 在本地边界的等价物就是把密钥送给第一个来的人）。
// 文件是唯一能被操作系统 ACL 保护的通道：宿主用 crypto::WriteFileAtomically 写，
// 该函数把 DACL 收窄成「文件所有者 FULL + SYSTEM FULL + Administrators 只读」，
// 于是同机的其它普通用户既读不到也改不了。
//
// 生命周期：宿主进程每会话生成一次（32 字节 CSPRNG），进程退出即作废；服务每次连接时
// 重新读，因此不需要配任何凭据，也没有任何东西需要落进注册表或凭据管理器。

#ifndef NYCDESK_UNLOCK_KEYFILE_HPP_
#define NYCDESK_UNLOCK_KEYFILE_HPP_

#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace unlock {

inline constexpr std::size_t kSessionKeyBytes = 32;

// 默认目录：Windows = %ProgramData%\NYCDesk\NYCDeskInput（**机器级**：宿主与服务
// 读同一个文件）；其它平台 = ~/.cache/nycdesk/input。
// 找不到 ProgramData（或 HOME）时返回空串，**不回退** %LOCALAPPDATA%：SYSTEM 的
// LOCALAPPDATA 与用户不是同一份，回退只会让每帧验签失败（NYCD-352 F-11）。
std::string DefaultKeyDirectory();

std::string KeyPathInDirectory(const std::string& directory, int session_id);
std::string KeyPathForSession(int session_id);

// 读密钥文件。NotFound = 还没有宿主写过（服务据此空转，不是错误）；大小不是 32 字节
// 一律 Internal，**绝不截断/补齐**后继续用。
Status LoadSessionKey(const std::string& path, HmacKey* out);

// 原子写（临时文件 + 收窄权限 + 替换）。父目录不存在时创建。
Status StoreSessionKey(const std::string& path, const HmacKey& key);

// 生成新密钥并落盘。随机源是 crypto::RandomBytes（D-018），失败即失败，不回退。
Status CreateSessionKey(const std::string& path, HmacKey* out);

// 宿主侧一步到位：读会话密钥，缺失时补建（DACL 由 StoreSessionKey 收窄）。
// 为什么放在这里而不是各平台壳各写一遍：宿主与锁屏共享通道都走同一条路径，
// 两份实现迟早分叉成「解锁能连、锁屏共享连不上」这种只在真机出现的故障。
Status LoadOrCreateSessionKey(int session_id, HmacKey* out, std::string* detail);

// hex 化（日志里只允许出现它的摘要；本函数给测试与联调脚本用）。
std::string KeyToHex(const HmacKey& key);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_KEYFILE_HPP_
