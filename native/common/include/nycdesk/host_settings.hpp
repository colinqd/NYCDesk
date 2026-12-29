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
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace host {

struct HostSettings {
  // 空 = 没设过自设码；否则已经是 NormalizePairCode 的规范形式（读进来时就转好了）。
  std::string pair_code;
  // 自定义隐私画面（schema_rev 38，NYCD-463）：被控端本地配置的遮罩文本与图片路径
  // （PNG/JPG）。空 = 未配置（隐私屏默认纯黑、无文字）。只读本地文件，不做网络拉取。
  std::string privacy_text{};
  std::string privacy_image{};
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

// 自设码能不能用：规范化后是 8 位字母数字，或 6 位纯数字（旧码，迁移期继续受理）。
//
// 判据与取值向量都在 nycdesk/common/pair_code.hpp 与 tests/fixtures/paircode_vectors.json，
// 与服务器 registry.NormalizePairCode 是**同一套**——三端对"什么算同一个码"的答案必须
// 逐字节相同，否则用户看到的是"码明明对、配对失败"。
//
// 入参允许带空格/连字符/小写（用户在命令行或输入框里就是这么打的）；落盘与上 wire 之前
// 一律换成 NormalizePairCode 的规范形式。
bool ValidPresetPairCode(std::string_view code);

}  // namespace host
}  // namespace nycdesk

#endif  // NYCDESK_HOST_SETTINGS_HPP_
