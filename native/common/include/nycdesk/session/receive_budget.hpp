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

// 常驻会话的接收时长预算（秒）：显式配置（>0）优先，否则沿用整轮超时折算的整秒，
// 下限 1 秒。抽成纯函数是为了让「默认不变、配置生效」这条契约能被单测钉住——
// 它原本只能靠起一次桌面壳、盯 15 秒看会话会不会自己断才能验证。
std::uint32_t ResolveReceiveSec(int configured_sec, std::uint32_t timeout_ms);

// 解析外部配置里的秒数（NYCDESK_RECEIVE_SEC）：只接受十进制正整数，
// 空串 / 非数字 / <=0 / 超过一天 一律返回 0（= 未配置，走默认）。
// 上限一天是防手滑：把「90 秒」写成「90000」（毫秒）时不会被当成 25 小时的会话。
int ParseReceiveSecSetting(const std::string& text);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_RECEIVE_BUDGET_HPP_
