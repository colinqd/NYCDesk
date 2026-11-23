#pragma once

// 探针共用的小工具：命令行整数解析、参数错误提示、Busy 重试（header-only，只给
// tests/hil/gcad0/probe 用）。
//
// 只接受十进制；非数字、负数、超出 int 范围的取值一律回退到调用方给的默认值，
// 这样参数写错时探针不会拿一个荒谬的数字去申请内存。
// allow_zero = false 用于「必须为正」的参数（宽 / 高 / 帧数 / 码率）。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "nycdesk/common/status.hpp"

inline int ProbeIntArg(const std::wstring& text, int fallback, bool allow_zero) {
  wchar_t* end = nullptr;
  const long value = std::wcstol(text.c_str(), &end, 10);
  if (end == text.c_str() || value < 0 || value > 0x7FFFFFFFL) {
    return fallback;
  }
  if (!allow_zero && value == 0) {
    return fallback;
  }
  return static_cast<int>(value);
}

// 未知参数统一提示（两个探针 wmain 的错误分支逐行相同）。
inline void ProbeReportUnknownArgument(const std::wstring& argument) {
  std::fprintf(stderr, "未知参数或缺少取值：");
  std::fwprintf(stderr, L"%ls\n", argument.c_str());
}

// 「Busy 时先排空再重试同一输入」的通用重试循环（非阻塞 Encode/Decode 的调用姿势）。
template <typename SendFn, typename DrainFn>
inline nycdesk::Status ProbeSendWithRetry(SendFn&& send, DrainFn&& drain) {
  nycdesk::Status status = send();
  for (int retry = 0; status == nycdesk::Status::Busy && retry < 100; ++retry) {
    drain();
    ::Sleep(1);
    status = send();
  }
  return status;
}
