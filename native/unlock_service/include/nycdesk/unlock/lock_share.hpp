// 锁屏画面共享的跨进程布局与纯计算（Windows 助手 ⇄ 宿主共用）。
//
// 为什么这份布局在 unlock 库里而不是 win_media：这块内存的**生产者**是会话内的 SYSTEM
// 助手（锁屏安全桌面只有它能读），消费者是宿主（普通用户进程）。它既不是平台媒体后端
// 的私有结构，也不是三端协议的一部分——它是本机 IPC 的载荷，和第 4 条请求（unlock）
// 属于同一类东西，只是走共享内存而不是命名管道。
//
// 本文件只有 POD 与纯函数：MinGW 单测能直接钉住「尺寸/坐标/令牌」这些一旦算错就表现为
// 「画面有、点击偏」的判据。

#ifndef NYCDESK_UNLOCK_LOCK_SHARE_HPP_
#define NYCDESK_UNLOCK_LOCK_SHARE_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace unlock {

// 共享段的魔数 'N''Y''L''S'（小端写出的字节序即这四个字母）。
inline constexpr std::uint32_t kLockShareMagic = 0x534C594E;
inline constexpr std::uint32_t kLockShareVersion = 1;
// 锁屏画面最多按 1080p 采集：登录界面是大字号 UI，再高的分辨率只会把共享段、编码与
// 上行带宽一起放大；而 4K 桌面按 1080p 预览仍然能看清密码框与用户头像。
inline constexpr std::uint32_t kLockCaptureMaxWidth = 1920;
inline constexpr std::uint32_t kLockCaptureMaxHeight = 1080;
// 双缓冲 + 两份冗余：宿主每帧拷贝一次，助手最多写到「宿主正在读的那份之外」的两份。
// 1080p 下总量约 33 MB，换来的是「宿主偶发慢一拍不会读到写了一半的帧」。
inline constexpr std::uint32_t kLockFrameBuffers = 4;
inline constexpr std::uint32_t kLockInputCapacity = 256;
inline constexpr std::size_t kLockTextUnits = 128;
inline constexpr std::size_t kLockTokenChars = 16;

// 令牌：服务端生成的 8 字节随机数的十六进制。名字对同机进程不是秘密（ACL 才是边界），
// 但它必须不可猜——猜中就能抢在宿主之前打开共享段。
inline constexpr std::size_t kLockTokenBytes = kLockTokenChars / 2;

// 输入记录的类型。与 session.input 的语义一一对应；只在本机共享段里出现。
enum class LockInputKind : std::uint8_t {
  Key = 1,
  MouseAbsolute = 2,
  MouseRelative = 3,
  MouseButton = 4,
  MouseWheel = 5,
  Text = 6,
};

inline constexpr std::uint8_t kLockInputDown = 0x01;
inline constexpr std::uint8_t kLockInputExtended = 0x02;
inline constexpr std::uint8_t kLockInputHorizontal = 0x04;

// 一次输入事件。固定布局、显式字段：两端是不同编译单元（甚至不同编译器），
// 结构体对齐不能当协议。
struct LockInputRecord {
  std::uint8_t kind{0};
  std::uint8_t flags{0};
  std::uint16_t scan_code{0};
  std::uint16_t mods{0};
  std::uint16_t text_len{0};
  std::int16_t dx{0};
  std::int16_t dy{0};
  std::int32_t x_norm{0};
  std::int32_t y_norm{0};
  std::int32_t wheel{0};
  std::uint8_t button{0};
  std::uint8_t reserved[3]{};
  // UTF-16 码元（Windows 侧 wchar_t 就是 2 字节；这里用 uint16 让 MinGW 单测也能检查）。
  std::uint16_t text[kLockTextUnits]{};
};

// 输入环这一批能消费多少条（纯逻辑，NYCD-352 F-07）。
//
// head/tail 是共享段里的单调计数器（宿主写 head、助手写 tail）。capacity 必须是
// OpenShare 时校验过的缓存值，**不能**每次从共享内存重读 —— 同会话普通用户可写那块内存，
// 把 input_capacity 改成 0 就是除零崩 SYSTEM 助手，把 input_head 改大就是几十亿次注入。
// 积压超过 capacity（伪造的头或损坏）时丢弃并重同步 tail=head，不重放可能被篡改的旧记录。
struct LockInputBatch {
  std::uint32_t tail{0};   // 本批起点（回填 header->input_tail）
  std::uint32_t count{0};  // 本批条数（≤ capacity）
};

LockInputBatch PlanInputDrain(std::uint32_t head, std::uint32_t tail,
                              std::uint32_t capacity) noexcept;

// 共享段头。所有跨进程读写都只碰这些字段；帧数据在 frames_offset 之后按
// buffer_index * frame_bytes 取。
struct LockShareHeader {
  std::uint32_t magic{0};
  std::uint32_t version{0};
  std::uint32_t header_bytes{0};
  // 实际采集尺寸（助手可能把源矩形等比缩到 ≤ 请求上限）。
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t stride{0};
  std::uint32_t buffer_count{0};
  std::uint32_t latest_index{0};
  // 助手还活着 / 宿主还活着。任一方退出都靠它让对方在有限时间内收手。
  std::uint32_t capture_alive{0};
  std::uint32_t host_alive{0};
  std::uint32_t flags{0};
  // 源矩形（虚拟桌面坐标，可为负）与实际帧尺寸的对应关系：输入坐标要按它反算。
  std::int32_t src_x{0};
  std::int32_t src_y{0};
  std::uint32_t src_w{0};
  std::uint32_t src_h{0};
  std::uint32_t input_head{0};
  std::uint32_t input_tail{0};
  std::uint32_t input_capacity{0};
  std::uint32_t reserved0{0};
  // 最新完整帧的序号（助手写完一帧后递增；宿主据此丢弃撕裂帧）。
  std::uint64_t frame_seq{0};
  // 宿主心跳（GetTickCount64 毫秒）。助手超过窗口没看到更新就退出，避免孤儿 SYSTEM 进程。
  std::uint64_t heartbeat_ms{0};
  // 助手心跳（GetTickCount64 毫秒，助手每拍写）。宿主判「助手没了」之前先看它是否还在跳：
  // 锁屏切换窗口期助手正忙于切桌面 + BitBlt，事件可能晚到，不能据此判死。
  std::uint64_t helper_heartbeat_ms{0};
  std::uint64_t reserved1[3]{};
};

static_assert(sizeof(LockInputRecord) == 284, "LockInputRecord 的跨进程布局变了：两端必须同时改");
static_assert(sizeof(LockShareHeader) == 128, "LockShareHeader 的跨进程布局变了：两端必须同时改");

inline constexpr std::uint64_t kLockHeartbeatTimeoutMs = 5000;

// 助手心跳的写入间隔与宿主判「助手没了」的窗口。两边共用同一份常量：
// 助手用独立线程按间隔写（主循环阻塞时心跳也不能停），宿主按窗口判。
// 间隔必须远小于窗口（单测钉住 `interval * 3 <= window`）：
// 2026-12-23 现场，助手主循环在 Default 上推进时阻塞 2.6 秒，而宿主窗口只有 1.5 秒，
// 于是每 ~30 秒判一次 helper_stale、停掉助手、重启共享。
inline constexpr std::uint64_t kLockHelperHeartbeatIntervalMs = 100;
inline constexpr std::uint64_t kLockHelperAliveWindowMs = 1500;
// 共享刚起来时助手还没写第一拍心跳的宽限期（见宿主 Acquire 里的理由）。
inline constexpr std::uint64_t kLockHelperStartGraceMs = 5000;

// 一次共享请求的几何参数（宿主 → 服务 → 助手）。宽高为 0 = 由助手取主屏。
struct LockScreenStart {
  std::int32_t x{0};
  std::int32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint16_t max_fps{30};
};

struct LockShareLayout {
  std::size_t header_offset{0};
  std::size_t ring_offset{0};
  std::size_t frames_offset{0};
  std::size_t frame_bytes{0};
  std::size_t total_bytes{0};
};

// 布局校验：所有偏移向上对齐到 64，帧区足够放下 buffer_count 帧。
// 任何一项为 0 / 超出上限 → 返回 InvalidArgument 且不留半成品。
Status ComputeLockShareLayout(std::uint32_t max_width, std::uint32_t max_height,
                              LockShareLayout* out);

// 源矩形 → 实际采集尺寸：等比缩到上限以内，偶数对齐（H.264 的常见约束）。
// src 为 0 或上限为 0 → InvalidArgument。
Status ComputeLockScreenCaptureSize(std::uint32_t src_w, std::uint32_t src_h,
                                    std::uint32_t max_w, std::uint32_t max_h,
                                    std::uint32_t* out_w, std::uint32_t* out_h);

// 归一坐标（0..10000）→ 共享帧内像素 → 虚拟桌面源像素。
// 两步都必须做：先按帧尺寸取像素，再按「帧/源」比例反算回源矩形。
Status MapLockScreenPoint(std::int32_t x_norm, std::int32_t y_norm, std::uint32_t frame_w,
                          std::uint32_t frame_h, std::int32_t src_x, std::int32_t src_y,
                          std::uint32_t src_w, std::uint32_t src_h, std::int32_t* out_x,
                          std::int32_t* out_y);

// 锁屏采集这一拍该做什么（NYCD-321 第 2 项，纯逻辑）。
//
// 为什么要有这条判据：助手原先要求"输入桌面名恒等于 Winlogon"，桌面名一变就退出。
// 现场（2026-12-21）锁屏那一刻输入桌面短暂是 Winlogon（助手据此置 ready、宿主据此报
// `lock_screen share=on`），几十毫秒后系统把输入桌面切回 Default（壁纸态），下一拍读到
// Default 就退出 —— 宿主 Acquire 立刻拿到 IoError，`share=lost` 24–29ms 后收摊，手机端
// 停在最后一帧。锁屏界面在哪个桌面由系统决定，不由本进程假设：**跟着输入桌面走**，
// 只有会话解锁（或读不到桌面）才改变结论。
enum class LockDesktopAction {
  // 这一拍读不到输入桌面（切换中）：下一拍再看。
  kWait = 0,
  // 还没绑过，或输入桌面换了：SetThreadDesktop 到这一张。
  kBind = 1,
  // 已经绑在同一个桌面上：照常采集。
  kKeep = 2,
  // 会话已解锁：本进程没有存在的意义，退出。
  kExitUnlocked = 3,
};

// 判据：锁态优先（解锁即退出），其次桌面名（空 = 读不到，等下一拍），最后比较是否换桌面。
//
// 2026-12-21 窗口 7e 曾加过一条「锁着时只跟随安全桌面」，实测**更差**（用户看不到幕布了）：
// 输入桌面在锁屏态本来就会在 Winlogon 与 Default 之间跳，跟着跳才是能出画面的那条路。
// 已回滚，别再往这个方向改。
LockDesktopAction DecideLockDesktop(const std::string& input_desktop,
                                    const std::string& bound_desktop, bool lock_known,
                                    bool locked) noexcept;

// 凭据面推进这一拍该不该做（纯逻辑）。
//
// 2026-12-23 现场：幕布在 Default 上掀开之后，系统要过一会儿才把输入桌面切到
// Winlogon；助手在 Default 上就调 AdvanceToPasswordScreen，`SendInput` 必然
// `ret=0 err=5`（线程桌面不是输入桌面），而旧实现还会在函数里空等 2 秒 ——
// 心跳停摆 2.6 秒，宿主 1.5 秒就判 helper_stale，锁屏共享每 ~30 秒断一次。
//
// 判据：线程已经绑在**安全桌面**（Winlogon）且当前输入桌面也是安全桌面时才推进；
// 在 Default（幕布态）上等桌面跟随把线程绑到 Winlogon，不在这里点。
enum class AdvanceAction {
  kWait = 0,
  kAdvance = 1,
};

AdvanceAction DecideAdvancePasswordScreen(const std::string& bound_desktop,
                                          const std::string& input_desktop) noexcept;

// 锁屏界面的「保持」这一拍该做什么（纯逻辑）。
//
// 2026-12-22 真机（321 四张截图）：掀幕布之后 `.7` 上只有壁纸 + 大时钟，**点一下**才出现
// 密码框；放置约 4 分钟又退回壁纸屏，再点一下才回来。用户 09:14 早就说过「锁屏后先发送
// 按钮切换到登录界面才好进行下一步」。
//
// 抑制空闲超时的首选手段是**相对移动 0 位移**（重置空闲计时器，不改变界面状态）；
// 亮度判据只是兜底：万一界面已经退回了，补一次点击把它推进回去。
struct KeepAliveDecision {
  // 这一拍要不要发一次相对移动（0 位移）。
  bool nudge = false;
  // 界面已经退回壁纸屏：补一次点击推进回密码框那一屏。
  bool re_advance = false;
  // 还没有亮度基线（第一拍）：把这一拍的亮度记成基线。
  bool set_baseline = false;
};

// `now_ms`/`last_ms` 是 GetTickCount64 的毫秒；`luma`/`baseline` 是整屏平均亮度，
// `baseline <= 0` 表示还没记过基线。`interval_ms` 是抑制间隔，`luma_delta` 是退回判据。
KeepAliveDecision DecideKeepAlive(std::uint64_t now_ms, std::uint64_t last_ms, double luma,
                                  double baseline, std::uint64_t interval_ms,
                                  double luma_delta) noexcept;

// 助手到底还在不在（纯逻辑）。宿主判 `helper_gone` 之前必须过这一关。
//
// 为什么需要它：2026-12-21 两轮现场都是「宿主 acquire_fault branch=helper_gone
// capture_alive=0 ↔ 助手宿主要求停止」的鸡生蛋，而 `capture_reinit=Ok` 说明通道本身
// 可恢复。锁屏切换窗口期助手正忙于切桌面 + BitBlt，事件可能晚到 —— 只凭一次
// `capture_alive==0` 就判死，会把「这一拍没等到」升级成「收掉整条共享」。
//
// 判据：capture_alive 为真 → 活着；否则看助手心跳的年龄，窗口内 → 还活着（这一拍
// 只是没等到）；心跳从没写过（0，老助手）或已过期 → 真的没了。
enum class HelperLiveness {
  kAlive = 0,
  kGone = 1,
};

// 「共享在，但助手是不是已经没了」—— `HelperAlive` 的判据。
//
// 与 `DecideHelperLiveness` 分开：那条判的是「这一拍没等到帧，助手是不是死了」，
// 这条判的是「共享段里的心跳还新不新」。两条的输入不同，混成一个函数会让宽限期
// 只生效在其中一条路上。
//
// `share_age_ms` 是共享起来的时长。**宽限期是必须的**：共享段是复用的，刚起来时
// header 里可能还留着**上一个助手**的心跳，拿它跟 now 比会立刻判死 ——
// 2026-12-22 17:10 现场 `share=on` 与 `share=stale reason=helper_heartbeat` 落在
// 同一毫秒，然后 `share=off`、3 秒后重建、再判死，用户看到的是「锁上后主控端没有反应」。
bool HelperHeartbeatAlive(std::uint64_t heartbeat_ms, std::uint64_t now_ms,
                          std::uint64_t share_age_ms, std::uint64_t start_grace_ms,
                          std::uint64_t alive_window_ms) noexcept;

// `heartbeat_ms` 是共享段里的助手心跳（0 = 从没写过），`now_ms` 是 GetTickCount64()。
// 为什么不再收「年龄」：年龄 0 同时表示「刚写过」与「从没写过」—— 2026-12-23 解锁现场
// 助手退出前最后一拍心跳与 `capture_alive=0` 落在同一毫秒，宿主把 age=0 当成「从没写过」
// 判了 helper_gone，`acquire_fault` + `share=lost reason=IoError` 就出在解锁那一拍。
HelperLiveness DecideHelperLiveness(std::uint32_t capture_alive, std::uint64_t heartbeat_ms,
                                    std::uint64_t now_ms, std::uint64_t alive_window_ms) noexcept;

// 虚拟桌面像素 → SendInput 的 0..65535（MOUSEEVENTF_VIRTUALDESK 口径）。
// 虚拟桌面宽高 ≤ 1 时返回 0：没有可映射的区域，宁可落到原点也不编一个比例。
std::int32_t ToSendInputAbsolute(std::int32_t point, std::int32_t origin, std::uint32_t extent);

// 令牌与对象名。token 必须是 16 个小写十六进制字符；suffix ∈ {mem,frame,input,stop,ready}。
bool IsValidLockShareToken(std::string_view token);
std::string LockShareObjectName(std::string_view token, std::string_view suffix);

// 服务端把 8 字节随机数转成令牌（小写 hex）。失败（长度不对）返回空串。
std::string LockShareTokenFromBytes(const std::uint8_t* bytes, std::size_t size);

// 请求校验（服务端在创建任何对象之前调用）：宽高要么都为 0（助手取主屏），要么
// 都在 [1, 16384]；fps 在 [1, 60]；矩形允许负坐标（副屏在原点左/上方）。
Status ValidateLockScreenStart(const LockScreenStart& request, std::string* why);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LOCK_SHARE_HPP_
