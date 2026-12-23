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

// 会话锁状态。**Unknown 不是「未锁」**：两种都不许拿它当「可以打字」的依据。
enum class SessionLockState {
  Unlocked,
  Locked,
  Unknown,
};

// 现场判据：前台窗口属于 LockApp/LogonUI ‖ 输入桌面是 Winlogon ‖ 目标会话里 LogonUI 存活。
// 三条事实各自的「能证明什么」写在 session_lock_win.cpp 的文件头（含每条的实测结论）。
// 每次调用都会把证据原文写进 *detail（进助手日志），供事后复核。
SessionLockState QuerySessionLock(int session_id, std::string* detail);

// 同上，但「查不到」用 false 表达（助手/服务侧的历史调用点语义：false 一律不放行）。
bool IsSessionLocked(int session_id, bool* locked, std::string* detail);

// 前台窗口是不是锁屏界面（LockApp/LogonUI）。返回 bool = 是否是锁屏界面；
// *known = 这一次到底读没读到（读不到时返回值必须忽略）。只比 PID，不打开进程 ——
// 所以非提权宿主也能用，而它是**天然按会话划分**的那条证据。
bool IsLockScreenForeground(std::string* detail, bool* known);

// 锁屏取证的三个 pid（**只给日志/探针用，判据不读它**）。0 = 没找到。
// 为什么需要它：`foreground=other` 这个布尔量分不清两种完全不同的现场 ——
// 「枚举里没有 LockApp（pids.lockapp=0）」和「前台确实是别的进程」。
// 2026-12-21 真机：SYSTEM 助手在锁屏稳态读到 `foreground=other` 且 `logonui=alive`，
// 而同一时刻用户态 `GetForegroundWindow` 指向 LockApp(29124) —— 只有把三个数一起打出来
// 才能判断是枚举漏了还是前台真变了。
struct LockForensics {
  bool foreground_known{false};
  unsigned long foreground_pid{0};
  unsigned long lockapp_pid{0};
  unsigned long logonui_pid{0};
};

LockForensics GatherLockForensics();

// 在**当前线程桌面**上等登录界面的凭据框出现（调用前必须已经 SetThreadDesktop 到 Winlogon）。
// 返回 false = 超时没等到，*detail 里带桌面上实际看到的窗口类名（下一次现场靠它定位）。
// 为什么必须等：SendInput 发给「有键盘焦点的窗口」，凭据框没建出来字符无处可落
// （2026-12-21 真机：switched=1 之后直接打字，9.1s 零反应，用户三次「没见口令框」）。
// `window` 非空时回报找到的那个窗口句柄（回读口令框字符数要用它）。
bool WaitForCredentialWindow(unsigned long timeout_ms, HWND* window, std::string* detail);

// 把 LogonUI 的登录窗口激活（SetForegroundWindow + BringWindowToTop + SetFocus）。
//
// 为什么需要它：安全桌面上 `GetForegroundWindow()` 返回空（win32=18），SendInput 没有
// 落点 —— 2026-12-21 现场 `注入目标 desktop=Winlogon switched=0 foreground=?` 之后
// `口令框回读 len=0`。窗口本身是存在的（`LogonUI Logon Window@17888`），只是没被激活。
// 返回 true = 激活后前台确实是它（不靠 SetForegroundWindow 的返回值，那个函数经常
// 「成功但没生效」，必须回读确认）。
bool ActivateCredentialWindow(HWND window, std::string* detail);

// 回读口令框里的**字符数**（只读长度，不读内容；读到的文本立刻清零）。
// 走 UIA 的 ValuePattern：现代登录界面是 XAML，口令框不是 HWND 编辑框，
// WM_GETTEXTLENGTH 拿不到东西。返回 false = 读不到（UIA 不可用/找不到口令框）。
bool ReadCredentialTextLength(HWND credential, unsigned long* length, std::string* detail);

// 目标会话里 LogonUI.exe 是否存活（口令框/登录界面所在的安全桌面）。
// *known = 这一次能不能判定它属于**目标会话**：非提权调用方对 SYSTEM 进程
// ProcessIdToSessionId 必然失败，这时 known=false（**不猜**）。
// 返回 false = 探测本身失败（进程表读不到）。
bool IsLogonUIRunning(int session_id, bool* running, bool* known, std::string* detail);

// 当前线程的输入桌面名（UOI_NAME）。返回 false = 打不开输入桌面。
// 注意：「不是 Winlogon」**不**等于「没锁」—— 时钟锁屏的输入桌面就是 Default。
bool QueryInputDesktopName(std::string* name, std::string* detail);

// 把本线程绑到一个**确认是 Winlogon 的输入桌面**：输入桌面已经是它就直接用；不是就显式
// 打开安全桌面并用 SwitchDesktop 切过去。
// `session_locked` 是调用方用 SYSTEM 侧证据（目标会话里 LogonUI 存活）判出来的锁态：
// 它为真时直接切；为假时退回「前台是锁屏界面」这条独立证据，两条都不成立就拒绝切换。
// 为什么不再拿前台当唯一闸门：2026-12-21 实测同一个锁屏稳态下，会话内助手读到
// foreground=other、只读探针读到 fg=LockApp 全屏，两个答案，拿它当闸门等于随机拒绝。
// 失败返回 nullptr。成功时调用方负责 CloseDesktop（线程桌面已绑定，句柄可以留着也可以关）。
//
// **不再有 `switched` 参数**：这条路径绝不自己 `SwitchDesktop(Winlogon)`（见实现里的注释），
// 所以「这一次是不是我们切的」这个问题不存在了 —— 永远是系统切的。
// **只有会话内的助手能调用**：宿主/服务进程看不到目标会话的 winsta0。
HDESK OpenSecureInputDesktop(std::string* detail, std::string* desktop_name,
                             bool session_locked);

// 把输入桌面切回 Default。只给「已经切到 Winlogon、随后发现会话其实没锁」的竞态出口用：
// 切过去之后用户可能在本机解锁了，这时必须把桌面还给他，不能把人留在登录界面上。
// `os_error` 非空时回报 SwitchDesktop 的 win32 错误码（0 = 成功）。日志里要带它 ——
// 「切失败」与「切成功」是两条完全不同的现场，只写 ok=0 事后没法归因。
bool RestoreDefaultDesktop(std::string* detail, std::uint32_t* os_error = nullptr);

// 桌面看门狗的「上膛」：解锁尝试开始时调用，之后 window_ms 之内允许看门狗把输入桌面
// 从安全桌面切回 Default。
//
// 为什么需要上膛而不是无条件切：UAC 的安全桌面**也叫 Winlogon**，而那时会话是解锁态、
// LogonUI 也不在 —— 与「我们自己的助手把桌面留在 Winlogon 上」在判据上完全一样。
// 无条件切会把用户正在确认的 UAC 提示弄没。只有我们发起的解锁尝试才会造成那个状态，
// 所以只在尝试之后的一段时间内允许动手。
void ArmDesktopRestore(std::uint32_t window_ms);

// 现在还在上膛窗口内吗。
bool DesktopRestoreArmed();

// 下膛：恢复成功之后调用。一次解锁尝试只需要恢复一次 —— 不下膛的话，只要还在窗口内，
// 看门狗每 2 秒都会切一次 Default，用户正在拖窗口时会被反复打断。
void DisarmDesktopRestore();

// 在**当前**桌面上做一次无害的「唤醒」：屏幕中央点一下 + 一次 Enter。
//
// 锁屏的时钟态（LockApp 全屏窗口盖在 Default 上）收到它才会掀开幕布、把输入桌面交给
// Winlogon。**这一步必须由系统完成** —— 我们自己 `SwitchDesktop(Winlogon)` 切过去之后，
// 整个锁屏会话就一路纯黑（2026-12-23 对齐全部首帧，0 例外：`ok=1` 18/18 成功、
// `switched=1` 全部 `luma=0.0`，而且不可逆）。
bool RevealLockScreen(std::string* detail);

// 助手诊断落盘（%ProgramData%\NYCDesk\NYCDeskInput\helper-logs\helper-<session>.log，追加写，
// 超过 512KB 整份重写）。目录用 CreatePrivateDirectoryChain 收紧到 SY/BA 全控（**不含
// BU 读**），并拒绝重解析点 —— 否则普通用户预建一个链接就能让 SYSTEM 替他写任意文件。
// 只允许会话号/桌面名/错误码/长度这类非秘密信息 —— 口令永远不进它，脚本可还原的
// 扫描码与可穷举的 sha8 也不进（NYCD-352 F-01）。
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

// 助手进程入口（同一个 exe 的 `helper --session N [--share-token <hex>]`）：从 stdin 读口令，
// 在锁屏安全桌面上输入，轮询到解锁或超时。**任何情况下都不打印口令**。
//
// `share_token` 是当前锁屏共享的令牌：安全桌面上 DDA 是独占的（共享助手占着那一路），
// PrintWindow/BitBlt 又拿不到合成内容，所以「这一屏长什么样」只能读共享助手写进共享内存的
// 最后一帧。空 = 此刻没有共享，助手如实报 `probe=unavailable`。
int RunUnlockHelper(int session_id, const std::string& share_token);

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
  // 带来源标记的 Stop：2026-12-21 的现场是「助手起来 199ms 后收到停止信号，而宿主侧
  // 没有任何 share=lost/share=off」—— 光看结果分不清是谁杀的。每个调用点各传一个稳定
  // 标签（api / destructor / restart），日志里就能直接指认。
  Status StopWithReason(const char* why, std::string* detail);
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
// 与 CreateDirectoryChain 同一套逐级创建逻辑，但最后一级只给 SYSTEM / Administrators
// 完全控制（不放 BU 读）。helper-logs 用这条：诊断日志不应对同机其他用户可读。
Status CreatePrivateDirectoryChain(const std::string& directory, std::string* detail);
// 把单个文件的 DACL 收紧到 SYSTEM / Administrators 全控（不含 BU）。旧版本创建的
// helper-<会话>.log 带 BU 的继承 ACE，目录 DACL 收紧不会自动改旧文件。
Status RestrictFileToSystemOnly(const std::string& path, std::string* detail);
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
