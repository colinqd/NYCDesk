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
#include "nycdesk/unlock/lock_share.hpp"

namespace nycdesk {
namespace unlock {

std::string Narrow(const std::wstring& wide);
std::wstring Widen(const std::string& utf8);

// 当前进程所在会话；失败返回 -1。
int CurrentProcessSession();
// 当前控制台会话（服务用它决定给哪个会话建管道）；没有交互登录时返回 -1。
int ActiveConsoleSession();

// 远程解锁/锁屏共享落到哪个会话：优先活动控制台会话，没有则退回本进程所在会话。
// 两端必须用**同一个**判据，否则症状是「服务在跑但永远连不上」。
int UnlockTargetSession();

// 目标会话用户的 SID（字符串形式）。建共享段/事件的 ACL 要用它：SYSTEM 与这个用户
// 才能打开，同机其它用户不能。
bool SessionUserSidString(int session_id, std::wstring* sid_out);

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

// 会话锁状态：两条现场事实的组合判据（见 session_lock_win.cpp 文件头）。
// **不**用 WTSSessionInfoEx 的 SessionFlags 当判据：本机实测它在锁屏与解锁两种状态下
// 都读到 0（而 WTS_SESSIONSTATE_LOCK 恰好是 0），那个字段恒报「已锁」。
// 返回 false = 查不到，**不是**「未锁」；*detail 是证据原文（进了 helper 日志）。
bool IsSessionLocked(int session_id, bool* locked, std::string* detail);

// 目标会话里 LogonUI.exe 是否存活：口令框（安全桌面）是否已经出来的唯一可靠信号。
// 返回 false = 探测本身失败（进程表读不到），*running 保持 false。
bool IsLogonUIRunning(int session_id, bool* running, std::string* detail);

// 当前线程的输入桌面名（UOI_NAME）。返回 false = 打不开输入桌面。
bool QueryInputDesktopName(std::string* name, std::string* detail);

// 把本线程绑到一个**确认是 Winlogon 的输入桌面**：输入桌面已经是它就直接用；不是时钟锁屏
// 那种 Default 桌面就先显式打开安全桌面并 SwitchDesktop 切过去。失败返回 nullptr。
// 成功时调用方负责 CloseDesktop（线程桌面已绑定，句柄可以留着也可以关）。
// **只有会话内的助手能调用**：宿主/服务进程看不到目标会话的 winsta0。
HDESK OpenSecureInputDesktop(std::string* detail, std::string* desktop_name);

// 助手诊断落盘（`%ProgramData%\NYCDesk\NYCDeskInput\helper-<session>.log`，追加写）。
// 只允许会话号/桌面名/错误码这类非秘密信息 —— 口令永远不进它。
void AppendHelperLog(int session_id, std::string_view text);

// 在**目标会话**里以 SYSTEM 起助手进程，口令经匿名管道交给它（绝不进命令行、不落盘）。
// 返回助手退出码：
//   0 成功 / 2 口令被拒或输入没到达口令框 / 3 目标会话不是锁屏态（没有 LogonUI，也没在安全桌面上）
//   4 权限或桌面不可用（OpenInputDesktop / SetThreadDesktop 失败）
//   6 锁着但这一侧面拿不到安全桌面（OpenDesktop(Winlogon) / SwitchDesktop 失败）
//  -1 = 进程起不来（权限、路径、CreateProcessAsUser 失败）。
// 3 与 6 分开是刻意的：前者是「不需要解锁」，后者是「该解锁但我到不了那个桌面」，
// 运维/客户端对两者的下一步动作完全不同（NYCD-322：两者都退 3，现场无法区分）。
int LaunchUnlockHelper(int session_id, const std::string& exe_path, const std::string& password,
                       std::uint32_t timeout_ms);

// 助手进程入口（同一个 exe 的 `helper --session N`）：从 stdin 读口令，在锁屏安全桌面上输入，
// 轮询到解锁或超时。**任何情况下都不打印口令**。
int RunUnlockHelper(int session_id);

// 助手只诊断不注入的入口（`helper --session N --diag`）：把现场证据打到 stdout 与
// helper-<session>.log，退出码同 RunUnlockHelper 的语义（0 = 现在可以解锁）。
// 为什么要有它：这条链路只有真机上锁屏时才成立，没有一条「不注入就能重跑取证」的入口，
// 每次复现都得真的锁一次屏幕。
int RunUnlockProbe(int session_id);

// 把助手进程投放进目标会话（CreateProcessAsUser + TokenSessionId + 显式桌面）。
// 成功时 *process 已填好，调用方负责 WaitForSingleObject/CloseHandle；stdin 可为 nullptr
// （接 NUL）。口令/共享令牌都不得出现在命令行里。
bool LaunchHelperProcess(int session_id, const HelperLaunch& plan, HANDLE std_in,
                         PROCESS_INFORMATION* process, std::string* detail);

// 锁屏画面助手的启动参数（token 由服务生成，助手与服务/宿主共用同一组对象名）。
struct LockScreenHelperOptions {
  int session_id{-1};
  std::string token;
  LockScreenStart target;
};

// 助手进程入口（同一个 exe 的 `--lock-screen-helper --session N --token T ...`）：
// 打开共享段 → 等锁屏 → 在 Winlogon 桌面上 BitBlt 采集 + 把输入环里的按键/鼠标注入回去。
// 宿主心跳消失、会话解锁、活动桌面不再是 Winlogon 时自行退出（不留孤儿 SYSTEM 进程）。
int RunLockScreenHelper(const LockScreenHelperOptions& options);

// 服务端：一条连接持有的锁屏共享（共享段 + 事件 + 助手进程）。
// 为什么做成对象而不是散在 Sink 里：Shutdown 必须在连接断开的**所有**出口执行一次，
// 对象析构是最不容易漏的那种写法。
class SystemLockScreenHost {
 public:
  struct Impl;

  SystemLockScreenHost();
  ~SystemLockScreenHost();
  SystemLockScreenHost(const SystemLockScreenHost&) = delete;
  SystemLockScreenHost& operator=(const SystemLockScreenHost&) = delete;

  Status Start(int session_id, const LockScreenStart& target, std::string* token,
               std::string* detail);
  Status Stop(std::string* detail);
  bool active() const noexcept;

 private:
  std::unique_ptr<Impl> impl_;
};

// 服务主循环 / 前台模式下跑同一套循环。
struct ServiceOptions {
  int session_id{-1};
  std::string key_path;
  bool console{false};
};
int RunService(const ServiceOptions& options);

// 服务端：在当前线程切到活动输入桌面并注入。每个连接处理线程各持一个实例
// （SendInput 作用在**调用线程**的输入桌面上，共用实例就会跨线程抢桌面）。
// target_session 是这条连接对应的会话：解锁要往**那个**会话里投放助手进程。
// 「开不开」不在这里判：服务停着就没人接这条管道，进程内再放一个标志只会让
// 「服务在跑但什么都不干」这种状态变得合法。
std::unique_ptr<RequestHandler::Sink> CreateSystemInputSink(int target_session);

// 宿主侧：连到 `\\.\pipe\nycdesk-input-<session>` 的传输实现。
std::unique_ptr<PipeTransport> CreateNamedPipeTransport(int session_id);

// 安装落地（平台层）：复制文件 + 收窄目录 DACL / 卸载时删掉安装目录。
// 复制与 ACL 是同一件事的两半——只复制不收窄，等于把一个可写的 exe 交给 SCM 以 SYSTEM 启动。
// copies 为空是合法的（在安装目录里重跑 install：没有文件要更新，只剩 DACL 与登记）。
// 返回值的类别就是「用户下一步该做什么」：AccessDenied 才是提权能解决的，
// InvalidArgument/NotSupported/Busy/IoError 提权重跑都不会有变化（见 InstallErrorHint）。
Status StageInstallFiles(const std::vector<InstallFiles>& copies, const InstallLayout& layout,
                         std::string* detail);
// 逐级建出 layout.directory 的整条父链（%ProgramFiles%\NYCDesk 本身往往不存在）。
// 失败时 *detail 点名**哪一级**、win32 码与系统原文；*detail 与返回值同源，不要各印一份。
Status CreateDirectoryChain(const std::string& directory, std::string* detail);
// win32 错误码 → 失败类别（纯查表：OS 错误码是平台知识，处置决定它属于哪一类）。
Status ClassifyInstallError(std::uint32_t win32_error) noexcept;
// 给用户看的一句话：**只有** AccessDenied 才说「需要管理员」。
const char* InstallErrorHint(Status kind) noexcept;
Status RemoveInstallDir(const InstallLayout& layout, std::string* detail);
// %ProgramFiles%：读环境变量而不是拼死路径（用户可能改过程序目录）。
// 取不到时回退到 C:\Program Files —— 安装本来就要管理员，那条路径几乎总在。
std::string DefaultProgramFilesDir();

// 跑一条 `sc.exe` 计划（逐条执行，遇非零立即返回该退出码）。返回 0 = 全部成功。
int RunScPlan(const std::vector<std::vector<std::string>>& plan);

// 当前进程的映像路径（install 的默认 binPath）。
std::string CurrentProcessImagePath();

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_PLATFORM_HPP_
