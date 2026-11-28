// Windows 平台层声明（管道、SCM、注入后端）。
//
// 这个头只在 Windows 上被编（CMake 里整段包在 if(WIN32) 里）。纯逻辑部分不包含它，
// 所以 MinGW 的纯逻辑单测可以在没有管道/没有服务的情况下跑完。

#ifndef NYCDESK_UNLOCK_PLATFORM_HPP_
#define NYCDESK_UNLOCK_PLATFORM_HPP_

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/control.hpp"

namespace nycdesk {
namespace unlock {

std::string Narrow(const std::wstring& wide);
std::wstring Widen(const std::string& utf8);

// 当前进程所在会话；失败返回 -1。
int CurrentProcessSession();
// 当前控制台会话（服务用它决定给哪个会话建管道）；没有交互登录时返回 -1。
int ActiveConsoleSession();

// 管道的 UTF-8 形态，只用于日志/诊断（真正的名字是宽字符版本，见 pipe_win.cpp）。
std::string PipeNameUtf8(int session_id);
std::wstring PipeNameFor(int session_id);

// 服务端：建一个带 ACL 的管道实例（调用方负责 CloseHandle）。
HANDLE CreateSessionPipeInstance(int session_id, std::string* error);
// 服务端：连接建立后按令牌确认客户端（会话号 + SID + 完整性级别）。
bool VerifyPipeClientToken(HANDLE pipe, int session_id, std::string* detail);
// 读一条完整帧；Status::Timeout 超时、Status::NotFound 对端断开。
Status ReadFrameFromPipe(HANDLE pipe, std::vector<std::uint8_t>* frame, std::uint32_t timeout_ms);
// 写一整帧（一次写不完就返回 IoError：帧很小，部分写在本地管道上意味着链路已坏）。
Status WriteFrameToPipe(HANDLE pipe, ByteSpan frame);

// 服务主循环 / 前台模式下跑同一套循环。
struct ServiceOptions {
  int session_id{-1};
  std::string key_path;
  bool console{false};
};
int RunService(const ServiceOptions& options);

// 服务端：在当前线程切到活动输入桌面并注入。每个连接处理线程各持一个实例
// （SendInput 作用在**调用线程**的输入桌面上，共用实例就会跨线程抢桌面）。
std::unique_ptr<RequestHandler::Sink> CreateSystemInputSink();

// 宿主侧：连到 `\\.\pipe\nycdesk-input-<session>` 的传输实现。
std::unique_ptr<PipeTransport> CreateNamedPipeTransport(int session_id);

// 跑一条 `sc.exe` 计划（逐条执行，遇非零立即返回该退出码）。返回 0 = 全部成功。
int RunScPlan(const std::vector<std::vector<std::string>>& plan);

// 当前进程的映像路径（install 的默认 binPath）。
std::string CurrentProcessImagePath();

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_PLATFORM_HPP_
