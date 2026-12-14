// Status → FFI 错误码的**唯一**映射表，外加「新增枚举值必须补映射」的编译期门禁。
//
// 为什么从 nycdesk_ffi.cpp 的匿名命名空间里搬出来（NYCD-87 的 P0）：
//   原来这张表是文件内的一个 switch，唯一能发现「Status 加了值、映射没跟上」的东西是
//   编译器的 -Wswitch。GCC/Clang 会因此报错，而 MSVC 的 /W4 **默认不打开**对应告警
//   （C4061 / C4062 是 off-by-default），于是同一条纪律只在 Linux 那一侧成立。
//   后果是实测过的：AccessDenied / AlreadyExists 随 NYCD-86 进 Status 之后，
//   Windows 构建一路绿，Linux 全目标构建直接红在 ToFfi。
//
// 搬成 constexpr 之后，覆盖性由下面的 static_assert 在**任何**编译器上强制；
// 单测（ffi_linux_smoke / ffi_smoke）再按同一张表逐值验一遍码值语义，两处都从这一个
// 事实源取值 —— 夹具与实现不会各写一份判据。

#ifndef NYCDESK_FFI_STATUS_HPP_
#define NYCDESK_FFI_STATUS_HPP_

#include <cstdint>
#include <limits>

#include "nycdesk/common/status.hpp"
#include "nycdesk_ffi.h"

namespace nycdesk {
namespace ffi {

// 映射缺失时的哨兵。故意**不是**任何合法 FFI 错误码：少写一个 case 时，GCC/Clang 先在
// -Wswitch 下红；没开这条告警的编译器上也会落到这里，被 static_assert / 单测抓住，
// 而不是悄悄退化成 NYCDESK_ERR_INTERNAL —— 那正是 NYCD-86 刚修掉的「两种失败折叠成
// 一个泛化错误」。
inline constexpr std::int32_t kUnmappedStatus = std::numeric_limits<std::int32_t>::min();

inline constexpr std::int32_t StatusToFfi(Status status) noexcept {
  switch (status) {
    case Status::Ok:
      return NYCDESK_OK;
    case Status::InvalidArgument:
      return NYCDESK_ERR_INVALID_ARGUMENT;
    case Status::NotSupported:
      return NYCDESK_ERR_UNSUPPORTED;
    case Status::NotFound:
      return NYCDESK_ERR_NOT_FOUND;
    case Status::Timeout:
      return NYCDESK_ERR_TIMEOUT;
    case Status::IoError:
      return NYCDESK_ERR_IO;
    case Status::Internal:
      return NYCDESK_ERR_INTERNAL;
    case Status::Busy:
      return NYCDESK_ERR_BUSY;
    case Status::PinMismatch:
      return NYCDESK_ERR_TLS_PIN_MISMATCH;
    case Status::ChainIncomplete:
      // 会话通道钉的是**自签叶子**，这个状态在本 ABI 上不可达；真到了这里说明调用方
      // 用错了 pin 口径（把中间 CA 的 pin 传给了会话通道），按 Internal 终态上报。
      // 不新增错误码：这条路径今天没有消费方，加码要动 ABI 次版本与 Dart 绑定。
      return NYCDESK_ERR_INTERNAL;
    case Status::AccessDenied:
      // 与 NotFound 分开是 NYCD-86 的结论：把权限错报成「不存在」会让调用方
      // 从头重来（续传）或换一个名字（覆盖用户文件），而用户看到的是「文件不见了」。
      return NYCDESK_ERR_ACCESS_DENIED;
    case Status::AlreadyExists:
      // 只在「不能覆盖」的语义里出现。调用方要换下一个候选名或如实报重名，
      // 绝不能退回覆盖 —— 所以它必须是独立码，不能并进 IO/Internal。
      return NYCDESK_ERR_ALREADY_EXISTS;
    case Status::RelayTicketRejected:
      // ABI 上没有「中继拒票」这个码（加码要动 ABI 次版本与 Dart 绑定，是公开接口变更），
      // 所以按 IO 上报：Dart 侧 nycdeskErrIo → networkUnreachable，用户看到的是「连不上、
      // 请重试」——对"换一张票再连"这条真实出路是对的。**不能落到 ACCESS_DENIED**：Dart 的
      // ffi_error_map 只把 -12 当落盘路径的错误，默认分支会把它说成「内部错误」。
      // 与 IoError 分开的意义在本端：重试循环据此立刻停手（见 relay.cpp 里 IsRelayRetryable
      // 那一处），而不是把「凭据被拒」洗成「连接超时」。
      return NYCDESK_ERR_IO;
    case Status::CrossDevice:
      // 跨卷移动的内部结论：file_move 自己退化成「复制后删源」并回 mode=CopyDelete，
      // 不该走到调用方。真漏到这里就按 IO 上报 —— 用户那一侧能做的只有重试或换目标盘。
      return NYCDESK_ERR_IO;
    case Status::DiskFull:
      // 与 IO 分开的收益在本端：复制循环据此立刻停手，不再把剩下的条目一条条撞同一个墙。
      // ABI 上没有独立的「磁盘满」码（加码要动 ABI 次版本），所以按 IO 交出；
      // 用户看到的具体文案由协议错误码 FILE_DISK_FULL 承担（schema_rev 31）。
      return NYCDESK_ERR_IO;
  }
  return kUnmappedStatus;
}

// Status 只追加、不重排（见 status.hpp 的注释）：这个数是「最后一个枚举值 + 1」。
// 新增枚举值时本行先红，提醒同时补 StatusToFfi 的 case 并把这里 +1；
// 只改这个数、不补 case，下面的 AllStatusesMapped 立刻红。
inline constexpr int kStatusValueCount = 15;
static_assert(static_cast<int>(Status::DiskFull) + 1 == kStatusValueCount,
              "Status 新增了枚举值：请补 StatusToFfi 的 case 并把 kStatusValueCount 加一");

constexpr bool AllStatusesMapped() noexcept {
  for (int value = 0; value < kStatusValueCount; ++value) {
    if (StatusToFfi(static_cast<Status>(value)) == kUnmappedStatus) {
      return false;
    }
  }
  return true;
}
static_assert(AllStatusesMapped(), "Status 有一个值没有映射到 FFI 错误码");

}  // namespace ffi
}  // namespace nycdesk

#endif  // NYCDESK_FFI_STATUS_HPP_
