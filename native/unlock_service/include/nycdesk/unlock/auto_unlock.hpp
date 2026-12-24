// 自动解锁（功能 2）的凭据文件：开关位 + 「已学习」位 + DPAPI 密文。
//
// 为什么本文件里看不到口令：这里只有格式。加解密在平台层（DPAPI 机器域，见
// auto_unlock_win.hpp），口令串在任何纯逻辑函数里都不落脚 —— 这条分层让「格式算错」
// 能在没有 Windows 的机器上被单测抓住，而「密文怎么产生」只有一份实现。
//
// 学习流程（用户 2026-12-19 定，设置页不出现密码框）：
//   1. 开关打开 = 待学习（enabled=true, learned=false）；
//   2. 下一次远程解锁走宿主注入路径时，宿主在**注入点**拿到用户手输的口令；
//   3. 只有解锁**成功**才把口令加密写进来（learned=true）；失败那次不写、缓冲清掉；
//   4. 开关关掉只把 enabled 置 false，密文保留 —— 重开不要求重学。
// 所以「learned 与密文同源」是格式层必须守住的不变量：两者不一致的文件一律拒绝，
// 绝不猜一个默认值（一个「learned=true + 空密文」的文件会让宿主拿空口令撞账户锁定策略）。

#ifndef NYCDESK_UNLOCK_AUTO_UNLOCK_HPP_
#define NYCDESK_UNLOCK_AUTO_UNLOCK_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace unlock {

// 文件版本：与本地 IPC 的 kProtocolVersion 无关（一个是落盘格式、一个是帧格式，
// 演进速度不同）。版本不符一律拒绝：凭据文件的迁移没有第二条路可走。
inline constexpr std::uint8_t kAutoUnlockFileVersion = 1;
inline constexpr std::size_t kAutoUnlockMagicBytes = 8;
inline constexpr std::string_view kAutoUnlockMagic = "NYCDAUL1";
// DPAPI 密文上限：口令 ≤256 字节 + DPAPI 的完整性数据。超过这个长度说明文件不是我们写的，
// 读的时候必须拒绝而不是申请一大块内存。
inline constexpr std::size_t kMaxAutoUnlockSecretBytes = 2048;
// 头部：magic(8) + version(1) + flags(1) + reserved(2) + secret_len(4)。
inline constexpr std::size_t kAutoUnlockHeaderBytes =
    kAutoUnlockMagicBytes + 8;

struct AutoUnlockCredential {
  // 用户是否打开了「锁屏时自动输入已存密码」。
  bool enabled{false};
  // 已经学到过口令（secret 非空）。enabled=false 时也可以为 true：关掉只停用。
  bool learned{false};
  // DPAPI 机器域密文（明文口令**不在**这里，也不在任何调用方可见的字符串里）。
  std::vector<std::uint8_t> secret;
};

// 编成落盘字节。任何自相矛盾的组合（learned 与 secret 不一致、超过上限）都返回
// InvalidArgument —— 宁可写不出去，也不写一个以后读不回来的文件。
Status EncodeAutoUnlockFile(const AutoUnlockCredential& credential,
                            std::vector<std::uint8_t>* out);
// 解码。magic/版本/flags/长度任何一处不符都返回 InvalidArgument（含空输入与尾随字节）。
Status DecodeAutoUnlockFile(ByteSpan in, AutoUnlockCredential* out);

// ctl `auto-unlock on/off` 要不要落盘（纯逻辑，NYCD-352 F-11）。
//
// 文件不存在且这次是关开关：盘上本来就是「关」，再写一份 enabled=false 的文件只会
// 制造一个「凭据文件存在」的假象（宿主/排障会以为用户开过这个功能）。
bool AutoUnlockShouldSave(bool loaded_found, bool apply, bool enabled, bool learned) noexcept;

// 学习闸门：只有「开关开着且还没学到」才允许把一次**成功后**捕获的口令写进来。
bool AutoUnlockLearningArmed(const AutoUnlockCredential& credential) noexcept;
// 把密文写进凭据并置 learned=true。未开闸或密文为空时返回 false 且不改任何字段。
bool AutoUnlockMarkLearned(AutoUnlockCredential* credential,
                           const std::vector<std::uint8_t>& secret) noexcept;

// ctl `auto-unlock status --json` 的唯一出处。available 是「此刻真能自动解锁」
// （助手服务在跑 + 有交互会话），与 enabled/learned 分开报：三个维度合成一个值，
// 界面就只能说「不可用」，而用户无法知道下一步该去开服务还是先做一次解锁学习。
//
// stale = 宿主已经用满连续失败预算（旁路标记文件的存在与否）。它**不是**凭据格式的一部分：
// 凭据由设置页与宿主两处写，把这个高频状态写进去会与「开关」抢同一个文件。
std::string AutoUnlockStatusJson(const AutoUnlockCredential& credential, bool available,
                                 const std::string& reason, bool stale);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_AUTO_UNLOCK_HPP_
