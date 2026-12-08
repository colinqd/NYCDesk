// 「经信令服务器解析出被控端」的唯一实现：dial → lookup → 候选 → 登记 → connect → 中继票。
//
// 为什么要有这一层：这段流程原先只活在 `native/client/main.cpp` 的一个 lambda 里，
// 桌面主控（FFI）根本调不到它 —— 于是界面上写着「本端暂不支持信令」，而 CLI 早就能走。
// 把流程搬到这里之后，CLI 与 FFI 调的是同一份：两条各写一遍的握手路径迟早出现
// 「一条补了 pub_key、另一条忘了启动推送泵」这种只在断链后才暴露的问题。
//
// 分工：
//   * 本文件只回答「连哪、凭什么身份、走哪条路」，不跑会话（会话仍是 session::RunClient）；
//   * 打印与退出码留在薄壳里（CLI 的 stdout 是脚本契约，FFI 的日志进事件）；
//   * 协议消息一律走 signaling::Client 与生成物，本文件不拼 JSON。
//
// 平台依赖：DialSignaling 走平台 TLS，所以实现只进平台工程（与 signaling_client.cpp 同一条
// 理由，MinGW 单测不链接它）。纯判据在 bootstrap_outcome.hpp，那一份进 common。

#ifndef NYCDESK_SIGNALING_SESSION_BOOTSTRAP_HPP_
#define NYCDESK_SIGNALING_SESSION_BOOTSTRAP_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/signaling/bootstrap_outcome.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "nycdesk/transport/relay.hpp"

namespace nycdesk {
namespace signaling {

struct BootstrapRequest {
  std::string host;  // 信令服务器主机名/IP（不含端口）
  std::uint16_t port{0};
  std::string pair_code;
  // 信令服务器**中间 CA** 的 SPKI SHA-256（64 位 hex）。必填：没有它就没有服务端身份，
  // 而"连不上就不校验"是本项目明令禁止的降级。
  std::string spki_pin_sha256_hex;
  std::uint32_t dial_timeout_ms{5000};
  std::uint32_t relay_wait_ms{6000};
  // 强制中继（CLI 的 --via-relay）：候选只作兜底，不竞速。
  bool force_relay{false};
  // connect 只是告诉服务器"这次选了哪台"，它失败不挡直连。CLI 的既有行为就是继续，
  // 桌面主控没有第二条路可走，所以只有 CLI 打开这个位（默认关 = 失败即失败）。
  bool advisory_connect{false};
  // 设备身份目录；空 = 平台默认（%LOCALAPPDATA%\NYCDesk\identity 等）。
  std::string identity_dir;
  // 重连/换票：非空时**不**重新 lookup（配对码一次性已消费），沿用这两个身份。
  std::string device_id;
  std::string session_id;
  // 重连时的拨号目标（没有 lookup 就没有候选可挑，只能沿用上一次选中的那一条）。
  std::string endpoint_host;
  std::uint16_t endpoint_port{0};
};

struct BootstrapResult {
  Status status{Status::Ok};
  BootstrapStage stage{BootstrapStage::kNone};
  SignalingFailure failure{SignalingFailure::kNone};
  // 服务端明确给过的错误码（空 = 没给）。失败原因与"网络断了"是两回事，两者都要留。
  protocol::SignalingError server_error{};

  std::string device_id;
  std::string session_id;
  // 服务器在 connect_reply 里回的会话号（CLI 的 `signaling_connect session=` 一行用它）。
  std::string server_session_id;
  // 被控端会话证书的 SPKI（lookup_reply 原样回传）。空 = 旧被控端没上报，身份交给配对码。
  std::string session_pin;
  bool session_pin_from_lookup{false};
  std::vector<protocol::Display> displays;
  bool displays_known{false};

  // 最终要拨的地址：直连/打洞用候选，中继时是兜底值（真正拨的是中继地址）。
  std::string endpoint_host;
  std::uint16_t endpoint_port{0};

  bool relay{false};
  protocol::SignalingRelay relay_grant{};
  // 授权 → 接入参数的唯一转换（session/relay_grant.hpp）。relay 为真时 configured() 成立。
  transport::RelayEndpoint relay_endpoint{};
  // 服务器明确说过"我没有中继"：直连再失败时不要再申请一次（那只会再拿到同一个码）。
  bool relay_refused{false};
  // 申请中继那一步的 Status（回落到直连时 CLI 要打 status 名，此时服务端码可能是空的）。
  Status relay_status{Status::Ok};
  std::string transport_choice;  // "direct" / "relay"
  std::string candidate_kind;    // 竞速赢家的 kind（中继/强制中继时为空）
  std::vector<std::string> race_trace;
  std::uint64_t race_elapsed_ms{0};
  // 候选统计与本地网段视图：CLI 的 `transport_choice=` 一行要它们，界面不用。
  std::size_t candidates_total{0};
  std::size_t candidates_dialable{0};
  std::string local_view;

  // identity_present = 本机拿得到身份公钥；bound = 服务器接受了登记。两者分开，
  // 因为"没有身份"与"身份被拒"对用户是两件事（前者去查密钥目录，后者去看服务器日志）。
  bool identity_present{false};
  bool identity_bound{false};
  std::string identity_fingerprint;
  std::string identity_error;
  bool identity_changed{false};

  std::uint64_t lookup_ms{0};

  // 必须活到会话结束：打洞端点交换与 punch_offer 转推都走这条已按 pin 校验的连接。
  std::shared_ptr<Client> client;
};

// 解析一次。失败时 status 非 Ok，stage 指出卡在哪一跳，failure 给出面向用户的分类。
// 成功时 result->client 非空，调用方负责让它活到会话结束。
Status ResolveViaSignaling(const BootstrapRequest& request, BootstrapResult* result);

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_SESSION_BOOTSTRAP_HPP_
