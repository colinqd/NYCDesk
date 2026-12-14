// NYCDesk common 状态码：整个 native 层唯一的错误枚举。
//
// 纪律：不抛异常表达「可预期的失败」（初始化失败、超时、找不到），异常只留给不变量破坏。
// 这样平台层、测试、状态机对失败路径的写法完全一致。

#ifndef NYCDESK_COMMON_STATUS_HPP_
#define NYCDESK_COMMON_STATUS_HPP_

#include <cstdint>

namespace nycdesk {

enum class Status : std::uint8_t {
  Ok = 0,
  InvalidArgument = 1,
  NotSupported = 2,
  NotFound = 3,
  Timeout = 4,
  IoError = 5,
  Internal = 6,
  // 资源暂时不可用，**稍后重试可能成功**（例如发送队列满）。
  // 与 IoError 的区别是语义，不是严重程度：IoError = 链路坏了，Busy = 链路好但这一侧没缓冲了。
  // 调用方对 Busy 的正确反应是"稍后重发/丢弃低优先级消息"，对 IoError 是"断开重连"。
  // 放在末尾（= 7）是为了不动既有的 0..6，序列化/日志里旧值语义不变。
  Busy = 7,
  // 对端身份不符：TLS 握手内部比对 SPKI pin 失败。
  // 必须与 IoError 分开：IoError 该重连，pin 不符重连一万次也不会变对，而且用户看到的
  // 必须是「证书不匹配」而不是「连不上」——这两件事的排查方向完全相反。
  PinMismatch = 8,
  // 对端只发了叶子证书，没有把签发它的中间 CA 一起发出来。
  // 与 PinMismatch 分开：pin 不符是「连错了服务端」，链不完整是「服务端换了 pin 口径
  // 但证书文件没跟着带链」。后者重连也不会变好，且**绝不能**退化成比对叶子——
  // 那样一半客户端钉叶子、一半钉中间 CA，两边日志都写 pin 通过，是最难查的假绿。
  ChainIncomplete = 9,
  // 名字在，但当前用户没有权限（读、写、查属性都算）。**不是 NotFound**：
  // 把权限错报成「不存在」会让调用方从头重来（续传）或挑另一个名字（覆盖用户文件），
  // 而用户看到的是「文件不见了」这种与事实相反的提示（NYCD-86 的根因）。
  AccessDenied = 10,
  // 目标名字已经被占用。只在「不能覆盖」的语义里出现（落盘改名、建独占文件）：
  // 调用方应当换下一个候选名，或如实告诉用户重名——**绝不能**退回覆盖。
  AlreadyExists = 11,
  // 中继拒绝了这张票据（replay / superseded / expired）。
  // 必须与 IoError 分开：IoError 是链路抖动，换张票再连可能成功；票据被拒说明凭据这一侧
  // 出了问题，同一张票重试必然是 replay，而「换票重试」会把「凭据被拒」洗成「连接超时」
  // ——用户看到的就成了「请重试」（NYCD-34 的同一种病，只是换了个入口）。
  RelayTicketRejected = 12,
  // 同一份数据换一个卷（跨盘/跨设备）。只有 rename 会产生它，而调用方对它的正确反应是
  // 「复制后删源」，不是「重试」或「报一个泛化的 I/O 错」。schema_rev 31 的 file_move
  // 靠这一档决定 mode=CopyDelete；与 IoError 混在一起就只能猜。
  // 排在中继后（13）而不是 12：中继那一值已随 main 发布，枚举只追加不重排。
  CrossDevice = 13,
  // 磁盘空间不足。与 IoError 分开：用户能做的只有清理空间，重试无用。
  DiskFull = 14,
};

// 稳定的可读名（日志/报告用；不要拿它做逻辑判断）。
inline const char* StatusName(Status status) noexcept {
  switch (status) {
    case Status::Ok:
      return "Ok";
    case Status::InvalidArgument:
      return "InvalidArgument";
    case Status::NotSupported:
      return "NotSupported";
    case Status::NotFound:
      return "NotFound";
    case Status::Timeout:
      return "Timeout";
    case Status::IoError:
      return "IoError";
    case Status::Internal:
      return "Internal";
    case Status::Busy:
      return "Busy";
    case Status::PinMismatch:
      return "PinMismatch";
    case Status::ChainIncomplete:
      return "ChainIncomplete";
    case Status::AccessDenied:
      return "AccessDenied";
    case Status::AlreadyExists:
      return "AlreadyExists";
    case Status::RelayTicketRejected:
      return "RelayTicketRejected";
    case Status::CrossDevice:
      return "CrossDevice";
    case Status::DiskFull:
      return "DiskFull";
  }
  return "Unknown";
}

inline constexpr bool IsOk(Status status) noexcept { return status == Status::Ok; }

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_STATUS_HPP_
