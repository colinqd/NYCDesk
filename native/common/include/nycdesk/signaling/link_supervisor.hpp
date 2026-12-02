// 信令注册的存活监护：心跳失败后**带退避重连并重新注册**，而不是停下来。
//
// 为什么需要这一层（P0，2026-12-02）：心跳线程原本「一次 RPC 失败就 break」，之后既不
// 重连也不重新注册，界面也不报错。注册记录在服务端 9s 后被 Sweep 删掉，于是这台机器
// 从所有主控端的视野里静默消失 —— 桌面端看起来一切正常（在抓屏、在听端口），
// 任何主控端都连不上，直到有人手动重启被控端。
//
// 心跳失败在这里是**预期事件**（Wi-Fi 漫游、NAT 重绑定、RTT 尖峰、服务端重启），
// 它的正确语义是「这条连接没了」，不是「这台机器下线了」。所以这里的失败路径只有
// 一个动作：退避 → 重建连接 → 重新注册 → 回到在线，直到成功。
//
// 分层：这一层不含 IO，也不睡眠。IO 由 Link 实现（宿主里包一层 signaling::Client），
// 时间由调用方的 Step(now_ms) 给。这样重连策略可以在单测里用假时钟钉住，
// 不必起 TLS、不必等真实秒数。
//
// 为什么退避参数不是协议常量：只有被控端用这张表，它不需要三端一致（不像心跳周期
// 与会话通道的 reconnect_backoff_ms）。写进 protocol.toml 会让「改一个端的重试节奏」
// 变成一次三端重新生成。

#ifndef NYCDESK_SIGNALING_LINK_SUPERVISOR_HPP_
#define NYCDESK_SIGNALING_LINK_SUPERVISOR_HPP_

#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace signaling {

enum class LinkState : std::uint8_t {
  Online = 0,        // 已注册，心跳正常
  Reconnecting = 1,  // 心跳失败，正在退避重连 / 重注册
  Stopped = 2,       // 监护已停止（宿主退出），终态
};

const char* LinkStateName(LinkState state) noexcept;

// Link 是监护需要的**最小**外部面。实现方负责真正的 TLS 与协议往返；
// 这一层只规定「一次连接的生命周期由谁驱动」。
class Link {
 public:
  virtual ~Link() = default;
  // 重建连接（TLS + 入站泵）。实现必须能在旧连接还在时被调用（内部先拆旧的）。
  virtual Status Connect() = 0;
  // 在已建立的连接上注册（同一个 device_id 与配对码）。服务端对同一设备的重复注册
  // 是幂等的（registry.go 的 Register 注释），这是重连能自愈的前提。
  virtual Status Register() = 0;
  // 一次心跳往返。
  virtual Status Heartbeat() = 0;
  // 拆掉当前连接（不留半开 socket）。之后 Connect() 可以重建。
  virtual void Drop() = 0;
  // 最近一次失败的服务端业务错误码（PAIR_CODE_TAKEN 等），空 = 没有。
  virtual std::string LastErrorCode() const = 0;
};

// 退避抖动：实际等待 = base ± base*percent/100。percent=0 关闭抖动（测试与确定性场景）。
// 默认实现按 steady_clock + 线程 id 播种的 xorshift，不引第三方随机源。
std::uint32_t DefaultJitter(std::uint32_t base_ms, std::uint32_t percent);

struct SupervisorConfig {
  std::uint32_t heartbeat_ms{3000};
  // 首次重试 1s，之后逐次 ×2，封顶 30s。上限取 30s 的理由：服务端窗口已经是 30s，
  // 再长的等待只会让「网络刚回来」的那段时间白等；而 1s 起步保证一次瞬时抖动
  // 只让注册缺席一个多心跳周期。
  std::uint32_t backoff_first_ms{1000};
  std::uint32_t backoff_max_ms{30000};
  std::uint32_t jitter_percent{20};
  std::uint32_t (*jitter_fn)(std::uint32_t base_ms, std::uint32_t percent){nullptr};
};

// 一次状态快照：日志与界面都从它取值，不各自重算。
struct LinkSnapshot {
  LinkState state{LinkState::Online};
  // 连续失败次数（回到在线清零）。界面上的「第 N 次」就是它。
  std::uint32_t attempts{0};
  // 刚排定的等待时长；Online 时是距下次心跳的时长。
  std::uint32_t next_in_ms{0};
  // 最近一次失败的原因（Status）；没有失败过就是 Ok。
  Status last_status{Status::Ok};
  // 最近一次失败的服务端业务错误码（可能是空的：网络错误没有码）。
  std::string last_error_code;
};

class Observer {
 public:
  virtual ~Observer() = default;
  // 只在状态真的变化时调用（进入重连、重试次数变化、回到在线、停止）。
  virtual void OnLinkState(const LinkSnapshot& snapshot) = 0;
};

class LinkSupervisor {
 public:
  LinkSupervisor(Link* link, SupervisorConfig config);

  LinkSupervisor(const LinkSupervisor&) = delete;
  LinkSupervisor& operator=(const LinkSupervisor&) = delete;

  void SetObserver(Observer* observer) { observer_ = observer; }

  // 首次注册成功后由宿主调用：从这里开始按 heartbeat_ms 发心跳。
  void MarkOnline(std::uint64_t now_ms);

  // 驱动一次：到点就发心跳 / 重连，返回调用方「应该睡多久再调一次」。
  // 不做任何阻塞，返回值恒 >= 1（避免调用方忙转）。
  std::uint32_t Step(std::uint64_t now_ms);

  // 终态：之后 Step 不再做任何 IO，只返回固定节拍。
  void Stop();

  const LinkSnapshot& snapshot() const noexcept { return snapshot_; }

 private:
  void EnterReconnecting(std::uint64_t now_ms, Status status, std::string error_code);
  void NoteAttemptFailure(std::uint64_t now_ms, Status status, std::string error_code);
  void Publish();

  Link* link_;
  SupervisorConfig config_;
  Observer* observer_{nullptr};
  LinkSnapshot snapshot_{};
  std::uint64_t next_step_at_ms_{0};
};

// 让「睡多久」有确定性下界：0 会让宿主的心跳线程变成忙转。
inline constexpr std::uint32_t kMinStepMs = 10;

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_LINK_SUPERVISOR_HPP_
