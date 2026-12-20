// 宿主侧的管道客户端 + 服务端请求处理器。
//
// 为什么宿主侧要有「结论分类」而不是直接回 Status：宿主对这三类失败的反应完全不同，
// 混成一个值就会出现 NYCD-34 那种病（把「身份不对」洗成「连接超时」）。
//   * ServiceUnavailable：服务没装、没起、会话不对 → 未锁屏时可以降级到直连 WinInput；
//   * AuthenticationFailed：密钥不一致 → **绝不重试**，它在锁屏路径上意味着「这条通道
//     不可信」，继续重试只会把错误无限推后；
//   * Rejected：服务明确拒绝（桌面不可用/注入失败）→ 如实上报，不重试。
//
// 传输层用一个极小的接口隔开：Windows 侧是命名管道，单测里是内存假管道。这样
// 「错 key 必拒」「重放必拒」「不可达即降级」都能在没有服务的机器上跑。

#ifndef NYCDESK_UNLOCK_CLIENT_HPP_
#define NYCDESK_UNLOCK_CLIENT_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/session_control.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace unlock {

class PipeTransport {
 public:
  virtual ~PipeTransport() = default;
  // 连接目标。NotFound = 服务/会话不存在（可降级），其余按传输故障计。
  virtual Status Connect(std::uint32_t timeout_ms) = 0;
  // 一次请求-响应。实现必须按消息边界收发（管道字节流 + 本文件的帧长自描述）。
  virtual Status Exchange(ByteSpan request, std::vector<std::uint8_t>* response,
                          std::uint32_t timeout_ms) = 0;
  virtual void Close() = 0;
};

enum class ClientOutcome {
  Ok,
  ServiceUnavailable,
  AuthenticationFailed,
  Rejected,
  TransportError,
  BadResponse,
};

struct ClientResult {
  ClientOutcome outcome{ClientOutcome::TransportError};
  Status status{Status::IoError};
  AckStatus ack{AckStatus::Ok};
  std::string detail;
  // 仅 Caps()：服务能力位（kServiceCaps）。失败时保持 0。
  std::uint32_t caps{0};

  // 只有「服务暂时不可达」与「链路故障」值得重试；认证失败与明确拒绝**永不重试**。
  bool retryable() const noexcept {
    return outcome == ClientOutcome::ServiceUnavailable || outcome == ClientOutcome::TransportError;
  }
  // 未锁屏时可以降级到直连 WinInput 的情形：服务没装/没起。认证失败不在其中。
  bool degradable_to_local() const noexcept { return outcome == ClientOutcome::ServiceUnavailable; }
};

// 锁屏共享启动前的能力查询结论 → (状态, 失败分类, 给人看的一句)。**三种失败必须说三句话**：
//   ServiceUnavailable → 服务没装/没起，下一步是装或启；
//   Timeout            → 管道通了但没回包（服务忙），下一步是等一下重试；
//   其余 / 连上了但没有 kCapsLockScreenShare → 才谈「组件过旧、重装」。
// 混成一句的后果是具体的：把「服务停着」说成「组件过旧」，用户会白重装一遍服务；
// 把「忙」说成「过旧」更直接误导。判据抽成纯函数是因为这段只在真锁屏时才走，
// 不抽出来就只能靠真机锁屏才能发现它写错了。
//
// 分类单独输出（而不是让调用方从 Status 反推）：NotSupported 同时装着「不可达」与
// 「过旧」，反推必然要再看一次 result.outcome —— 那等于把同一条判据写两遍。
Status ClassifyLockShareCaps(const ClientResult& result, std::uint32_t bits,
                             session::LockShareFailure* failure, std::string* detail);

class UnlockClient {
 public:
  UnlockClient(PipeTransport* transport, const HmacKey& key);
  UnlockClient(const UnlockClient&) = delete;
  UnlockClient& operator=(const UnlockClient&) = delete;

  ClientResult Ping(std::uint32_t timeout_ms = 1000);
  ClientResult InjectKey(const KeyEvent& event, std::uint32_t timeout_ms = 1000);
  ClientResult InjectMouse(const MouseEvent& event, std::uint32_t timeout_ms = 1000);
  // 远程解锁。timeout 覆盖「服务起助手进程 + 输入口令 + 等解锁结果」，必须比单条注入宽。
  // password 由本函数自己清零其内部拷贝；调用方的字符串由调用方负责清零。
  ClientResult Unlock(const std::string& password, std::uint32_t timeout_ms = 15000);

  // 锁屏画面共享：服务端建共享段/事件并投放助手。成功时 result.detail 是 16 位令牌，
  // 宿主据此打开 Global\NYCDeskLock-<token>-* 对象。Stop 是幂等收尾，失败不重试。
  ClientResult StartLockScreen(const LockScreenStart& target, std::uint32_t timeout_ms = 8000);
  ClientResult StopLockScreen(std::uint32_t timeout_ms = 2000);

  // 服务能力（见 kServiceCaps）。**旧服务不认识这条请求，会在解码处直接断链**，
  // 所以它同时是「这台服务是不是当前构建」的判据。成功时 *caps 有效。
  ClientResult Caps(std::uint32_t* caps, std::uint32_t timeout_ms = 2000);

  std::uint64_t next_seq() const noexcept { return seq_ + 1; }

 private:
  // 握手：先让服务端证明它持有会话密钥，再用派生出来的密钥封帧。失败时**没有任何请求
  // 被发出**（口令尤其不能）。Send 在第一次 Exchange 之前自动调用它。
  ClientResult Handshake(std::uint32_t timeout_ms);
  // 序号由 Send 在握手之后分配（线上的第一帧是握手），所以这里收指针。
  ClientResult Send(Request* request, Kind expected_response, std::uint32_t timeout_ms);

  PipeTransport* transport_;
  HmacKey key_;
  // 握手之后所有帧都用它（由密钥 + 两个 nonce 派生）。握手前它是全零，且不会被用到。
  HmacKey session_key_;
  bool handshaken_{false};
  std::uint64_t seq_{0};
};

// 服务端：把一条已收到的帧变成一帧响应。**编码/解码都在这里做**，调用方只负责读写字节。
// 返回非 Ok 表示这条连接已经不可继续（解码层拒绝或写响应失败），调用方应断开。
class RequestHandler {
 public:
  class Sink {
   public:
    virtual ~Sink() = default;
    // 切换到当前活动输入桌面。stage 1 只做 SetThreadDesktop（未锁屏时等价于默认桌面）。
    virtual Status SwitchToActiveDesktop(std::string* detail) = 0;
    virtual Status InjectKey(const KeyEvent& event, std::string* detail) = 0;
    virtual Status InjectMouse(const MouseEvent& event, std::string* detail) = 0;
    // 解锁：把口令交给**目标会话**里的助手进程并等它的结论。
    // 约定：实现**不得**保留口令副本，返回前自己处理掉（服务层已保证传进来的是唯一副本）。
    virtual UnlockOutcome Unlock(const std::string& password, std::string* detail) = 0;
    // 锁屏画面共享（功能 2）。默认 NotSupported：非 Windows / 未编入这条能力时如实回错，
    // 调用方据此把画面降级为「不可共享」，而不是假装起了一条永远没有帧的通道。
    virtual Status StartLockScreen(const LockScreenStart& /*target*/, std::string* /*token*/,
                                   std::string* /*detail*/) {
      return Status::NotSupported;
    }
    virtual Status StopLockScreen(std::string* /*detail*/) { return Status::NotSupported; }
    // 连接结束（宿主断开/服务停止）时清掉这条连接持有的共享对象与助手进程。
    virtual void Shutdown() {}
  };

  RequestHandler(Sink* sink, const HmacKey& key);

  // 处理一条帧。任何拒绝都回一帧带状态码的响应（不返回细节给对端，只记本地日志由调用方做）。
  Status Handle(ByteSpan frame, std::vector<std::uint8_t>* response);

  std::uint64_t applied() const noexcept { return applied_; }
  std::uint64_t rejected() const noexcept { return rejected_; }
  // 处理过多少次解锁请求（只计数，不保留口令）。
  std::uint64_t unlock_attempts() const noexcept { return unlock_attempts_; }
  UnlockOutcome last_unlock_outcome() const noexcept { return last_unlock_outcome_; }
  bool mac_failed() const noexcept { return mac_failed_; }
  // 这条连接是否已经完成握手。**没握手之前任何请求都不执行**（见 Handle）。
  bool handshaken() const noexcept { return handshaken_; }
  // 最近一次「宿主报的 mods 与本端记录不一致」的事件（诊断用，不影响注入）。
  bool modifier_mismatch() const noexcept { return modifier_mismatch_; }

 private:
  Status HandleHello(ByteSpan frame, std::vector<std::uint8_t>* response);

  Sink* sink_;
  HmacKey key_;
  HmacKey session_key_;
  bool handshaken_{false};
  ReplayGuard replay_;
  ModifierLatch mods_;
  std::uint64_t applied_{0};
  std::uint64_t rejected_{0};
  std::uint64_t unlock_attempts_{0};
  UnlockOutcome last_unlock_outcome_{UnlockOutcome::Failed};
  bool mac_failed_{false};
  bool modifier_mismatch_{false};
};

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_CLIENT_HPP_
