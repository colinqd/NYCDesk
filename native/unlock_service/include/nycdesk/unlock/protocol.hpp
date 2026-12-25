// 助手服务的本地管道消息格式：定长头 + 载荷 + HMAC-SHA256 尾。
//
// 为什么不用 `transport/framing` 的 4 字节长度前缀：那套前缀没有完整性保护，而这条管道的
// 对端是「本机任意进程都能尝试连接」的边界（管道 ACL 之外还有同用户的进程）。长度前缀能
// 挡住粘包，挡不住「把 8 字节按键载荷改成 8 字节别的按键」——那种篡改在长度层面完全合法。
// 所以这里每条消息自带 MAC，且 **MAC 覆盖头与载荷两者**：改了 kind 也验不过。
//
// 为什么自己定头而不是复用 protocol_gen：这是本机 IPC 的内部边界，不是三端 wire 协议。
// 塞进 schema 会让 Android/Dart 也看到一个它们永远不该使用的消息族（服务只在本机存在），
// 而且 schema 的版本号与这道内部格式的演进速度不是一回事。
//
// 密钥**从不经过这条管道**：宿主进程每会话生成 32 字节随机密钥，用带 DACL 的文件交给服务
// （见 keyfile.hpp）；管道上只有 HMAC 结果。这样即使管道被截获，也拿不到可用材料。

#ifndef NYCDESK_UNLOCK_PROTOCOL_HPP_
#define NYCDESK_UNLOCK_PROTOCOL_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/unlock/lock_share.hpp"

namespace nycdesk {
namespace unlock {

// 消息版本：**与 protocol 的 schema_rev 无关**。两者演进速度不同，绑在一起只会逼着
// 一边为另一边的字段变化升版本。服务与宿主总是同机、同一次安装，版本不同即拒绝。
//
// v2 = 先握手后请求。v1 的帧只带 HMAC（完整性），口令在载荷里是明文的，而管道名对同机
// 任何进程都不是秘密：谁先把 `\.\pipe\...` 建起来，谁就能在服务连上来之前读到账户口令。
// v2 要求服务端先用会话密钥证明自己（见 BuildHelloAck），客户端验过才发请求。
// 旧版本帧一律 BadVersion 拒绝——不做「按版本降级」开关：一个能退回 v1 的开关，等于
// 那个漏洞仍然在。
inline constexpr std::uint8_t kProtocolVersion = 2;
// 'N''Y''U''I'（小端写出后字节序即这四个字母）：用来在字节流错位时立刻判死。
inline constexpr std::uint32_t kMagic = 0x4955594E;
inline constexpr std::size_t kMacBytes = 32;
inline constexpr std::size_t kHeaderBytes = 20;
// 载荷上限：最大的是 unlock（2 字节长度 + 口令）。口令上限 256 字节而不是「不限」：
// Windows 账户口令本身不超过 127 个字符，给到 256 已经覆盖 UTF-16 编码后的极端情况，
// 同时保证恶意长度字段无法让服务去申请一大块内存。
inline constexpr std::uint32_t kMaxPasswordBytes = 256;
inline constexpr std::uint32_t kMaxBodyBytes = kMaxPasswordBytes + 2;
// 响应里的诊断串上限（只进日志/响应体，不进任何 UI 文案常量表）。
inline constexpr std::size_t kMaxDetailBytes = 96;
// 握手的 nonce 长度：与 HMAC-SHA256 的输出同长，重放窗口在没有密钥的情况下不可枚举。
inline constexpr std::size_t kNonceBytes = 32;

// `inject_key` 的 mods 位（与 session.input 的 modifiers 同位序：Ctrl/Alt/Shift/Meta）。
inline constexpr std::uint16_t kModifierCtrl = 0x0001;
inline constexpr std::uint16_t kModifierAlt = 0x0002;
inline constexpr std::uint16_t kModifierShift = 0x0004;
inline constexpr std::uint16_t kModifierMeta = 0x0008;
inline constexpr std::uint16_t kModifierKnownMask = 0x000F;

enum class Kind : std::uint8_t {
  Ping = 1,
  InjectKey = 2,
  InjectMouse = 3,
  // 远程解锁：口令随请求一起送进服务，服务再交给**目标会话里的助手进程**。
  // 口令只存在于这条本机管道的帧里（HMAC + ACL），不落盘、不进日志、不进命令行。
  Unlock = 4,
  // 握手：客户端发 32 字节 nonce，服务端回「服务端 nonce + 会话密钥证明」。
  // 它是**唯一**在拿到会话密钥之前被接受的请求，也是口令不落到冒充者手里的全部依据。
  Hello = 5,
  // 锁屏画面共享（功能 2）：服务端建共享段并把 SYSTEM 助手投放进目标会话；
  // 助手在安全桌面上采集/注入，宿主直接读写共享段。token 在 ack.detail 里返回。
  StartLockScreen = 6,
  StopLockScreen = 7,
  // 能力查询（功能 2 的部署前置）。存在的理由不是「想知道版本」：**旧服务不认识这个
  // kind，会在解码处直接判 BadKind 并断链**，于是宿主的第一次 StartLockScreen 从
  // 「没有画面」变成一条能说清原因的结论（「解锁服务组件过旧，需要重新安装」）。
  // 没有它，2026-12-05 那份旧 exe 与当前宿主混用时，现场只能看到黑屏和一句 IoError。
  GetCaps = 8,
  Pong = 0x81,
  KeyAck = 0x82,
  MouseAck = 0x83,
  UnlockAck = 0x84,
  HelloAck = 0x85,
  LockScreenAck = 0x86,
  CapsAck = 0x87,
};

// 服务能力位（GetCaps 的应答）。宿主按位决定「能做什么」，而不是靠版本号大小比较：
// 版本只能回答「谁新」，回答不了「这台旧服务到底会不会锁屏共享」。
inline constexpr std::uint32_t kCapsUnlock = 0x00000001;
inline constexpr std::uint32_t kCapsLockScreenShare = 0x00000002;
// 本构建声称的能力。**加了能力就在这里置位**：漏了的表现是宿主报告组件过旧。
inline constexpr std::uint32_t kServiceCaps = kCapsUnlock | kCapsLockScreenShare;

// 响应状态。**认证/重放失败必须与「暂时不可用」分开**：前者重试一万次也不会变对，
// 若混成一个值，宿主会把「密钥不对」当成「服务刚重启」重连到超时（NYCD-34 的同一类病）。
enum class AckStatus : std::uint8_t {
  Ok = 0,
  Unauthorized = 1,
  Replay = 2,
  BadRequest = 3,
  UnsupportedDesktop = 4,
  InjectFailed = 5,
  Internal = 6,
  // —— 解锁的三种失败必须各自成型（远程解锁验收的第一条就是「别把没解锁说成解锁」）——
  // 口令被拒：用户该看到的是「密码不对」，不是「网络错误」，也不该被自动重试
  //   （Windows 账户锁定策略会因重试把账户锁掉）。
  WrongPassword = 7,
  // 会话此刻不是锁屏态：**绝不能**继续注入——解锁口令会打到用户当前的桌面上。
  NotLocked = 8,
  // 本端做不了（没有交互会话、助手进程起不来、权限不足）。与「密码不对」分开，
  // 否则用户会去重试一个根本不会成功的口令。
  Unavailable = 9,
  // 注入槽被另一路占着（锁屏共享的画面输入与自动/手动解锁共用同一把跨进程互斥）：
  // **这一次一个字符都没打出去**。与 Unavailable 分开的理由在自动解锁那一侧：
  // 调用方把 Unavailable 记成一次失败，而「没执行」记进「连续失败」预算会让用户
  // 莫名其妙被停手（见 session::AutoUnlockAttemptFor）。等一下重试就好，不是能力缺失。
  Busy = 10,
};

// 响应状态的上界：解码层用它判「这个字节是不是合法状态」。
// 写成常量而不是散字面量——新增一个状态忘了改这里，症状是「错误码变成了格式错误」。
// 新增状态必须同步这里（unlock_protocol_test 用一个越界字节钉住这件事）。
inline constexpr std::uint8_t kMaxAckStatus = static_cast<std::uint8_t>(AckStatus::Busy);

// 注入后端对一次解锁请求的结论。与 AckStatus 分开：前者是「服务怎么回话」，
// 后者是「平台层发生了什么」，中间那层不该把两者混成一个值。
enum class UnlockOutcome : std::uint8_t {
  Ok = 0,
  WrongPassword = 1,
  NotLocked = 2,
  Unavailable = 3,
  Failed = 4,
  // 注入槽被锁屏画面输入占着：这次没执行，等一下就好。映射到 AckStatus::Busy，
  // 宿主据此把这次自动尝试记成「跳过」而不是「失败」。
  Busy = 5,
};

// 拒绝原因（解码层）。只在进程内传递，不上线。
enum class Reject : std::uint8_t {
  None = 0,
  Truncated,
  BadMagic,
  BadVersion,
  BadKind,
  BodyTooLarge,
  Malformed,
  BadMac,
};

struct HmacKey {
  std::array<std::uint8_t, 32> bytes{};
};

// 64 位 hex（大小写不敏感）。长度或字符不合规返回 false，不回退到「前 32 字节」这类猜测。
bool ParseHexKey(std::string_view hex, HmacKey* out);

// 把一段可能含秘密的缓冲清零。为什么不是 std::fill：编译器有权限把「写后没人读」的
// 写入优化掉（memset 到即将释放的栈/堆内存就是这么消失的），清零必须走不会被动的那条路。
void Zeroize(void* data, std::size_t size) noexcept;
void ZeroizeString(std::string* value) noexcept;

struct KeyEvent {
  std::uint16_t scan_code{0};
  std::uint16_t mods{0};
  bool down{false};
  // E0 前缀键（方向键/右 Ctrl/Insert 等）。缺这一位时方向键会被识别成小键盘数字 —— 与
  // native/win_media/input_win.cpp 的同一条口径。
  bool extended{false};
};

struct MouseEvent {
  enum class Action : std::uint8_t { Move = 1, Button = 2, Wheel = 3 };
  Action action{Action::Move};
  std::uint8_t button{0};  // 0=左 1=右 2=中 3=X1 4=X2（与 Msg.BUTTON_* 同序）
  bool down{false};
  // true = 带坐标（绝对定位），false = 只按键/滚轮，不动光标。
  bool absolute{false};
  bool horizontal{false};
  // 0..10000 归一化（与 session.input 的 x_norm/y_norm 同一个满量程）。
  std::uint16_t x_norm{0};
  std::uint16_t y_norm{0};
  // 滚轮一格的量（120 的倍数），正 = 内容右移/下移，与 session.input 的 wheel/hwheel 同号。
  std::int32_t wheel{0};
};

struct Request {
  Kind kind{Kind::Ping};
  // 每条请求单调递增（从 1 起）。服务端按连接维护「已见最大值」，重复/回退一律拒 ——
  // 没有这一位，抓到的合法帧可以被原样重放成第二次按键。
  std::uint64_t seq{0};
  KeyEvent key;
  MouseEvent mouse;
  // 仅 Kind::Unlock。**这是整条协议里唯一的秘密**：处理完必须立刻清零
  // （见 RequestHandler::Handle 的 ZeroizePassword），调用方不得拷贝它。
  std::string password;
  // 仅 Kind::Hello：客户端 nonce。它本身不是秘密（会随帧发出去），作用是与服务端 nonce
  // 一起把这一次连接绑成一把独一无二的会话密钥，让上一会话的帧在下一会话里验不过。
  std::array<std::uint8_t, kNonceBytes> client_nonce{};
  // 仅 Kind::StartLockScreen：要共享的源矩形与帧率上限。宽高都为 0 = 助手取主屏。
  LockScreenStart lock_screen;
};

struct Response {
  Kind kind{Kind::Pong};
  std::uint64_t seq{0};
  AckStatus status{AckStatus::Ok};
  std::string detail;
  // 仅 Kind::HelloAck：服务端 nonce 与「会话密钥证明」。
  std::array<std::uint8_t, kNonceBytes> server_nonce{};
  std::array<std::uint8_t, kNonceBytes> proof{};
  // 仅 Kind::CapsAck：kServiceCaps 的位图。
  std::uint32_t caps{0};
};

// 反应：Ok / InvalidArgument（调用方给的字段非法）/ Internal（内存）。out 只有在返回 Ok 时
// 才是完整一帧，因此调用方不会把半帧写进管道。
Status EncodeRequest(const HmacKey& key, const Request& request, std::vector<std::uint8_t>* out);
Status EncodeResponse(const HmacKey& key, const Response& response, std::vector<std::uint8_t>* out);

// 握手（见 kProtocolVersion 的说明）。
//
// 服务端：拿客户端 nonce 与自己生成的 server_nonce 算出 HelloAck 载荷（server_nonce ||
// proof），并顺手给出这条连接后续要用的会话密钥。proof 与密钥的输入不同（两个 domain
// 分离标签），所以证明不能当密钥用，密钥泄露也不等于证明可伪造。
Status BuildHelloAck(const HmacKey& key, ByteSpan client_nonce,
                     const std::array<std::uint8_t, kNonceBytes>& server_nonce,
                     Response* response, HmacKey* session_key);
// 客户端：验 HelloAck 载荷。证明不对 = 对端不持有会话密钥 = 这条管道是冒充者，**必须**
// 在发任何请求（尤其口令）之前失败返回 false。
bool VerifyHelloAck(const HmacKey& key, ByteSpan client_nonce, ByteSpan server_nonce,
                    ByteSpan proof, HmacKey* session_key);

struct Decoded {
  Reject reject{Reject::None};
  bool ok() const noexcept { return reject == Reject::None; }
};

// 解码一条恰好一帧的字节串。尾部多余字节判 Malformed —— 允许尾随字节等于允许
// 「一条合法帧 + 一条注入的垃圾」被同一个读取循环当成两条消息处理。
Decoded DecodeRequest(const HmacKey& key, ByteSpan frame, Request* out);
Decoded DecodeResponse(const HmacKey& key, ByteSpan frame, Response* out);

// 从帧头读出整帧长度（头 + 载荷 + MAC），不验 MAC。管道读循环用它决定还要读多少字节；
// 与 OpenFrame 共用同一份头布局（偏移 16 的 body_len 与 kMaxBodyBytes 上限）。
bool PeekFrameLength(ByteSpan frame, std::size_t* total) noexcept;

// 单调序号守卫。`seq == 0` 与「不大于上一条」都拒。
class ReplayGuard {
 public:
  bool Accept(std::uint64_t seq) noexcept;
  std::uint64_t last() const noexcept { return last_; }
  void Reset() noexcept { last_ = 0; }

 private:
  std::uint64_t last_{0};
};

// 修饰键状态跟踪：`mods` 是宿主**认为**当前按住的修饰键集合。服务端据此判断两边是否一致，
// 不一致只作为诊断上报（注入本身照发）—— 服务端自己合成修饰键会让「Ctrl 按住在远端」
// 在两套路径（直连 WinInput / 经服务）上语义分叉，而分叉的那种卡键最难查。
class ModifierLatch {
 public:
  // 应用一条按键事件并返回「事件里的 mods 是否与本端记录一致」。
  // 修饰键的 down/up 各自更新一次状态，再与事件里的 mods 比较（down 事件应当已包含自己）。
  bool Observe(const KeyEvent& event) noexcept;
  std::uint16_t held() const noexcept { return held_; }
  void Reset() noexcept { held_ = 0; }

 private:
  std::uint16_t held_{0};
};

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_PROTOCOL_HPP_
