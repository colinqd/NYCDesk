// Status → FFI 错误码的契约断言：两端各调用一次，但**只有这一份写法**。
//
// 为什么必须两端都跑：这条覆盖性原本只靠编译器的 -Wswitch，而 MSVC /W4 默认不打开
// C4061/C4062 —— 「Status 加了值、ToFfi 没跟上」只在 Linux 构建红（2026-12-01 那次 P0
// 就是这么只红在 Linux 的）。所以 MSVC 的 ffi_smoke 与 Linux 的 ffi_linux_smoke 都要调。
//
// 为什么只写一份：两份手抄的清单会在某次只改一边时留下"一边绿一边红"的假象，而绿的
// 那一侧看起来像是在守着这件事。表从 ffi_status.hpp 取，不在这里另列枚举清单。
//
// 纪律：只放断言，不放产品逻辑（与 check.hpp 同一条）。

#ifndef NYCDESK_TESTS_SUPPORT_FFI_STATUS_CONTRACT_HPP_
#define NYCDESK_TESTS_SUPPORT_FFI_STATUS_CONTRACT_HPP_

#include <cstdint>

#include "check.hpp"
#include "ffi_status.hpp"
#include "nycdesk_ffi.h"

namespace nycdesk {
namespace test_support {

inline void CheckFfiStatusContract() {
  using nycdesk::Status;
  using nycdesk::ffi::kStatusValueCount;
  using nycdesk::ffi::kUnmappedStatus;
  using nycdesk::ffi::StatusToFfi;
  for (int value = 0; value < kStatusValueCount; ++value) {
    const std::int32_t code = StatusToFfi(static_cast<Status>(value));
    CHECK(code != kUnmappedStatus);
    CHECK(code <= NYCDESK_OK);
  }
  // 两种新失败各占一个码：折叠成 INTERNAL 或彼此相同，用户就会看到「内部错误」
  // 而不是「没权限」/「重名」。
  CHECK(StatusToFfi(Status::AccessDenied) == NYCDESK_ERR_ACCESS_DENIED);
  CHECK(StatusToFfi(Status::AlreadyExists) == NYCDESK_ERR_ALREADY_EXISTS);
  CHECK(NYCDESK_ERR_ACCESS_DENIED != NYCDESK_ERR_INTERNAL);
  CHECK(NYCDESK_ERR_ALREADY_EXISTS != NYCDESK_ERR_INTERNAL);
  CHECK(NYCDESK_ERR_ACCESS_DENIED != NYCDESK_ERR_ALREADY_EXISTS);
  // 既有映射不许漂移（每种处置各占一个码）。
  CHECK(StatusToFfi(Status::NotFound) == NYCDESK_ERR_NOT_FOUND);
  CHECK(StatusToFfi(Status::IoError) == NYCDESK_ERR_IO);
  CHECK(StatusToFfi(Status::PinMismatch) == NYCDESK_ERR_TLS_PIN_MISMATCH);
  // 中继拒票自成一码（v1.24）。三条断言合起来说明它「独立」而不是「换个名字的 IO」：
  // 与 IO 不同（IO 该重连，死票重连无用）、与 INTERNAL 不同（不是未知失败）、
  // 与 -12 不同（-12 在 Dart 侧会被默认分支说成「内部错误」）。
  CHECK(StatusToFfi(Status::RelayTicketRejected) == NYCDESK_ERR_RELAY_REJECTED);
  CHECK(NYCDESK_ERR_RELAY_REJECTED != NYCDESK_ERR_IO);
  CHECK(NYCDESK_ERR_RELAY_REJECTED != NYCDESK_ERR_INTERNAL);
  CHECK(NYCDESK_ERR_RELAY_REJECTED != NYCDESK_ERR_ACCESS_DENIED);
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_FFI_STATUS_CONTRACT_HPP_
