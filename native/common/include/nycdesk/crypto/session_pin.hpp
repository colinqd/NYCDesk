// 会话通道身份（pin）的取值规则：**manifest 是权威，pin_store 只是它的下级来源**。
//
// 背景（`docs/pin-manifest.md` §8、`docs/endpoint-config.md` §4.5）：信令身份钉中间 CA，
// 会话身份钉被控端那张自签叶子的 SPKI。两者的信任来源都是**签名 manifest**；
// 而 `crypto::pin_store` 是 P1-4 就落地的本地 TOFU 记录（一行 64 位 hex）。
//
// 这两者必须有一条谁说了算的规则，否则会出现两种都很难查的事故：
//
//   1. 运维在 manifest 里换了 `session_pins`，客户端却因为本机存着旧值而连不上——
//      现象是 `TLS_PIN_MISMATCH`，运维看着自己刚下发的值，怎么都对不上；
//   2. 攻击者改不动 manifest（它被签名保护），却可以改本机那行记录；
//      如果记录能压过 manifest，pin 的强度就退化成本机文件权限。
//
// 所以规则写死在这里，而不是散落到每个调用点：
//
//   * **manifest 给了 `session_pins` → 只用它**；pin_store 不参与判定，只在冲突时
//     报告一句（"本机记录与 manifest 不一致"是事件证据，不是否决权）。
//   * **manifest 没给 → 才读 pin_store**；没记录就明确失败（NotFound），
//     绝不"猜一个"或者"先连上再记录"：首连无防护不是 TOFU，是没有任何校验。
//
// 写入只发生在 manifest 没给值、且调用方**显式登记**的路径上（见 `RecordSessionPin`）。

#ifndef NYCDESK_CRYPTO_SESSION_PIN_HPP_
#define NYCDESK_CRYPTO_SESSION_PIN_HPP_

#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace crypto {

/// 本次会话 pin 的来源。
enum class SessionPinSource : std::uint8_t {
  /// 当前生效的签名 manifest 里的 `session_pins`（权威）。
  kManifest = 0,
  /// manifest 没给，用本机记录（必须先前显式登记过）。
  kStore = 1,
};

/// 取值结果。
struct SessionPinDecision {
  /// 一次握手允许的 pin 集合（轮换期可能多条）。非空是成功的前提。
  std::vector<std::string> pins;
  SessionPinSource source = SessionPinSource::kManifest;
  /// pin_store 里有记录但不在 manifest 的集合里。**只用于日志**：说明本机曾与另一张
  /// 证书说过话（换设备/换部署），不是否决权，也不会改变 pins。
  bool store_conflict = false;
};

/// 按「manifest 权威、pin_store 下级」的规则解析本次会话身份。
///
/// @param manifest_pins 当前生效 manifest 的 `session_pins`（可空 = manifest 没给）
/// @param store_path    本机记录路径（空 = 没有记录可读，此时 manifest 为空即 NotFound）
///
/// 返回值：
///   * Ok        → `*out` 填好（pins 非空）
///   * NotFound  → manifest 没给且本机没有记录：调用方必须报错，不许猜
///   * InvalidArgument → manifest_pins 里有一条不是 64 位 hex
///   * 其余       → 读盘失败（权限/IO），**不当成"没有记录"**：说不清的事不做兜底
Status ChooseSessionPin(const std::vector<std::string>& manifest_pins, const std::string& store_path,
                        SessionPinDecision* out);

/// 登记一条首次见到的会话 pin（只在 manifest 没给值时调用）。
///
/// 语义与 pin_store 一致：没有记录就写入（`*first_use = true`）；已有记录只比对，
/// **绝不覆盖**——`*matched = false` 表示本机记录与这条不一致，调用方必须按身份不符处理。
Status RecordSessionPin(const std::string& store_path, std::string_view observed_hex, bool* matched,
                        bool* first_use);

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_SESSION_PIN_HPP_
