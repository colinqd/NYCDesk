// 被控端的本地设置：目前只有一项 —— 用户自设的配对码。
//
// 为什么需要落盘：随机码是服务器每次注册新发的，重连一次就换一个，用户每次都得去被控端
// 控制台读一遍。用户要的是「自己定一个，一直用，直到自己改」—— 那就必须有一处**不属于
// 服务器**的持久存储，而且它跨重启还在。
//
// 放在哪：与设备身份同一个应用私有目录（Windows `%LOCALAPPDATA%\\NYCDesk\\`，
// Linux `$XDG_CONFIG_HOME/nycdesk/` 或 `~/.config/nycdesk/`）下的 `host-settings.json`。
// 路径由调用方给：平台层的 `platform::DefaultAppDataDirectory()`（要读环境变量，common 不碰平台头）
// + 文件名；本模块只接受**显式路径**，空串 = 无法持久化，由调用方如实告警。
// 写入走 crypto::WriteFileAtomically：Windows 显式 DACL（仅本用户 + SYSTEM + 管理员只读，
// 且禁止继承父目录 ACE），Linux 0600。**长期有效的配对码就是一份长期凭证**，不能是
// Everyone 可读的普通文件；仓库里、exe 同目录、共享目录都不允许放。
//
// 为什么绑定「退出时大声说」而不是静默降级：这张文件读不出来时唯一能继续的行为是退回
// 随机码，而那会让用户以为自设码还在生效（主控端输旧码 → 永远 PAIR_CODE_INVALID）。
// 所以调用方必须把 HostSettingsResult::error 打给用户看，本模块只负责如实报告。
//
// 边界：这里**只**存用户设过的码。不存服务器地址、不存会话凭据、不存 pin ——
// 那些各有归属（endpoint config / TOFU store / pin manifest），混在一起会让
// 「哪些文件泄漏了会怎样」变成一道没有答案的题。

#ifndef NYCDESK_HOST_SETTINGS_HPP_
#define NYCDESK_HOST_SETTINGS_HPP_

#include <string>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace host {

struct HostSettings {
  // 空 = 没设过自设码（沿用服务端随机码，与 rev 16 的老行为一致）。
  std::string pair_code;
};

enum class HostSettingsLoad {
  kMissing,     // 文件不存在：没设过，老行为
  kLoaded,      // 读到了自设码
  kUnreadable,  // 文件在但读不出来 / JSON 坏了 / 码格式不合法：调用方必须大声提示
};

struct HostSettingsResult {
  HostSettingsLoad status{HostSettingsLoad::kMissing};
  HostSettings settings{};
  // kUnreadable 的人读原因。刻意不含任何码值：这条信息会进日志与终端，
  // 把凭证写进错误信息等于给它换了个位置泄漏。
  std::string error;
};

// 读设置。path 为空 = 拿不到私有目录 → kUnreadable（调用方要大声告警后走随机码）。
HostSettingsResult LoadHostSettings(const std::string& path);

// 原子写回（含收窄权限）。文件所在目录不存在时会创建。
Status SaveHostSettings(const std::string& path, const HostSettings& settings);

// 清除自设码（回到随机码）。文件不存在视为成功。
Status ClearHostSettings(const std::string& path);

// 自设码格式：6 位十进制数字。
//
// 为什么与服务器 registry.PairCodeDigits 同为 6：主控端的配对码输入框（Android 与桌面壳）
// 与 SRP 口令都按 6 位设计。服务端放长只会产出用户**打不进去**的码 —— 那不是更安全，
// 是永远连不上。改这个数字必须三端同时改，并写进协议 rev 说明。
bool ValidPresetPairCode(const std::string& code);

}  // namespace host
}  // namespace nycdesk

#endif  // NYCDESK_HOST_SETTINGS_HPP_
