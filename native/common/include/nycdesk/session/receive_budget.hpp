// 会话接收时长预算的解析（纯配置，不碰会话运行时）。
//
// 为什么单独一个 TU 而不是塞进 client_runner.cpp：client_runner 一被链接进来就会
// 拖上平台层（transport::Dial、media::CreateVideoDecoder），而 common-mingw 这套
// 「只编 common + 测试」的构建里没有平台实现。预算解析本身是纯算术，单测只需要它，
// 不应该为了测一条配置规则把整个会话运行时拖进测试二进制。

#ifndef NYCDESK_SESSION_RECEIVE_BUDGET_HPP_
#define NYCDESK_SESSION_RECEIVE_BUDGET_HPP_

#include <cstdint>
#include <string>

namespace nycdesk {
namespace session {

// 显式配置的上限（24 小时）。见 ParseReceiveSecSetting 的理由。
constexpr int kMaxReceiveSec = 24 * 60 * 60;

// 没有显式设置接收时长时，常驻会话持续运行，直到用户断开或链路失败。
// UINT32_MAX 是内部「不限时」哨兵；运行器将它转换为 0ms 期限（不启用运行时长截止）。
constexpr std::uint32_t kUnlimitedReceiveSec = 0xFFFFFFFFu;

// 显式配置（>0）时按秒限时；未配置或配置无效时不限时。
// 连接/握手超时由 ClientConfig::timeout_ms 单独负责，不能再复用为会话寿命。
std::uint32_t ResolveReceiveSec(int configured_sec);

// 解析外部配置里的秒数（NYCDESK_RECEIVE_SEC）：只接受十进制正整数，
// 空串 / 非数字 / <=0 / 超过一天 一律返回 0（= 未配置，走默认）。
// 上限一天是防手滑：把「90 秒」写成「90000」（毫秒）时不会被当成 25 小时的会话。
int ParseReceiveSecSetting(const std::string& text);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_RECEIVE_BUDGET_HPP_
