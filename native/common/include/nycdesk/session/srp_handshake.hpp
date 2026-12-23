// E2：会话层 SRP-6a 配对（配对码 → 口令）。
//
// 分工：本文件只做「协议消息 ↔ crypto::srp6a 状态机」的翻译与线序编排。
//   * SrpHostHandshake / SrpClientHandshake：纯状态机，不碰 socket，单测直接驱动；
//   * RunHostHandshake / RunClientHandshake：在 Channel 上跑四次单程消息（hello →
//     auth_challenge → auth_response → start），超时用注入的 Clock，不 sleep 死等。
//
// 线序为什么把 A 放在 hello 里：SRP-6a 必须客户端先交 A，服务端才算得出 B；
// 而 auth_challenge 的方向是 server_to_client，把 A 硬塞进去等于再定义一套语义。
// 口令/验证子永远不出本进程；线上只走 A/B/M1/M2 与 salt。
//
// 反重放（当前范围）：`SrpHostHandshake::replay_` 是实例成员，`RunHostHandshake` 每次连接
// 新建实例，所以窗口只在同一握手内生效；同一握手内第二份 hello 已由 `hello_seen_` 拒绝。
// 跨会话 nonce 去重尚未接线（NYCD-349 S-19），别把这里的 ReplayWindow 当成跨会话防护。

#ifndef NYCDESK_SESSION_SRP_HANDSHAKE_HPP_
#define NYCDESK_SESSION_SRP_HANDSHAKE_HPP_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/replay_window.hpp"
#include "nycdesk/crypto/srp6a.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace session {

// 线上常量：三端（C++ host/client、未来的其他实现）必须用同一组字符串。
inline constexpr const char* kSrpMethod = "srp6a";
inline constexpr const char* kSrpGroup = "rfc5054-2048";
// SRP 的 I:P 只做域分离，不是账号体系；口令才是配对码的**规范形式**
// （NormalizePairCode：去空格/连字符、转大写；见 nycdesk/common/pair_code.hpp）。
// SRP 运算本身与码长无关（口令是任意长字符串），所以 6 位旧码与 8 位新码走的是同一条路径。
inline constexpr const char* kSrpUsername = "nycdesk";
// 单次握手的总预算**不在这里**：它是会话建立预算的三分之一（SessionBudget::auth_ms，
// 见 session_budget.hpp）。曾经这里有个写死的 10000，于是慢机器上打洞多吃两秒之后，
// 配对必然报 SRP_TIMEOUT（NYCD-250）。

enum class SrpOutcome : std::uint8_t {
  Ok = 0,
  AuthFailed = 1,      // M1/M2 不匹配：配对码错
  ReplayRejected = 2,  // nonce 重复/过旧
  ProtocolError = 3,   // 缺字段、方法/组不符
  Timeout = 4,
  ChannelClosed = 5,
  // 建链阶段的身份失败（TLS 握手内 SPKI pin 不符）。**必须与 Timeout 分开**：
  // 不然一次证书不匹配会在 10s 后表现为"SRP 超时"，把真实原因彻底埋掉。
  PinMismatch = 6,
  // 建链阶段对端只发了叶子、没有中间 CA。与 PinMismatch 分开报：一个是"连错了服务端"，
  // 一个是"服务端换了 pin 口径但证书没带链"，处置动作不同。
  ChainIncomplete = 7,
  // 手里**有**配对码，握手期间却先收到了一条业务消息（视频/统计）。
  //
  // 从 NotRequired 改名而来（R-12）。旧名字对应的是"对端没开 --require-code，放行吧"，
  // 而在有码的前提下这个结论没有任何正当来源：要求配对的宿主在握手完成前一条业务消息都
  // 不发（host_runner 的顺序：先 RunHostHandshake，再想视频/输入），所以先到的业务帧只有一个
  // 解释——对面不是那台在等配对的被控端。无 pin 时身份只剩 SRP，中间人抢先回一帧任意 JSON
  // 就能把这次会话降级成"不需要认证"。没码的会话根本不进 RunClientHandshake（见 SrpRequired），
  // 所以这条判据不会误伤"旧宿主不要求配对"那条路。
  //
  // 与 Timeout 分开（"没等到" ≠ "来的是别的东西"），也与 AuthFailed 分开（对端没有明确拒绝，
  // 是本次连接无法确认身份）；失败码仍是 AUTH_FAILED，日志里的名字是 SRP_DOWNGRADE，
  // 与 Android 主控端的 `AUTH_FAILED …（SRP_DOWNGRADE）` 同一个标记。
  AuthDowngrade = 8,
};

const char* SrpOutcomeName(SrpOutcome outcome) noexcept;

// 失败时写进日志与事件审计的**错误码**（与线缆上的 `error.code` 不是一回事：
// 那一条只在真的 M1/M2 不匹配时才发 AUTH_FAILED）。
//
// 为什么必须分档（2026-12-09，NYCD-201）：以前只分「超时」与「其它」，于是
//   * 客户端在 TOFU 确认框上停住、超时后关链 → 宿主印 AUTH_FAILED；
//   * 缺字段/组不符 → 也就是 AUTH_FAILED。
// 排障的人（包括 Captain 与我）据此去查配对码，而真因是「对端关链」或「协议错误」。
// 一次真实的误诊就发生在这条日志上：模拟机连不上被读成「码不对」，实际是 TOFU 没点。
const char* SrpFailureCode(SrpOutcome outcome) noexcept;

// 被控端（服务端）状态机：Begin 生成 salt/b/B；OnClientHello 校验并出挑战；
// OnAuthResponse 校验 M1 并出 M2。所有失败都通过返回值表达，不抛异常。
class SrpHostHandshake {
 public:
  SrpHostHandshake() = default;
  SrpHostHandshake(const SrpHostHandshake&) = delete;
  SrpHostHandshake& operator=(const SrpHostHandshake&) = delete;
  ~SrpHostHandshake();

  Status Begin(std::string_view code);
  // 成功时填充挑战（method/salt/iterations/group/server_B）。replayed=true 表示 nonce 重复。
  Status OnClientHello(const protocol::Hello& hello, protocol::AuthChallenge* challenge, bool* replayed);
  // 成功且 auth_ok=true 时填充 start（含 proof_m2）；auth_ok=false 表示配对码不匹配。
  Status OnAuthResponse(const protocol::AuthResponse& response, protocol::Start* start, bool* auth_ok);
  // schema_rev 7：把「本端采集是否画了光标」写进 Start 上报给主控端。
  // 由 host_runner 在 Init 之后填（它会问 CaptureBackend::cursor_baked()）；
  // 不填 = false = 「不画/不确定」，主控端据此不隐藏本地光标（失败安全）。
  void SetCursorBaked(bool baked) noexcept { cursor_baked_ = baked; }
  // schema_rev 10：把被控端自己枚举到的屏表写进 START 一并回报。
  // 为什么由 host_runner 填而不是握手层自己枚举：枚举属于平台层，会话层不认识也不该认识；
  // 握手层只负责把上层给的事实原样放进消息。
  void SetDisplays(std::vector<protocol::Display> displays) { displays_ = std::move(displays); }

 private:
  std::string code_;
  crypto::SrpConfig config_{};
  crypto::SrpServerHello server_hello_{};
  crypto::ReplayWindow replay_{};
  void* state_{nullptr};
  std::uint8_t client_A_[256]{};
  std::uint16_t client_A_len_{0};
  std::uint64_t client_nonce_{0};
  std::vector<std::uint8_t> client_nonce_bytes_;
  bool hello_seen_{false};
  bool cursor_baked_{false};
  std::vector<protocol::Display> displays_{};
};

// 主控端（客户端）状态机：Begin 出 hello（含 A/nonce）；OnAuthChallenge 校验 B 并算 M1；
// OnStart 校验 M2。只有验过 M2 才算配对成功（防止假宿主只收不证）。
class SrpClientHandshake {
 public:
  explicit SrpClientHandshake(std::string_view code);
  SrpClientHandshake(const SrpClientHandshake&) = delete;
  SrpClientHandshake& operator=(const SrpClientHandshake&) = delete;
  ~SrpClientHandshake();

  Status Begin(protocol::Hello* hello);
  Status OnAuthChallenge(const protocol::AuthChallenge& challenge, protocol::AuthResponse* response);
  Status OnStart(const protocol::Start& start, bool* auth_ok);

  std::uint64_t nonce() const noexcept { return nonce_; }

 private:
  std::string code_;
  crypto::SrpConfig config_{};
  crypto::SrpClientHello client_hello_{};
  void* state_{nullptr};
  std::uint64_t nonce_{0};
};

// 在已建立的通道上跑一遍四次握手；成功时输出对端 device_id（可空）。
// 失败时（AuthFailed 等）由调用方打印 srp_failed/AUTH_FAILED，不在本层打日志。
//
// client_spoke 非空时回填「握手期间有没有收到过对端任何一条消息」。直连的探测是一次
// 只看证书的 TLS 握手就关，宿主收到 ChannelClosed 但一条消息都没见到 —— 那不是认证失败，
// 是客户端在认证前离开（NYCD-202）。判定必须在这里给，因为「关链」与「关链且没说话」
// 只有读循环这一层分得开。
SrpOutcome RunHostHandshake(transport::Channel& channel, Clock& clock, std::string_view code,
                            std::uint32_t timeout_ms, std::string* client_device_id,
                            bool cursor_baked = false,
                            std::vector<protocol::Display> displays = {},
                            bool* client_spoke = nullptr);

// 主控端：等通道 Open → hello → 挑战 → M1 → 验 M2。成功后通道可直接进入业务消息。
//
// 调用方必须先用 SrpRequired 判过：没码的会话一条 SRP 消息都不发（身份由 TLS pin 认）。
SrpOutcome RunClientHandshake(transport::Channel& channel, Clock& clock, std::string_view code,
                              std::uint32_t timeout_ms);

// 这次会话该不该跑 SRP：只有手里有码才跑。
//
// 为什么单独一个函数：这条判据原先在 client_runner 里写了两遍、client CLI 里又写一遍。
// R-12 之后它承担的是一条安全边界——**没码的会话从不进 RunClientHandshake**，所以"对端先发
// 业务帧"在没码时不会走到任何降级判断；有码时那一位就是"这次会话的身份从哪来"。三处各写一次
// 的代价不是重复本身，而是将来有人在其中一处加了例外（比如"降级一次试试"），另外两处不会红。
bool SrpRequired(std::string_view code) noexcept;

// 握手失败的统一收尾：打印 srp_failed、写 auth.failed 事件、关通道，返回应向上抛的 Status。
//
// 为什么抽出来：host 与 client 原先各写一遍「Timeout→SRP_TIMEOUT / 其他→AUTH_FAILED +
// 打日志 + 关链路 + 换算 Status」这整段，两边只差一个 role 字符串。这种双份实现
// 最危险的不是重复本身，而是**改一边忘另一边**——例如将来新增一种失败原因时，
// 只在 host 补了映射，client 会静默把新原因报成 AUTH_FAILED，排障时看到的原因就是错的。
//
// role 取值 "host" / "client"，只用于日志标注；不参与判定。
//
// transport 取值 "tls" / "tcp"，是这条链路**实际**的传输（由调用方按自己的 TLS 开关给），
// 同样只进日志。以前这里写死 "tcp"，TLS 会话配对失败时审计日志会谎报明文。
Status FailHandshake(transport::Channel& channel, SrpOutcome outcome, const char* role,
                     std::string_view transport, log::EventSink& event_sink);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SRP_HANDSHAKE_HPP_
