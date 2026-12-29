// 会话控制：把「锁本机会话」与「本机隐私遮罩」收成会话层可测的一小块。
//
// 边界（与 capture/input 同一条纪律）：
//   * 平台层（native/win_media）只做 OS 调用：LockWorkStation()、建/撤全屏置顶窗口、
//     SetWindowDisplayAffinity。它不认识协议、不认识会话、不打印业务日志格式。
//   * 本文件（common）持有**状态机**：隐私遮罩的期望状态、实际状态、降级标记与
//     「会话结束时一定撤掉」这条不变量。任何一端都不能替另一端做判断。
//
// 为什么隐私遮罩必须走 common 的状态机而不是让平台层记个 bool：
//   遮罩是否还留在用户屏幕上，是**会话生命周期**的事实，不是窗口的事实。连接断了、
//   对端退了、进程要退出，撤遮罩的三条路径都在会话层；把状态留在平台层，就等于让
//   三条路径各自记得去调一次「撤掉」，漏一条就是一个用户擦不掉的黑屏。

#ifndef NYCDESK_SESSION_SESSION_CONTROL_HPP_
#define NYCDESK_SESSION_SESSION_CONTROL_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/auto_unlock.hpp"
#include "nycdesk/session/privacy_screen_content.hpp"

namespace nycdesk {
namespace session {

// 隐私遮罩的结果分类。与 Status 分开：
//   * Applied  —— 遮罩已上屏，且已从本进程的捕获路径里排除（远端仍看得到真实画面）；
//   * Degraded —— 遮罩上去了，但排除失败：远端**也会**看到一片黑，功能实际上没用。
//     「按下去了、看起来也对」与「真的有用」在这里必须能分开，否则主控端会把降级
//     当成成功展示给用户 —— 那正是本功能最容易骗过验收的一种假绿。
enum class PrivacyScreenOutcome : std::uint8_t {
  Applied = 0,
  Degraded = 1,
  Unsupported = 2,
  Failed = 3,
};

const char* PrivacyScreenOutcomeName(PrivacyScreenOutcome outcome) noexcept;

struct PrivacyScreenResult {
  PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Unsupported};
  // 平台层的原始错误码（Windows 是 GetLastError；其它平台 0）。
  // 单独带出来是因为「排除失败」在日志里不加这个数字就只剩一句「降级了」。
  std::uint32_t os_error{0};
  // 本地键鼠是否**实际**被禁用（钩子装没装上）。与请求的 block_input 分开：
  // 钩子可能因权限/策略/平台不支持装不上，主控端必须知道实际状态而不是回显请求。
  bool input_blocked{false};
};

// 远程解锁的结论（schema_rev 14）。与 Status 分开：这五种失败对用户的**下一步动作**
// 完全不同，混成一个「失败」会让用户去重试一个永远不会成功的口令，而 Windows 的账户
// 锁定策略会把这种重试变成事故。
enum class UnlockResult : std::uint8_t {
  Unlocked = 0,
  WrongPassword = 1,
  // 会话此刻不锁 —— **不是口令的错**，一次也没注入，所以不占自动解锁的连续失败预算
  // （见 AutoUnlockAttemptFor）。来源有两种，靠 detail 在日志里分辨
  // （`auto_unlock attempt=1 result=NotLocked detail=…`）：
  //   * 服务预检拒绝（unlock_service/src/inject_win.cpp:255 的 CheckPreconditions）：
  //     会话不锁 / 活动桌面不是 Winlogon 安全桌面 / 目标会话不是活动会话。
  //     （`InjectPreconditions::injector_busy` 那一支目前没有任何调用方置位，是死分支 ——
  //     服务自己填的四个字段里没有它。）
  //   * 助手投放后发现目标会话已经不锁（同文件 :275，退出码 3）。
  // 服务侧槽位忙（同文件 :257 的 slot_.TryAcquire 失败）曾经也走 Unavailable，是
  // 「没执行就都不计数」的唯一反例。现在它回 AckStatus::Busy → [Busy]，由
  // AutoUnlockAttemptFor 归 Skipped —— 那条口径不再有例外。
  NotLocked = 2,
  // 执行端不可用：服务没装/没起/不是 SYSTEM/没有交互会话。
  Unavailable = 3,
  // 用户在设置里关掉了「接受远程解锁请求」。
  Disabled = 4,
  // 助手进程起不来、桌面切换失败、等待超时这类内部失败。
  Failed = 5,
  // 本端根本没有远程解锁能力（非 Windows 平台、或没有会话控制后端）。
  NotSupported = 6,
  // 另一次解锁（自动或手动）正在进行，或服务的注入槽正被锁屏画面输入占着：
  // **这一次没有真的执行**。不是失败，也不该计入「连续失败」预算 —— 拿它当失败会让
  // 「闸门忙」把用户的尝试次数白吃掉。
  // 与 Unavailable 分开：Unavailable 是「执行端不具备条件」，重试也没用；Busy 是等一下就好。
  // 两个产出点：宿主进程内的闸门（本文件上方 try_lock）与服务侧槽位忙（AckStatus::Busy）。
  Busy = 7,
};

const char* UnlockResultName(UnlockResult result) noexcept;

// 远程解锁结论 → 自动解锁预算的口径。放这里而不是 auto_unlock.hpp：只有这个头同时看得见
// 两个枚举（auto_unlock.hpp 被本文件包含，反向包含会成环）。
//
// 只有**真的把口令送出去过**的失败才计入连续失败：
//   * Busy —— 闸门忙，这一次根本没执行；
//   * NotLocked —— 会话已经不锁了（用户常常先一步手动解锁），口令一次都没注入。
// 把它们记成失败，用户看到的是「自动解锁用一阵就莫名其妙不灵了」——预算被没发生的事吃掉了。
// Unavailable/Disabled/NotSupported 仍算失败：它们说明存下来的这条能力本身不可用，
// 停手正是要的信号；继续每轮白试没有意义。
inline AutoUnlockAttemptResult AutoUnlockAttemptFor(UnlockResult result) noexcept {
  // 显式列全、**不写 default**：新增一个结论时让 -Wswitch 在编译期报错（构建是 WERROR），
  // 逼着分类的人当场表态。运行期「默认记失败」只作兜底，不能替代那道编译期信号。
  switch (result) {
    case UnlockResult::Unlocked:
      return AutoUnlockAttemptResult::Unlocked;
    case UnlockResult::Busy:
    case UnlockResult::NotLocked:
      return AutoUnlockAttemptResult::Skipped;
    case UnlockResult::WrongPassword:
    case UnlockResult::Unavailable:
    case UnlockResult::Disabled:
    case UnlockResult::Failed:
    case UnlockResult::NotSupported:
      return AutoUnlockAttemptResult::Failed;
  }
  return AutoUnlockAttemptResult::Failed;
}

// 自动解锁的瞬时不可用重试（纯逻辑）。
//
// 2026-12-23 17:19:12 现场：锁屏瞬间助手撞上安全桌面切换（SendInput win32=5 → 退出码 4
// → Unavailable），宿主一次失败就放弃，机器停在锁屏。几百毫秒后系统切回 Winlogon 就能
// 成功，所以对 Unavailable 做有界重试。
//
// 只重试 Unavailable：WrongPassword 重试会撞账户锁定策略；Failed 包含「结果未知（链路
// 中断，口令可能已经打进去了）」，重试可能重复注入。次数有界（kAutoUnlockMaxAttempts）。
constexpr int kAutoUnlockMaxAttempts = 3;
constexpr int kAutoUnlockRetryDelayMs = 400;
inline bool ShouldRetryAutoUnlock(UnlockResult result, int attempt) noexcept {
  return result == UnlockResult::Unavailable && attempt >= 1 &&
         attempt < kAutoUnlockMaxAttempts;
}

// 远程解锁开关的真值。**来自 SCM 实查**，不是会话层缓存，也不是服务进程里的一个标志。
//
// 为什么开关就是「服务跑没跑」：用户要管的是这件事——服务停着，命名管道上根本没人接，
// 不会有人读口令、不会有人往登录界面输入。机器层面的关闭比任何进程内布尔量都硬。
//
// 两个维度必须分开：running（SCM 真值）与 available（此刻能不能真解锁：还需要有交互会话）。
// 合成一个值，UI 就只能显示「已停止」或「不可用」中的一种，而两种情形的下一步动作不同
// （去设置里打开 / 去登录）。
struct UnlockServiceState {
  bool installed{false};
  bool running{false};
  bool available{false};
  // 人类可读补充说明（平台层从 SCM 拿到的原因，含「需要管理员权限」这类能照做的结论）。
  std::string reason;
};

// 锁屏画面共享的目标：主控端此刻在看的哪一块屏（虚拟桌面坐标，可为负）。
//
// 为什么要把这块矩形交给平台层，而不是让平台自己再查一次：视频的归一坐标是相对
// **这一块屏**的。共享链路若自己按主屏解释，用户选第二块屏时点击会整体偏移一个屏宽，
// 而画面看起来完全正常——这正是多屏输入错位最典型的形态。
struct LockScreenTarget {
  std::int32_t x{0};
  std::int32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
};

// 锁屏画面共享起不来的分类。**必须分开**：四种原因对应主控端用户四个不同的动作，
// 合成一句「共享起不来」等于把用户丢在黑屏前面（黑屏在用户眼里就是「可能坏了」）。
//   * ServiceUnavailable —— 去被控端设置页安装/启动「接受远程解锁请求」；
//   * ServiceBusy        —— 服务是单实例串行的，正在处理上一次解锁/共享；等一下；
//   * ServiceTooOld      —— 组件与宿主版本不匹配，去被控端重新安装解锁服务；
//   * Local              —— 被控端本侧起不来（没有可共享的显示器 / 采集初始化失败 /
//                           共享对象打不开 / 会话密钥读不到），message 里带具体那一句。
// 为什么不是直接复用 Status：NotSupported 同时装着「服务不可达」与「组件过旧」两种
// 完全不同的下一步，只有分类到这一层，主控端才能照着做。
enum class LockShareFailure : std::uint8_t {
  None = 0,
  ServiceUnavailable = 1,
  ServiceBusy = 2,
  ServiceTooOld = 3,
  Local = 4,
};

// 日志用的稳定名（不参与线上判别）。
const char* LockShareFailureName(LockShareFailure failure) noexcept;

struct LockShareStart {
  Status status{Status::Ok};
  // status 非 Ok 时有效；Ok 时固定 None。
  LockShareFailure failure{LockShareFailure::None};
  // 给人看的一句（不含凭据/口令/管道名）。失败时进主控端那条消息的 message 字段。
  std::string detail;
};

// 锁屏画面通道（schema_rev 14 的远程解锁 + 本批的「在远程画面里直接输入」）。
//
// 为什么是一个单独的通道对象而不是往 SessionControlBackend 上加几个零散方法：
// 视频与输入必须成对起停——只起视频、不起输入，用户会看到登录框却打不进字；只起输入、
// 不起视频，用户面对黑屏在盲打。把两件事绑在同一个 Start/Stop 上，会话层就没有第三种
// 「半开」状态可表达。
//
// 生命周期：Start 成功后 capture()/input() 才有效；Stop 之后指针不得再用。
// 实现可以是进程级单例（Windows 的锁屏共享一次只允许一条），但调用方必须按对象使用。
class LockScreenChannel {
 public:
  virtual ~LockScreenChannel() = default;
  // 起共享：把 SYSTEM 助手投放进目标会话、建好共享内存与输入环。
  // 失败时如实填好分类与给人看的那一句（调用方据此回报主控端），不得假装成功。
  virtual Status Start(const LockScreenTarget& target, LockShareStart* result) = 0;
  virtual void Stop() = 0;
  virtual bool active() const = 0;
  // Start 成功期间有效；返回 nullptr = 本平台没有这条通道。
  virtual media::CaptureBackend* capture() = 0;
  virtual media::InputBackend* input() = 0;
  // 共享助手还活着吗（读共享段里的助手心跳）。
  //
  // `active()` 只说明「我们这边认为在共享」—— 助手进程死掉之后它仍然是 true，
  // 而 `Acquire` 会一直返回 Timeout（静止画面与死通道在接口上长得一样）。
  // 2026-12-22 现场 `share=on` 但 `frame_id` 卡死就是这个形态。
  // 默认 true：没有心跳能力的平台不参与这条判据。
  virtual bool HelperAlive() { return true; }
};

// 平台钩子。实现只在平台层；common 只认这个接口（与 InputBackend / CaptureBackend 同一模式）。
class SessionControlBackend {
 public:
  virtual ~SessionControlBackend() = default;

  // 锁定本机会话。失败时 *os_error 带平台错误码（0 = 该平台没有错误码可给）。
  // 注意：成功返回**不代表**能解锁 —— 锁屏后输入通道必然中断到有人在本机解锁为止，
  // 那是 Winlogon 安全桌面的架构事实，不是本实现能绕过的。
  virtual Status LockScreen(std::uint32_t* os_error) = 0;

  // 显示 / 撤掉隐私遮罩，并按 block_input 装/撤本地键鼠低级钩子（schema_rev 38）。
  // 必须幂等：同值重复调用不叠加窗口、不报错；enabled=false 时一律撤钩子。
  // result->input_blocked 回**实际**钩子状态（装没装上），不是回显入参。
  virtual Status SetPrivacyScreen(bool enabled, bool block_input, PrivacyScreenResult* result) = 0;

  // 自定义隐私画面（被控端本地配置，schema_rev 38 的体验补强）：文本与图片路径（UTF-8）。
  // 默认空实现 = 不支持自定义画面的平台继续用默认纯黑画面。只读本地文件，不做网络拉取。
  virtual void SetPrivacyScreenContent(const PrivacyScreenContent& /*content*/) {}

  // 「本机会话被锁/被解锁」的观察通道（schema_rev 13）。
  //
  // 平台层怎么知道这件事（Windows 是 WTSRegisterSessionNotification + WM_WTSSESSION_CHANGE，
  // 拿不到通知时退化成轮询）是它的自由；会话层只要求两件事：
  //   1. **进来时先报一次当前状态**（异步也行），否则客户端在收到第一次变化之前
  //      不知道被控端此刻是锁着还是开着；
  //   2. **同值重复报不许当成变化**（这条在 SessionLockMonitor 里也再兜一次，见下）。
  //
  // 返回 NotSupported = 本端没有这条能力。调用方**必须**据此如实打降级日志，并让客户端
  // 保持「锁屏状态不自动复原」，而不是拿「画面又开始出帧了」去猜 —— 远端前台跑一个
  // 全屏黑的应用，帧照样出，猜错的代价是用户以为能控制、实际点哪儿都没反应。
  using LockStateListener = std::function<void(bool locked)>;
  virtual Status WatchLockState(LockStateListener /*listener*/) { return Status::NotSupported; }
  // 观察是否退化成轮询（没有通知能力时的兜底）。仅用于日志：排查「状态推送迟到」时，
  // 「通知」与「500ms 轮询」是两条完全不同的时间线，日志里不写清楚就只能靠猜。
  virtual bool LockStateWatchPolls() const { return false; }
  virtual void UnwatchLockState() {}

  // 远程解锁（schema_rev 14）。password 由调用方（会话层）清零其副本，实现方**不得**
  // 保存、记录或转发到任何持久位置；返回时它已经不能再被使用。
  // 默认 NotSupported：非 Windows 平台没有这条能力，如实回错比假装支持便宜。
  virtual UnlockResult UnlockSession(const std::string& /*password*/, std::string* /*detail*/) {
    return UnlockResult::NotSupported;
  }
  // 查 SCM 里的真状态。默认「未安装」：没有实现的平台不能说「开着」。
  virtual UnlockServiceState QueryUnlockService() { return UnlockServiceState{}; }
  // 启停服务。成功时把**实查**到的状态写进 *state（而不是回显入参）：启停可能超时、
  // 可能被组策略挡回，回显入参就是一个假真值。
  virtual Status SetUnlockServiceEnabled(bool /*enabled*/, UnlockServiceState* /*state*/) {
    return Status::NotSupported;
  }
  // 锁屏画面通道。返回 nullptr = 本平台没有这条能力（非 Windows / 本构建没编进去）。
  // 返回的对象由平台层持有，调用方只借指针；Start/Stop 由会话层按锁状态调用。
  virtual LockScreenChannel* lock_screen() { return nullptr; }

  // —— 自动解锁（功能 2，用户 2026-12-19 定）——
  //
  // 三条方法分别对应用户口径里的三段：开关/已学习的事实（平台实查凭据文件）、
  // 用存下来的口令解锁、以及「手动解锁成功之后把这次的口令学下来」。
  //
  // 为什么学习放在这里而不是在会话层自己加密落盘：DPAPI 是平台 API，会话层不许出现
  // 平台头；而加密/写盘必须与设置页（ctl）共用同一份实现，否则两边格式一漂移就是
  // 「设置页说已保存、锁屏时解不开」。
  //
  // 口令契约：三个方法都**不得**保留、记录或转发口令；Learn 的实现在返回前自己处理掉
  // 任何中间缓冲，调用方（会话层）负责清零自己那份副本。
  virtual AutoUnlockState QueryAutoUnlock() { return AutoUnlockState{}; }
  // 用加密存下来的口令走一次解锁。没有可用凭据时如实返回 Disabled/Unavailable。
  virtual UnlockResult AutoUnlockSession(std::string* /*detail*/) {
    return UnlockResult::NotSupported;
  }
  // 一次**成功**的远程解锁之后调用：只有「开关开着且还没学到」时才会写盘。
  // 返回 Ok 表示没有可做的（关着/已学过）或已经存好 —— 两种都不是失败。
  // *learned 区分这两种（只有刚写盘才为 true）：宿主据此把连续失败预算归零。
  virtual Status LearnAutoUnlockPassword(const std::string& /*password*/, std::string* /*detail*/,
                                         bool* /*learned*/) {
    return Status::NotSupported;
  }
  // 连续失败预算用满 / 换到新凭据时调用：在凭据旁留一个只给设置页读的标记。
  // 为什么单开一个方法而不是塞进凭据文件：见 unlock/auto_unlock_win.hpp 的理由
  // （凭据由设置页与宿主两处读改写，高频状态写进去会把开关翻回去）。
  virtual void SetAutoUnlockCredentialStale(bool /*stale*/) {}
};

// 隐私遮罩的会话级状态机。语义只有三条：
//   1. 打开：交给平台层，成功才把 active 置 true；
//   2. 关闭：交给平台层，无论平台层说什么都把 active 置 false（撤掉失败时保留
//      「本端已经不该显示遮罩」这个事实，同时把错误如实返回给调用方）；
//   3. Shutdown（会话结束 / 析构）：只要还开着就必须再撤一次。
// 为什么第 2 条与第 3 条分开写：第 2 条是用户请求，第 3 条是兜底；把兜底塞进
// Set(false) 会让「用户关了但撤失败」被记成两件事，日志里再也对不上。
class PrivacyScreenControl {
 public:
  struct Update {
    bool ok{false};
    bool enabled{false};
    bool capture_excluded{false};
    // 请求里的 block_input（原样带出，日志据此区分「没要求」与「要求了但没装上」）。
    bool block_input{false};
    // 本地键鼠是否**实际**被禁用（钩子装没装上）。
    bool input_blocked{false};
    std::uint32_t os_error{0};
    PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Unsupported};
  };

  // backend 可空：空 = 本端没有这条能力，任何启用请求都按 Unsupported 失败。
  explicit PrivacyScreenControl(SessionControlBackend* backend);
  ~PrivacyScreenControl();

  PrivacyScreenControl(const PrivacyScreenControl&) = delete;
  PrivacyScreenControl& operator=(const PrivacyScreenControl&) = delete;

  // block_input 缺省 false = 老行为（只遮罩不禁键鼠）；新主控端默认发 true。
  // 语义：enabled=true && block_input=true → 遮罩 + 钩子；enabled=true && block_input=false
  // → 只遮罩（若之前装过钩子则撤掉）；enabled=false → 撤遮罩 + 撤钩子。
  Update Set(bool enabled, bool block_input = false);

  // 会话结束 / 进程收尾：还开着（遮罩或钩子任一在）就撤掉。幂等。
  void Shutdown();

  bool active() const noexcept { return active_; }
  // 上一次成功应用的结果。「远端也会黑」的降级状态要留到关掉为止，便于 UI/日志说明。
  bool capture_excluded() const noexcept { return capture_excluded_; }
  // 本地键鼠钩子当前是否实际装着（会话结束/断开/进程退出必须自动撤掉）。
  bool input_blocked() const noexcept { return input_blocked_; }

 private:
  SessionControlBackend* backend_{nullptr};
  bool active_{false};
  bool capture_excluded_{false};
  bool input_blocked_{false};
};

// 主控端隐私屏请求通道（schema_rev 12 的 privacy_screen / privacy_screen_ack，v1.32）。
//
// 与 HostAudioControl 同形：UI 线程登记意图，会话线程每拍取走发送；ack 是唯一真相，
// 界面不做乐观置位 —— 降级（capture_excluded=false）与失败必须能分开。
class PrivacyScreenClient {
 public:
  // UI 线程：登记一次切换请求（enabled = 目标状态；block_input = 是否同时禁用本地键鼠）。
  void Request(bool enabled, bool block_input = false);
  // 会话线程：取走待发请求并分配 seq；false = 没有待发的。
  bool TakePending(protocol::PrivacyScreen* out);
  // 发送失败（通道忙/未 Active）：挂回去下一拍重发。
  void MarkPending();
  // 会话线程：收到 privacy_screen_ack。只接受与在途请求同 seq 的回包（迟到的旧 ack
  // 不覆盖当前状态）；回包里的 enabled/capture_excluded/input_blocked 是**实际**状态，
  // 不是回显请求。
  void OnAck(const protocol::PrivacyScreenAck& ack);
  // 老被控端回的 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED：翻成本功能的失败结论，
  // 否则界面要等满超时才显示「远端没有响应」。返回 false = 没有在等回包（不抢别人的错）。
  bool FailUnsupported(const std::string& message, protocol::PrivacyScreenAck* out);
  bool HasAwaitingReply() const;

  struct Snapshot {
    bool have_state{false};
    bool ok{false};
    bool enabled{false};
    bool capture_excluded{false};
    bool input_blocked{false};
    std::string error_code;
    std::string message;
    std::uint32_t seq{0};
    bool pending{false};  // 请求已登记或已发出、在等 ack
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  bool pending_{false};
  bool pending_enabled_{false};
  bool pending_block_input_{false};
  bool awaiting_reply_{false};
  std::uint32_t pending_seq_{0};
  std::uint32_t next_seq_{1};
  Snapshot state_{};
};

// 主控端锁屏请求通道（schema_rev 12 的 lock_screen / lock_screen_ack + 13 的 lock_state
// + 32 的 lock_share_state，v1.33）。
//
// 锁屏是**单程动作**：被控端锁上之后输入失效、画面切到安全桌面，直到有人在本机解锁。
// 与 PrivacyScreenClient 同形（UI 线程登记、会话线程发送、ack 是唯一真相），但有三处不同：
//   1. 没有目标状态：一次请求只发一条 lock_screen，同一时刻只允许一个在途请求；
//   2. 成功（ack.ok）之后 locked 置 true，直到 lock_state 推来 Unlocked 才清；
//   3. lock_state 的 seq 只在宿主实例内单调（宿主重启归零），按「不重复」去重，
//      不能按「更大」判（NYCD-322 教训）。
class LockScreenClient {
 public:
  // UI 线程：登记一次锁屏请求。已在途或已锁定时忽略（返回 false）。
  bool Request();
  // 会话线程：取走待发请求并分配 seq；false = 没有待发的。
  bool TakePending(protocol::LockScreen* out);
  // 发送失败（通道忙/未 Active）：挂回去下一拍重发。
  void MarkPending();
  // 会话线程：收到 lock_screen_ack。只接受与在途请求同 seq 的回包（迟到的旧 ack
  // 不覆盖当前状态）；成功才把 locked 置 true，失败保持原状态。
  void OnAck(const protocol::LockScreenAck& ack);
  // 老被控端回的 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED：翻成本功能的失败结论，
  // 否则界面要等满超时才显示「远端没有响应」。返回 false = 没有在等回包（不抢别人的错）。
  bool FailUnsupported(const std::string& message, protocol::LockScreenAck* out);
  bool HasAwaitingReply() const;
  // 会话线程：收到 lock_state 推送。按「不重复 seq」去重（宿主重启归零，不能比大小）；
  // 同值重复推送不改状态。返回 true = 状态真的变了。
  bool OnLockState(const protocol::LockState& state);
  // 会话线程：收到 lock_share_state 推送。seq 在同一宿主实例内单调，丢弃旧值；
  // 返回 true = 状态真的变了。
  bool OnLockShareState(const protocol::LockShareState& state);

  struct Snapshot {
    bool have_state{false};        // 收到过 lock_screen_ack
    bool ok{false};                // 最近一次 ack 是否成功
    bool locked{false};            // 远端此刻锁着（ack ok 或 lock_state=Locked）
    std::uint32_t lock_error{0};   // LockWorkStation 失败时的 GetLastError
    std::string error_code;
    std::string message;           // 最近一次 ack 的说明
    std::uint32_t seq{0};          // 最近一次 ack 回显的请求序号
    bool pending{false};           // 请求已登记或已发出、在等 ack
    bool have_lock_state{false};   // 收到过 lock_state 推送
    std::uint32_t lock_state_seq{0};
    protocol::LockSharePhase lock_share_state{protocol::LockSharePhase::Stopped};
    protocol::LockShareReason lock_share_reason{protocol::LockShareReason::Ok};
    std::uint32_t lock_share_seq{0};
    std::string lock_share_message;
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  bool pending_{false};
  bool awaiting_reply_{false};
  std::uint32_t pending_seq_{0};
  std::uint32_t next_seq_{1};
  bool have_lock_state_{false};
  std::uint32_t last_lock_state_seq_{0};
  std::uint32_t last_lock_share_seq_{0};
  Snapshot state_{};
};

// 主控端解锁服务通道（schema_rev 14 的 unlock_service_get / set / state，v1.35）。
//
// 与 PrivacyScreenClient / LockScreenClient 同形：UI 线程登记意图，会话线程每拍取走
// 发送，回包是唯一真相，界面不做乐观置位。三处不同：
//   1. get 与 set 共用同一条回包 unlock_service_state（seq 原样回显），同一时刻只允许
//      一个在途请求；
//   2. 回包没有 ok / error_code：running / available 是宿主实查 SCM 的真值，set 失败时
//      回的仍是真值（例如权限不足时 running 保持原状态，reason 写明原因）；
//   3. 「set 成没成」只能由请求的目标状态与回包 running 对比得出，失败记为 SET_FAILED，
//      running / available 照旧保留 SCM 真值 —— 界面不能照着请求显示。
class UnlockServiceClient {
 public:
  // UI 线程：登记一次查询。已有在途请求时忽略（返回 false）。
  bool RequestGet();
  // UI 线程：登记一次启停（enabled = 目标状态）。已有在途请求时忽略（返回 false）。
  bool RequestSet(bool enabled);
  // 会话线程：取走待发请求并分配 seq；false = 没有待发的。is_set 区分 get / set，
  // 只填对应那一个出参。
  bool TakePending(protocol::UnlockServiceGet* get_out, protocol::UnlockServiceSet* set_out,
                   bool* is_set);
  // 发送失败（通道忙/未 Active）：挂回去下一拍重发。
  void MarkPending();
  // 会话线程：收到 unlock_service_state。只接受与在途请求同 seq 的回包（迟到的旧状态
  // 不覆盖当前状态）；running / available / reason 原样落盘，set 未达到目标时
  // error_code 记为 SET_FAILED（状态仍是 SCM 真值）。
  void OnState(const protocol::UnlockServiceState& state);
  // 老被控端回的 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED：翻成本功能的失败结论，
  // 否则界面要等满超时才显示「远端没有响应」。返回 false = 没有在等回包（不抢别人的错）。
  bool FailUnsupported(const std::string& message, protocol::UnlockServiceState* out);
  bool HasAwaitingReply() const;

  struct Snapshot {
    bool have_state{false};  // 收到过 unlock_service_state（或 UNSUPPORTED 结论）
    bool running{false};     // SCM 真值：服务是否在运行
    bool available{false};   // 此刻能真的解锁（在跑 + 有交互会话）
    std::string error_code;  // 空 / CAPABILITY_UNSUPPORTED / SET_FAILED
    std::string message;     // 最近一次回包的 reason（或失败说明）
    std::uint32_t seq{0};    // 最近一次回包回显的请求序号
    bool pending{false};     // 请求已登记或已发出、在等回包
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  bool pending_{false};
  bool awaiting_reply_{false};
  bool pending_set_{false};
  bool pending_enabled_{false};
  std::uint32_t pending_seq_{0};
  std::uint32_t next_seq_{1};
  Snapshot state_{};
};

// 主控端远程解锁请求通道（schema_rev 14 的 unlock / unlock_ack，v1.36）。
//
// 与 LockScreenClient / UnlockServiceClient 同形（UI 线程登记、会话线程发送、ack 是唯一
// 真相），但多两件必须自己守的事：
//   1. 口令是协议里唯一的秘密字段：pending_ 持有它时，成功/超时/失败/重置/析构每一条
//      路径都要 SecureZeroString，不能只依赖 std::string 析构；
//   2. 35 秒超时（宿主助手 30s + 5s 余量）：丢 ack 后要自动释放 pending，允许下一次
//      手动尝试；超时只清在途、不伪造 ack（迟到 ack 因 seq 不匹配被忽略）。
enum class UnlockError : std::uint32_t {
  None = 0,
  Unsupported = 1,    // CAPABILITY_UNSUPPORTED / VERSION_UNSUPPORTED
  WrongPassword = 2,  // UNLOCK_WRONG_PASSWORD
  NotLocked = 3,      // UNLOCK_NOT_LOCKED
  Unavailable = 4,    // UNLOCK_UNAVAILABLE
  Disabled = 5,       // UNLOCK_DISABLED
  Failed = 6,         // UNLOCK_FAILED / INTERNAL / 空 / 未知
};

class UnlockClient {
 public:
  static constexpr std::uint32_t kTimeoutMs = 35000;
  static constexpr std::size_t kMaxPasswordBytes = 256;

  UnlockClient() = default;
  ~UnlockClient();
  UnlockClient(const UnlockClient&) = delete;
  UnlockClient& operator=(const UnlockClient&) = delete;

  // UI/FFI 线程：登记一次解锁请求；已有在途/待发、空口令或超过 256 字节返回 false。
  // seq 在登记时单调分配（起点 1），只在返回 true 时写入 out_seq。
  bool Request(std::string password, std::uint32_t* out_seq);
  // 会话线程：取走待发请求；无待发返回 false。首次发出时记 35s 起点。
  bool TakePending(protocol::Unlock* out, std::uint64_t now_ms);
  // 会话线程：发送失败（通道忙/未 Active）挂回去，保持同一 seq 与口令，下一拍重发。
  // 不重置超时起点（避免反复发送失败把 35s 无限延长）。
  void MarkPending(protocol::Unlock&& request);
  // 会话线程：收到 unlock_ack；只接受 awaiting_reply_ 且 seq == pending_seq_。
  bool OnAck(const protocol::UnlockAck& ack);
  // 会话线程：老对端 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED 立即翻成本功能失败。
  bool FailUnsupported(const std::string& message, protocol::UnlockAck* out);
  // 会话线程：超时清理（会话循环每拍调用）。到点后擦除口令、清 pending/awaiting；
  // 不伪造 ack、不产生事件；保留上一次结论。返回 true = 本次真的过期了。
  bool ExpirePending(std::uint64_t now_ms);
  // 会话结束/新会话：擦除 pending 口令并清零全部状态（含 next_seq_）。
  void Reset();
  bool HasAwaitingReply() const;

  struct Snapshot {
    bool have_state{false};
    bool ok{false};
    UnlockError error_code{UnlockError::None};
    std::uint32_t seq{0};
    bool pending{false};
    std::string message;
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  protocol::Unlock pending_{};
  bool has_pending_{false};
  bool awaiting_reply_{false};
  bool send_started_{false};
  std::uint32_t pending_seq_{0};
  std::uint32_t next_seq_{1};
  std::uint64_t pending_since_ms_{0};
  Snapshot state_{};
};

// 会话锁状态的会话级观察者（schema_rev 13）。
//
// 它只做三件事，每一件单独看都很小，合起来才是「不猜」这条纪律的全部分量：
//   1. 把平台线程上到来的状态变化落成**原子量**（回调可能来自任意线程，会话线程不能
//      为了读一个 bool 去加锁，那是每帧路径）；
//   2. **同值去重**：平台层的轮询兜底会反复报同一个值，不去重就会把同一条状态每秒
//      推一次给客户端，日志和网络都被刷满；
//   3. 记住「一次都没报过」与「报过 false」的差别：未知时不许假装解锁，否则会话刚建立
//      时客户端会先显示「控制可用」，等 500ms 后才变，看起来像闪一下。
class SessionLockMonitor {
 public:
  using Listener = std::function<void(bool locked)>;

  // backend 可空：空 = 本端没有会话控制能力，Start 必然返回 false。
  explicit SessionLockMonitor(SessionControlBackend* backend);
  ~SessionLockMonitor();

  SessionLockMonitor(const SessionLockMonitor&) = delete;
  SessionLockMonitor& operator=(const SessionLockMonitor&) = delete;

  // 启动观察。true = 平台层接下了这条通道（返回时 known() 一定是 true：平台层必须在
  // 接受观察时先报一次当前状态）；false = 没有能力，调用方据此打降级日志。
  // listener 在**平台线程**上被调用，实现方自己负责线程安全。
  bool Start(Listener listener);

  // 停止观察。幂等；析构也会走这里（会话结束时没人该再往这条通道里写）。
  void Stop();

  bool watching() const noexcept { return watching_; }
  // 最近一次已知状态。known()==false 表示平台层一次都没报过 —— 此时调用方不许猜。
  bool known() const noexcept { return state_.load() >= 0; }
  bool locked() const noexcept { return state_.load() == 1; }

 private:
  SessionControlBackend* backend_{nullptr};
  bool watching_{false};
  // -1 = 未知，0 = 解锁，1 = 锁定。不用 bool + 另一个 bool 是因为「未知」必须有独立表示，
  // 否则「还没报过」会被读成「解锁」。
  std::atomic<int> state_{-1};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SESSION_CONTROL_HPP_
