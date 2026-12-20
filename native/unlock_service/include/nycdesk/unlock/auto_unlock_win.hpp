// 自动解锁凭据的**平台**一半：DPAPI（机器域）与一条原子落盘路径。
//
// 为什么加解密与文件 IO 放在解锁库的平台层，而不是宿主壳：设置页（ctl）要把口令加密
// 写进去，宿主要在锁屏时解密读出来 —— 两处必须是同一份格式、同一份 DPAPI 参数。
// 拆成两份实现，表现是「设置页说已保存、宿主永远解不开」。
//
// 作用域是 **CRYPTPROTECT_LOCAL_MACHINE**（用户 2026-12-19 定的口径）：密文只在这台机器上
// 可解；跨机、换机恢复都不成立。代价写进交付声明：本机管理员账户能解密这份密文，
// 所以文件放在用户目录（不是全机可读目录）里，且**永远不进日志、不进协议**。

#ifndef NYCDESK_UNLOCK_AUTO_UNLOCK_WIN_HPP_
#define NYCDESK_UNLOCK_AUTO_UNLOCK_WIN_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/auto_unlock.hpp"
#include "nycdesk/unlock/auto_unlock.hpp"

namespace nycdesk {
namespace unlock {

// 默认落盘位置：%LOCALAPPDATA%\NYCDesk\auto-unlock.dat。
// 取不到 %LOCALAPPDATA% 时返回空串（调用方据此报「找不到用户目录」，不猜一个路径）。
std::string DefaultAutoUnlockPath();

// 「连续失败预算用满」的旁路标记：与凭据同目录的 auto-unlock.stale（空文件，存在即事实）。
//
// 为什么是旁路文件而不是凭据里的一个位：凭据由设置页（ctl）与宿主**两处**读改写，
// 把这个由宿主高频更新的状态写进同一个文件，读到旧快照再写回就会把用户的开关翻回去 ——
// 那是一个只在「用户点开关的同时恰好有一次自动尝试」才出现、事后无法解释的 bug。
// 标记只由宿主写（用满/换到新凭据时删），设置页只读，`auto-unlock forget` 顺带删掉。
//
// 路径都从凭据路径派生（单测因此只需要一个临时目录；默认参数 = 默认凭据路径）：
// 两个文件必须永远落在同一个目录，否则「forget 删了凭据、标记留在旧目录」会让提示一直挂着。
std::string AutoUnlockStalePathFor(const std::string& credential_path);
bool AutoUnlockMarkedStale(const std::string& credential_path = std::string());
void MarkAutoUnlockStale(bool stale, const std::string& credential_path = std::string());

// 「清除已学密码」：删掉凭据与标记，**并把这个动作留成幂等**（两个文件都不存在也算成功）。
// 为什么必须有这条：改过 Windows 口令之后 learned 闸门永久关闭、手动解锁也不会覆盖旧密文，
// 此前唯一的补救是手工去 %LOCALAPPDATA% 删文件。删完之后「下次手动解锁才重新学」由
// 既有学习闸门（enabled && !learned）负责，本函数不碰开关位。
Status ForgetStoredAutoUnlock(std::string* detail,
                              const std::string& credential_path = std::string());

// 读凭据文件。文件不存在 = NotFound（"从未开启过"，不是失败）；格式坏 = InvalidArgument；
// 权限/IO 各自成型。detail 一定是给用户看的那个原因，不含密文。
Status LoadAutoUnlockCredential(const std::string& path, AutoUnlockCredential* out,
                                std::string* detail);
// 写凭据文件：建父目录 → 同目录临时文件 → MoveFileEx 原子替换。
// 不用「直接覆盖原文件」：写到一半断电/被杀会留下一个既解不开也读不出的文件。
Status SaveAutoUnlockCredential(const std::string& path, const AutoUnlockCredential& credential,
                                std::string* detail);

// DPAPI 机器域加解密（固定 entropy，防止别的程序拿同一份 DPAPI 材料直接解）。
// password 是本进程内的明文；返回后本函数不回显、不记录它。
Status ProtectAutoUnlockSecret(const std::string& password, std::vector<std::uint8_t>* blob,
                               std::string* detail);
// 解出来的明文写进 *password，调用方**负责清零**（用 unlock::ZeroizeString）。
Status UnprotectAutoUnlockSecret(ByteSpan blob, std::string* password, std::string* detail);

// —— 下面三条是「读/解密/学习」的**整套动作**，宿主壳只做一次转发 ——
//
// 为什么动作放在解锁库而不是 win_media：平台目录的 LOC 预算只该留给 OS 调用；而这三条
// 是「读哪个文件、按什么格式解释、什么时候才该写」的业务判断，与 ctl 共用同一份。
// 拆到壳里各写一遍，表现是设置页与宿主对「已学习」的理解分叉。

// 凭据文件 → 会话层需要的三个维度 + 修订号。文件不存在/坏掉都按「关着」报，
// 原因写进 *detail（可空）。
session::AutoUnlockState QueryStoredAutoUnlockState(bool service_available, std::string* detail);
// 读出**可用**的明文口令（enabled && learned 且 DPAPI 解开）。
// NotFound = 没有可用凭据（没开/没学/密文坏）；返回 Ok 时调用方负责 ZeroizeString。
Status LoadStoredAutoUnlockPassword(std::string* password, std::string* detail);
// 一次成功的远程解锁之后：只有「开着且还没学到」才会加密写盘；关着/已学过返回 Ok。
// *learned = 这一次**真的写入了新凭据**（宿主据此把连续失败预算归零、清掉 stale 标记）：
// 「关着/已学过」与「刚学会」都返回 Ok，只靠 Status 分不出这两种，而预算清零只该在后者发生。
Status LearnAutoUnlockPasswordToStore(const std::string& password, std::string* detail,
                                      bool* learned);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_AUTO_UNLOCK_WIN_HPP_
