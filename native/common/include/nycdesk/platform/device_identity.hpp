// 设备身份密钥对（平台无关的**契约**）：首次运行生成 ECDSA P-256 身份，之后跨进程稳定。
//
// 依据 `DOC/plan/NYCDesk-设备身份密钥设计-2026-11-26.md` §2/§3。三件事必须由实现做到：
//   1. 首次运行生成密钥对并落到**本用户私有**的位置（同机其他用户看不到、拿不走）；
//   2. 交出 DER X.509 SubjectPublicKeyInfo（P-256，91 字节）与它的 SHA-256 指纹；
//   3. 失败一律返回 kNotReady + 人读原因，**绝不**返回空密钥或占位串让调用方以为有身份。
//
// 为什么声明放在 common 而实现按平台各一份：这是「接口在 common、实现在平台」的同一条纪律
// （与 net.hpp / tls_provider.hpp 一样）。此前它只声明在 win_media 里，于是 Linux 宿主
// 只能「没有身份」，`--print-identity` 与信令注册都缺一条腿。
//
// 两个平台的**保护手段不同**，这一点必须如实写进文档而不是假装一致：
//   * Windows：CNG 用户密钥容器 + 导出策略 0（私钥不可导出）。私钥从不以文件形式存在。
//   * Linux：文件 `device.key`（0600，目录 0700），没有内核级的「不可导出」开关。
//     身份的安全边界就是「这个用户账号」——与 X11 会话的授权边界一致。

#ifndef NYCDESK_PLATFORM_DEVICE_IDENTITY_HPP_
#define NYCDESK_PLATFORM_DEVICE_IDENTITY_HPP_

#include <cstdint>
#include <string>
#include <vector>

namespace nycdesk {
namespace platform {

struct DeviceIdentity {
  // DER X.509 SubjectPublicKeyInfo；P-256 下固定 91 字节（30 59 ...）。
  std::vector<std::uint8_t> public_key_spki;
  // 小写 hex 64 字符（SHA-256 全长）。日志只准用 ShortFingerprint()。
  std::string fingerprint_sha256_hex;
  // 私钥所在位置的诊断名（Windows = CNG 容器名；Linux = 密钥文件路径）。
  std::string container_name;
  // 导出策略读回来的值。0 = 私钥不可导出（Windows 的真实判据）。
  // Linux 恒为 0：那里没有这个开关，用文件权限作边界（见文件头）。
  std::uint32_t export_policy{0};
};

enum class IdentityStatus {
  kLoaded,    // 身份已存在，且能读回公钥
  kCreated,   // 首次生成本机身份并已落盘
  kNotReady,  // 拿不到身份：权限/IO/平台故障，原因在 error
};

struct IdentityResult {
  IdentityStatus status{IdentityStatus::kNotReady};
  DeviceIdentity identity{};
  // 人读原因，**不含**任何密钥材料。
  std::string error;
};

// 本平台的默认身份目录：
//   Windows：%LOCALAPPDATA%\NYCDesk\identity（LOCALAPPDATA 缺失时返回空串）
//   Linux  ：$XDG_CONFIG_HOME/nycdesk/identity 或 ~/.config/nycdesk/identity
std::string DefaultIdentityDirectory();

// 由身份目录派生的「容器名」（Windows = CNG 容器名，Linux = 密钥文件路径）。
// 单独暴露是为了让"删掉身份模拟丢失"这类测试不必知道命名细节。
std::string ContainerNameForDirectory(const std::string& directory);

// 读取或生成身份。directory 为空时用 DefaultIdentityDirectory()。
IdentityResult LoadOrCreateDeviceIdentity(const std::string& directory);

// 删除该目录对应的身份（身份丢失/轮换的唯一合法入口）。
// 不做"重建"：删完之后下一次 LoadOrCreateDeviceIdentity 才会生成新身份。
bool DeleteDeviceIdentity(const std::string& directory, std::string* error);

// 由公钥指纹派生稳定设备标识：`<prefix>-<指纹前 16 hex>`。
// 为什么不另存 device_id：schema 里它的 doc 就是「设备稳定标识」，而公钥指纹天然稳定
// 且与身份同生共死——身份换了就是新设备，没有第三种状态。
std::string DeviceIdFromFingerprint(const std::string& prefix, const std::string& fingerprint_hex);

// 信令握手要用到的那三样东西：指纹、公钥、拿不到时的原因。
// client 与 host 的启动流程里都有一段完全相同的「读身份 → 填三个变量」样板，
// 差别只在之后怎么用，所以把读取这段收在这里，两边只负责解释结果。
struct HandshakeIdentity {
  std::string fingerprint_hex;
  std::vector<std::uint8_t> public_key_spki;
  // 空串 = 身份就位；非空 = 拿不到身份的原因（**不含**密钥材料）。
  std::string error;
};

// 读（或首建）本机身份，供信令 register/connect 使用。
HandshakeIdentity LoadHandshakeIdentity(const std::string& directory);

// 指纹前 8 字节（16 个 hex 字符）。日志、报告、界面只准用它。
std::string ShortFingerprint(const std::string& fingerprint_hex);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_DEVICE_IDENTITY_HPP_
