// 设备身份密钥对（Windows）：CNG ECDSA P-256 **持久密钥容器** + 不可导出策略。
//
// 依据 `DOC/plan/NYCDesk-设备身份密钥设计-2026-11-26.md` §2/§3，本文件只做三件事：
//   1. 首次运行生成密钥对并放进 CNG 的**用户密钥容器**（同机其他用户看不到、拿不走）；
//   2. 把导出策略设成 0（`NCRYPT_EXPORT_POLICY_PROPERTY`），私钥从此**不可导出**——
//      实测 `NCryptExportKey(BCRYPT_ECCPRIVATE_BLOB)` 返回 `0x80090029`（NTE_NOT_SUPPORTED）；
//   3. 交出 DER X.509 SubjectPublicKeyInfo（P-256，91 字节）与它的 SHA-256 指纹。
//
// 为什么私钥不在我们的目录里（设计稿写的是 `...\identity\device.key`）：
//   「私钥可导出到文件」与「导出策略 = 0」互斥——要落一份私钥进文件，就必须允许导出。
//   设计稿两条保护里真正起作用的是后者（导出策略），所以这里让私钥只存在于 CNG 容器中，
//   `--identity-dir` 退化为**容器命名空间**：容器名由该目录的规范化路径派生，
//   于是不同身份目录＝不同设备身份（单测可隔离），同一目录跨进程/重启稳定。
//   代价要如实记：debug 模式下无法把私钥拷到另一台机器做"以该身份重放"的取证——
//   这正是不可导出策略的定义，不是缺陷。
//
// 为什么没有本地元数据文件：容器就是唯一事实源。再落一份指纹到磁盘等于第二个判据，
// 两份判据迟早会给出不一致的答案（而这里的"不一致"意味着我们不知道该信哪个身份）。
//
// 失败语义：任何失败都返回 `IdentityStatus::kNotReady` + 人读原因，**绝不**返回空密钥或
// 占位串让调用方以为有身份。降级策略（不带 pub_key）由薄壳决定，见设计稿 §5。

#ifndef NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_
#define NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_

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
  // CNG 用户密钥容器名（诊断用；容器内的私钥不可导出）。
  std::string container_name;
  // 导出策略读回来的值。0 = 私钥不可导出。非 0 意味着这个容器不是本模块建的，
  // 调用方应据此把身份判为不可信（当前只影响 `--print-identity` 的输出）。
  std::uint32_t export_policy{0};
};

enum class IdentityStatus {
  kLoaded,    // 容器已存在，且能读回公钥
  kCreated,   // 首次生成本机身份并已 finalize 进容器
  kNotReady,  // 拿不到身份：CNG/权限/容器故障，原因在 error
};

struct IdentityResult {
  IdentityStatus status{IdentityStatus::kNotReady};
  DeviceIdentity identity{};
  // 人读原因，**不含**任何密钥材料。
  std::string error;
};

// %LOCALAPPDATA%\NYCDesk\identity（LOCALAPPDATA 缺失时返回空串）。
std::string DefaultIdentityDirectory();

// 由身份目录派生的 CNG 容器名（`NYCDesk.DeviceIdentity.<16 hex>`）。
// 单独暴露是为了让"删掉容器模拟身份丢失"这类测试不必知道命名细节。
std::string ContainerNameForDirectory(const std::string& directory);

// 读取或生成身份。directory 为空时用 DefaultIdentityDirectory()。
// 并发首建由容器创建本身的原子性兜住（NTE_EXISTS 时改为打开）。
IdentityResult LoadOrCreateDeviceIdentity(const std::string& directory);

// 删除该目录对应的密钥容器（身份丢失/轮换的唯一合法入口）。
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
// 平台没有身份实现时返回 error="当前平台没有设备身份实现"，与调用方原来的行为一致。
HandshakeIdentity LoadHandshakeIdentity(const std::string& directory);

// 指纹前 8 字节（16 个 hex 字符）。日志、报告、界面只准用它。
std::string ShortFingerprint(const std::string& fingerprint_hex);

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_DEVICE_IDENTITY_HPP_
