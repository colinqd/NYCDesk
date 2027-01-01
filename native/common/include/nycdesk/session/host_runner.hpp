// Host 侧会话运行器（P1-3：传输骨架 + 协议编解码闭环；媒体与输入在 P1-5/P1-6 接入）。
//
// 职责：监听 → 接受一条连接 → 组 MessageChannel → 收消息（解码）/回消息（编码）。
// **不做业务判断**：不决定"这条 Input 该不该执行"、不碰画质参数 —— 那些属于会话层/媒体层。
//
// 为什么这里就有编解码：P1-3 的验收要求是"编码 → 发送 → 接收 → 解码"闭环，
// 只测 channel 的字节搬运证明不了"两个进程能用同一份协议说话"。所以回声路径刻意走
// `DecodeInput` → `EncodeInput`，而不是原样把字节倒回去：原样倒回会绕过解码器，
// 量字段写错、枚举名不认这类缺陷一个都抓不到。

#ifndef NYCDESK_SESSION_HOST_RUNNER_HPP_
#define NYCDESK_SESSION_HOST_RUNNER_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/frame_change.hpp"
#include "nycdesk/media/frame_scale.hpp"
#include "nycdesk/media/region_filter.hpp"
#include "nycdesk/media/text_mask.hpp"
#include "nycdesk/media/camera.hpp"
#include "nycdesk/media/cursor_source.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/session/clipboard_channel.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/host_mute.hpp"
#include "nycdesk/session/session_budget.hpp"
#include "nycdesk/session/session_control.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/relay.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace session {

// 会话里「对端一个字节都不来」的兜底窗口：**由心跳窗口推出**，不另立常量。
//
// 传输层（`channel.cpp`）的判死是 `heartbeat_ms × heartbeat_miss`，但它只会在会话循环里的
// `Pump()` 被调用时推进。宿主看门狗是「循环卡死、传输层不再被判」时的兜底，所以它必须比
// 传输层晚开火；晚一个心跳周期是最小的裕量（默认 3000×3+3000 = 12000ms，与现场观察到的
// 收敛时间一致）。写死 12000 的话，改心跳常量时这条不会跟着变 —— COL-257 那类结构缺陷。
inline constexpr std::uint32_t PeerSilentWindowMs(std::uint32_t heartbeat_ms,
                                                  std::uint32_t heartbeat_miss) {
  // 与 Channel::Tick 同一口径：0 次容错按 1 次算，不是"永不超时"。
  const std::uint32_t miss = heartbeat_miss == 0 ? 1u : heartbeat_miss;
  const std::uint64_t window = static_cast<std::uint64_t>(heartbeat_ms) * miss +
                               static_cast<std::uint64_t>(heartbeat_ms);
  return window > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(window);
}

struct HostConfig {
  char bind_addr[64]{"127.0.0.1"};
  std::uint16_t port{0};  // 0 = 由内核分配，启动时打印真实端口
  transport::ChannelConfig channel;
  // 会话通道 TLS 的服务端身份。非空 = 走 TLS（且已把本端 pin 打印给调用方）；
  // 空 = 明文。由宿主壳注入（与 input/capture 同一模式）：common 不认识 Schannel，
  // 也不该猜证书从哪来。壳必须先在启动时打印 session_tls=on spki_pin=<hex> 或明文的告警。
  transport::TlsServerIdentity* tls_identity{nullptr};
  // 建立阶段的几个窗口全部从这一处取（派生关系见 session_budget.hpp）。原来是三个
  // ��不相干的写死常数，慢机器上依次到期。
  //
  // 打洞那一份在壳注入的 `udp_punch` 回调里（PunchConfig::timeout_ms）：壳必须用同一个
  // `budget.punch_ms` 去构造，否则又变回两个来源。
  SessionBudget budget{SessionBudget::Default()};
  // ---- 对端静默与自家卡死（2026-12-10，COL-242）----
  //
  // 判活**不能只活在会话循环里**。现场（pid=14956）的循环卡在 GDI 回退后的重配里 16 分钟，
  // 对端早已发过 FIN —— `netstat` 上那条会话一直停在 CLOSE_WAIT，因为没有任何线程再去读它；
  // 而九秒静默判死只在 `session.Pump()` 里跑，循环不动，判死也就不动。用户看到的是
  // 界面一直写「被控制中」，单会话宿主也不再接第二条连接。
  //
  // 所以这里有两道判据，都由**会话循环之外的线程**执行：
  //   * peer_silent_ms —— 一个字节都收不到持续这么久：宿主主动收工（`session.end
  //     reason=peer_silent` + 关通道），循环下一拍走既有出口（放键、统计、回等会话）。
  //     **未设置 = 由 channel 心跳窗口推出**（见 [PeerSilentWindowMs]，默认 12000ms），
  //     所以它不是第二个与心跳无关的事实源。它比传输层提前判死的那条长一个心跳周期，
  //     是**兜底**：正常路径上传输层先判死，它一次都不会开火。
  //     显式设置则覆盖（单测/诊断用）；设 0 = 关。
  //   * host_stall_exit_ms —— 循环整整这么久没有推进过一拍：本进程已经失去收工的能力
  //     （采集/编码/写其中的某一跳卡死），只能让壳重启它。配对码不变（见
  //     ControlledRestartPolicy），重启后界面自然回到「在线」。
  // 两者都关掉（0 / 未设置且心跳窗口为 0）只许出现在单测/诊断里。
  std::optional<std::uint32_t> peer_silent_ms{};
  std::uint32_t host_stall_exit_ms{45000};

  // 实际生效的兜底窗口：唯一推导点。看门狗与用例都读这一处，免得两边各写一遍公式。
  std::uint32_t PeerSilentLimit() const {
    return peer_silent_ms.value_or(PeerSilentWindowMs(channel.heartbeat_ms,
                                                      channel.heartbeat_miss));
  }
  // 可选出参：建链后填入协商版本与对端 pin（宿主据此写 session.tls 日志，测试据此断言版本）。
  transport::SessionTlsInfo* tls_info{nullptr};
  // 外部停止信号（可空）：置位后 accept 循环退出并返回 Ok。FFI 的 disconnect 与自动化用它；
  // CLI 不设这个指针，行为与以前完全一致。
  std::atomic<bool>* stop_requested{nullptr};
  // 会话循环空闲睡眠（NYCD-506 P1）：空 = sleep_for。Windows 壳注入高分辨率等待定时器，
  // 因为 Win11 新版本在启动约 3 秒后把普通 Sleep/sleep_for(1ms) 合并成 ~15.6ms（即使
  // timeBeginPeriod(1) 成功），循环、光标采样和 WGC 轮询会被压到 ~30 拍/秒以下。
  // NYCD-511 L2：只在有活跃视频/采集时调用；空闲或 video_enable off 时仍走 sleep_for，
  // 回到 NYCD-433 的省电节拍（Windows 上 ~64 拍/秒）。
  using SleepMsFn = void (*)(std::uint32_t ms);
  SleepMsFn sleep_ms{nullptr};
  // 回声模式（P1-3 联调专用）：把收到的 Input 解出来再编回去发回对端。
  // P1-5 起由真实媒体/输入路径取代，届时本开关应删除而不是留着"备用"。
  bool echo{false};
  // 每收到一条合法 Input，就把 wire JSON 以 `input_rx <json>` 一行打到 stdout。
  // 供 E2E 脚本断言（只含 Input 字段，没有敏感信息）。
  bool echo_input{false};
  // 只回声、不注入：即使有可用 InputBackend 也不碰 SendInput。
  // 自动化测试必须用它，避免劫持主控鼠标键盘；真实注入只手工执行。
  bool echo_only{false};
  // 收到并处理这么多条之后退出（0 = 不限）。联调脚本靠它让 host 自然结束。
  std::uint32_t max_messages{0};
  bool print_port{true};
  // 长驻循环持有的监听（非拥有；null = RunHost 自己开、自己关）。
  //
  // 为什么把这个洞开出来：`--serve` 的每条会话以前都在 RunHost 里 OpenListener/关闭一次，
  // 会话之间有一段**端口没开**的窗口（失败后还要先睡 200ms 起翻倍的退避）。直连的第二次
  // 连接（已信任地址不再弹确认框时几乎是立刻拨的）正好落在窗口里：排队中的 TCP 被
  // closesocket 打成 RST，客户端看到 `SSLHandshakeException: connection closed`。
  // 监听是一条**服务**的属性，不是一条**会话**的属性，所以由长驻循环开一次、活到最后。
  transport::Listener* listener{nullptr};
  // 本机可供局域网主控端直连的 IPv4（壳探测、LanIPv4Candidates 过滤后填入）。
  // 只用于启动横幅 `lan_addr=<ip>:<port>`：用户要填的那个"地址"就是这里打印的值，
  // 不必自己去 ipconfig 找。空表 = 不打印（不猜、不写回环）。
  std::vector<std::string> lan_ipv4;
  // ---- 中继：与直连**同时**武装（2026-12-04，NYCD-145）----
  //
  // 非空 = 本进程除了监听本地端口，也接受信令服务推送来的中继票：谁先到谁服务，一次一条会话。
  // 以前这里是 `transport::RelayEndpoint relay`，语义是"**不**监听本地端口、只拨中继"——
  // 一个进程只能在两种传输里选一种。那条互斥正是"换到蜂窝网络就连不上"的根因：宿主要么
  // 只等局域网直连（私网地址在另一个网络上永远到不了），要么只听中继（局域网直连也没了）。
  //
  // 为什么是"取票的回调"而不是一张票：票是信令**推送**来的，一次运行会来很多张，且每张
  // 一次有效。把它当成启动参数，就仍然是"启动时定死一种传输"。
  // 回调必须不阻塞：返回 Status::Timeout / Status::Busy = 这一刻没有票（不是错误）。
  using RelayGrantSource = std::function<Status(transport::RelayEndpoint*)>;
  RelayGrantSource relay_grant;

  // ---- UDP 打洞（NYCD-158）：与直连、中继**同时**武装的第三条路 ----
  //
  // 非空时 RunHost 每等一拍就顺带问一次"有没有对端想打洞"。返回 Ok 且 *out 非空 = 一条
  // **已经打通**的通道（打洞 + 可靠流都在回调里做完了），RunHost 拿它跑与另外两条路完全
  // 相同的 AcceptSession —— pin 校验、版本协商、SRP 一字不改。
  //
  // 为什么把打洞放在回调里而不是 RunHost 里：打洞要信令（punch_offer 的转推），而 common
  // 不认识信令连接；回调是两者之间唯一的接口，失败原因由它自己打成 `p2p_path=udp_failed …`
  // 一行（不许被吞成 accept 超时）。没有对端时回调必须**快速**返回 Timeout/NotFound/Busy；
  // 真打起来时可以阻塞一个打洞预算（≤3s，两端的探测必须落在同一时间窗里）——
  // 这个"可以阻塞"由 RunHost 负责隔离：它把这条腿放在自己的线程上，等待线程继续取中继票
  // （NYCD-170，见 host_runner.cpp 的 PunchLeg）。
  //
  // facts 是这次会话自己的地址与 RTT（打洞阶段量的），由本层写进 `session_link=` 一行。
  // 回调不知道这些值时保持空白：日志写 unknown，不写 0.0.0.0 这种"看起来像地址"的假值。
  //
  // cancel（2026-12-07，NYCD-170）是**中止信号**：置位表示这一局已经不用打了（直连或中继
  // 先成），回调必须尽快返回（≤ ~50 ms，检查点落在探测循环与 STUN 收包的 20 ms 切片上），
  // 返回时交出的 socket 由本层关掉。它为什么必须出现在**签名**里而不是靠调用方自觉：
  // 打洞跑在自己的线程上（预算 ≤3 s），输掉这一局时那条线程必须能 join —— 没有这个信号
  // 就只能等满预算，而那正是"中继先接上、画面却还要再等 3 秒"的原因。
  using UdpPunchSource = std::function<Status(const std::atomic<bool>* cancel,
                                              std::unique_ptr<transport::Socket>* out,
                                              std::string* reason, LinkFacts* facts)>;
  UdpPunchSource udp_punch;

  // E2：非空时在会话主循环前强制 SRP-6a 配对，客户端必须持有同一个码
  // （两侧各自按 NormalizePairCode 规范化后才是 SRP 口令，见 nycdesk/common/pair_code.hpp）。
  std::string require_code;
  // 认证失败时是否把口令的 sha8 指纹打进日志（默认关，R-13）。
  //
  // 为什么默认关：6 位配对码只有 10^6 种，sha8 可离线穷举还原成码本身，而宿主日志几乎
  // 总会被拷进报告/工单/CI 产物。默认只打规范化后的长度（判定「两端规范化一不一样」
  // 的第一刀）；确实要跨端对照指纹时，运维显式开 --log-code-digest。
  // 三端同一口径：Android 的 `srp_code_failed` 只在失败后打，信令同理且有同名开关。
  bool log_code_digest{false};
  // 「本次会话不认证」的显式授权（2026-12-01，NYCD-82）。
  //
  // 空 require_code 以前等价于「跳过 SRP 并照常跑业务消息」——于是只要启动时不带
  // --require-code，任何能连上端口的人都能看画面、发输入，而日志里看不出来。现在空码
  // **不再**是一个可用的默认值：没有 require_code 就必须显式置这一位，否则 RunHost
  // 直接拒绝启动（Status::InvalidArgument）。
  //
  // 这一位只能由**调用方在知道自己要什么**的时候置：宿主壳的 --allow-unauthenticated、
  // 回环自测（peer --both）、协议单测的夹具。任何产品路径都不该把它当成默认值传。
  bool allow_unauthenticated{false};
  // 注入后端（可空）。非空且 `echo_only == false` 时，收到的 Input 会经 InputPipeline 真正注入；
  // 以下三种情况调用 ReleaseAll()，避免远端断开后本地卡键：
  //   * 收到 Bye（立即）；
  //   * 通道进入 Closed / 接收出错；
  //   * 连续 3 秒一个字节都没收到（心跳间隔 3s，说明链路已断，不等 channel 判死）。
  // 只有宿主角色会跑 RunHost；client 端不经过这里，因此不会误触发注入。
  media::InputBackend* input{nullptr};

  // ---- P1-5 会话端到端：视频发送 ----
  // video 为 true 时，Tick 循环按 fps 取帧 → 编码 → 分片发送。
  bool video{false};
  std::uint16_t video_fps{30};
  std::uint32_t video_bitrate_kbps{8000};
  // >0 时发满这么多帧即停发并打印 `video_tx ...`（0 = 不限，直到会话结束）。
  std::uint32_t video_frames{0};
  // 激励图：非空时每帧重复使用这张 BMP（不需要真实桌面捕获，用于离线/CI）。
  std::string stimulus_bmp;
  // 激励帧序列（--stimulus-seq）：按会话时间轮流播放，用于复现「窗口在动」的场景。
  // 为什么按**时间**取帧而不是按「发出去的帧号」：静止跳帧生效时发帧节奏由内容决定，
  // 按帧号取会让「内容的变化速度」跟着跳帧策略一起变 —— 那样测出来的就不是同一段内容了。
  std::vector<std::vector<std::uint8_t>> stimulus_frames;
  int stimulus_frame_width{0};
  int stimulus_frame_height{0};
  std::uint16_t stimulus_frame_interval_ms{33};
  // ---- 静止画面检测（2026-11-30 四件套之一）----
  //
  // 画面没有真实变化时**不编码、不发帧**。判据是「降采样亮度格的脏块数」，不是整帧哈希：
  // 真实桌面每帧都有 ±1..3 的抖动，整帧哈希永远不相等，静止检测就永远进不去 ——
  // 用户那条 24 KB/s 的链路上一半带宽就是这么烧在「什么都没变」的画面上。
  //
  // 为什么放在 runner 而不是采集后端：GDI 每拍都返回一帧、WGC 桌面静止时返回 Timeout，
  // 两个后端对「有没有新内容」的回答完全不同（capture_gdi.cpp 文件头写明了这条差异）。
  // 把判据放在拿到像素之后，两个后端就是同一条产品路径。
  bool static_skip{true};
  // 静止心跳（每秒补一帧）已删除（2026-12-01）：那一帧几乎总是 IDR，低码率下直接吃预算。
  // 静止期的活性由 session.stats 与 TCP 本身承担，媒体帧只在画面真变了时发。
  // 判据参数（脏块阈值/进静止的连续帧数/ROI 宏块对齐），默认值见 common/media/frame_change.hpp。
  media::ChangeConfig change;
  // ---- 文字区域保护（同一批）----
  //
  // 打开后：文字/边缘块做非锐化掩模（抵消量化对细笔画的侵蚀），其余块可选平滑。
  // 这里给的是**强度档位**；什么时候开由下面的 text_protect_auto 按目标码率决定，
  // 启动参数显式给了强度就按固定开着跑（两者互斥，见 host_runner.cpp 里的注释）。
  media::RegionFilterConfig region_filter{};
  // 文字保护的自动开关（双阈值滞回）：目标码率 ≤ enter 开，≥ exit 关，中间保持。
  // 为什么是滞回而不是单阈值：开关会改变编码器输入像素的外观（字更锐、平涂更平），
  // 单阈值在码率抖于阈值上下时会逐帧切换，主控端看到的是「字一会儿清楚一会儿糊」。
  // 为什么默认自动：800 kbps 以下小字必糊，这是带宽事实而不是用户偏好；强度仍是 1（半强度），
  // 且只在弱链路上生效，正常链路上这条路径一次都不会被打开。
  bool text_protect_auto{true};
  std::uint16_t text_protect_enter_kbps{800};
  std::uint16_t text_protect_exit_kbps{1200};
  // 内层门：文字覆盖率（文字块/全帧）的进入与退出阈值。实测覆盖率：密排文字页 0.127、
  // 彩色小字页 0.163、照片页 0.000。4% 进入、1.5% 退出，普通 UI 标签落在 2~8% 能进。
  double text_protect_enter_ratio{0.04};
  double text_protect_exit_ratio{0.015};
  media::TextMaskConfig text_mask{};
  // 视频发满这么多毫秒就收工（0 = 不限）。测量用：`--frames N` 是「发满 N 帧」，
  // 而在静止跳帧生效时帧数由内容决定，用时长才卡得住一段固定窗口的观测。
  std::uint32_t video_duration_ms{0};
  std::uint16_t display_id{0};
  // 捕获后端（可空）。非空且 stimulus_bmp 为空时走真实捕获；由平台层注入。
  media::CaptureBackend* capture{nullptr};
  CaptureLevel capture_preferred{CaptureLevel::WgcDisplay};
  // --capture 显式指定后端时为 true：强制使用该级别，初始化失败不降级（脚本要验证单一级别）。
  // 默认 false = A3「先探测后降级」。
  bool capture_forced{false};
  // 首选级别表（从优到劣），由宿主壳按**平台**注入：Windows 是 WGC→DXGI→WGC 窗口→GDI 四级，
  // Linux 只有 X11Shm 一档。为什么是注入而不是 common 写死：这是平台事实，不是会话策略，
  // 而 common 写死四级链就会在只有一档的平台上先白试三个不存在的级别，并在日志里报出
  // 从未发生过的降级（NYCD-47）。留空 = 只试 capture_preferred，绝不假设别的级别存在。
  std::vector<CaptureLevel> capture_ladder;

  // ---- 会话控制（schema_rev 12）：锁屏 + 隐私遮罩 ----
  // 平台层实现，可空。空 = 本端没有这条能力：收到请求一律回 CAPABILITY_UNSUPPORTED，
  // **不假装成功**（锁屏假成功会让用户离开一台其实没锁的机器）。
  // 为什么要注入而不是在 runner 里自己 Create：common 不认识 user32，也不该猜
  // 「窗口在哪块屏上、进程在不在交互会话里」——那些只有平台层知道。
  session::SessionControlBackend* session_control{nullptr};

  // ---- 平台编码能力的真值（F31）----
  // 来源是 MediaEngine::QueryCaps()，由宿主壳探测后传进来。为什么要传而不是在 runner 里
  // 自己探测：runner 在 common，不认识平台层；而判据（ValidateConfigAgainstCaps）也在
  // common，只有「探测」这一件事属于平台。known=false 表示本进程没有平台真值（如
  // --echo-only 且不捕获），此时能力判定一律按「不具备」处理，绝不猜。
  media::EncoderCaps encoder_caps{};
  bool encoder_caps_known{false};
  // --print-caps：探测并打印本机编码能力后退出的诊断入口（F31 的证据出口）。
  bool print_caps{false};
  // --encoder：编码器选择。默认 **Auto**（2026-12-09 NYCD-200 改）：有 usable 的硬件 MFT
  // 就用它，拿不到才回退软编，两条路都打日志。旧默认是 MfSoftware —— 现场实测同机
  // `encoder_cap ... NVIDIA H.264 Encoder MFT usable=1`，而 `host_state encoder=mf_software`
  // 把 1080p 压在约 3 fps，用户看到的是「指针不跟随」。软编留作显式回退
  // （`--encoder mf_software`），不再当默认：白扔 GPU 换来的是肉眼可见的卡。
  enum class EncoderChoice : std::uint8_t { MfSoftware, MfHardware, Auto };
  EncoderChoice encoder_choice{EncoderChoice::Auto};

  // ---- 降规格：把帧缩到更小的分辨率再编码 ----
  // 为什么在**会话层**决定：链路带宽是外部事实（2026-11-30 用户的家里 WiFi 只有约
  // 24 KB/s，而 1080p 关键帧 169 KB，拼帧必超时 → 画面永远出不来）。能改的只有"发多少
  // 像素"，而"缩到多大"是策略，不是 OS 调用 —— 平台层只提供 StretchBlt。
  media::ScaleRequest scale;
  // 缩放后端（可空）。空 + scale.requested() = 本平台没有实现：必须如实打一行
  // `video_scale available=0` 并**照原尺寸发**，不许假装缩了。
  media::FrameScaler* frame_scaler{nullptr};

  // ---- 光标通道（schema_rev 26，NYCD-201）----
  //
  // 本平台的**只读**指针来源（Windows = GetCursorInfo；拿不到就是 nullptr）。
  // nullptr = 本端不协商光标通道：`session.start.cursor_baked` 保持真实值（通常 true），
  // 主控端把指针从画面里看到 —— 与 rev 25 逐字节相同的行为，一条光标消息都不发。
  //
  // 为什么协商要等客户端开口：要不要停止烘焙取决于**主控端支不支持光标通道**，而会话
  // 建立时被控端不知道这件事（START 里没有这个字段，老客户端也不会发）。客户端的第一条
  // `session.cursor_shape_request`（shape_id = 0，语义是"我要光标通道"）就是那个声明。
  // 在它到达之前一律保持烘焙 —— 老客户端所以一个指针都不会丢。
  media::CursorSource* cursor_source{nullptr};

  // ---- 文件互传（schema_rev 21）----
  // 与 --allow-input 同一哲学：**默认拒绝接收**。没有这个开关时收到的 file_offer 一律
  // 回 file_reject reason=Denied 并打日志，绝不因为"协议里有这条消息"就默默收下文件。
  bool allow_file_transfer{false};
  // 落盘目录。空 = 壳没有可用目录（平台拿不到下载目录），此时拒绝并说明原因，
  // 绝不退化成"写到当前目录"。CLI 默认填 <下载目录>/NYCDesk。
  std::string file_recv_dir;
  std::uint64_t file_max_bytes{session::kFileMaxBytes};
  // 远端浏览器的根（schema_rev 30，NYCD-234；NYCD-512 改为整机）：file_list / file_get /
  // 写操作的相对路径都解到这里，越界与符号链接跳出在这一层被拒。空 = 整机根（Windows 上
  // 「此电脑」虚拟根列全部逻辑盘符，POSIX 上为 `/`）；非空 = 显式限制到该目录（--browse-root）。
  // 与 allow_file_transfer 同一个开关：浏览比收文件更敏感（它暴露的是文件名与目录结构）。
  std::string file_browse_root;
  // 非空：会话建立后主动把这份文件发给主控端（host → client）。传完就收工退出，
  // 这是 e2e 与诊断的口径（常驻宿主不会自己发文件）。
  std::string send_file;
  // ---- 独立文件通道（schema_rev 33，NYCD-328）----
  //
  // 文件字节走**另一条**连接（默认 7813），与画面/输入彻底解耦。开关与
  // allow_file_transfer 是**与**关系：没有文件传输授权时，开一条只用来拒绝的端口没有意义。
  //
  // 为什么服务对象由壳注入（file_channel_server）：监听是一条**服务**的属性，不是一条
  // **会话**的属性 —— 与会话监听同一条理由（NYCD-202）。每场会话重开一次端口会在会话之间
  // 留下一段"端口关着"的窗口，而主控端拿到令牌后是立刻拨的。
  std::uint16_t file_port{session::kDefaultFilePort};
  bool file_channel{true};
  // 非拥有：由壳（CLI / FFI）创建并跨会话复用。空 = RunHost 自己开一个（一次性模式）。
  session::FileChannelServer* file_channel_server{nullptr};
  // ---- 剪贴板（schema_rev 34，NYCD-328 阶段二）----
  //
  // 默认**开启**（用户 2026-12-27：三端各模式一致，界面不设开关）。不设启用闸门：
  // 协议侧始终接线，后端缺失时如实降级为 enabled_no_backend。
  // 平台后端（由壳注入）。空 = 本平台没有剪贴板实现（Linux 本版），宿主如实降级：
  // 收到对端通知照常记下，但本端读不出内容时回 CLIPBOARD_UNAVAILABLE。
  session::ClipboardBackend* clipboard_backend{nullptr};
  // --pull-clipboard：会话建立后收到对端剪贴板通知就拉一次内容写进本机剪贴板，做完收工。
  // 与 --send-file 同一条 CLI 口径（e2e/诊断用；常驻宿主不会自己拉）。
  bool pull_clipboard{false};
  // ---- 摄像头（schema_rev 21）：被控端第二路流 ----
  //
  // 默认**拒绝**。摄像头是隐私设备：用户没有显式 --allow-camera 时，宿主要在收到
  // camera_start 时回 denied、打一行 camera_denied，并且**连设备表都不枚举**
  // （设备表本身就是「这台机器有几台摄像头」这条隐私）。
  bool allow_camera{false};
  // 平台后端（由壳注入）。空 = 本平台没有摄像头实现；--camera-synthetic 时壳注入合成后端。
  media::CameraBackend* camera_backend{nullptr};

  // 麦克风（schema_rev 24）：与摄像头**同级但独立**的同意开关。
  //
  // 默认拒绝，--allow-audio 是唯一放行入口（与 --allow-input / --allow-camera 同一条纪律）。
  // 为什么必须是两个开关而不是一个「允许媒体设备」：用户要能只开麦克风（说话）不开摄像头
  // （不露脸），也要能只开摄像头。合成一个开关就把这两种最常见的组合变成了「两个都要」。
  bool allow_audio{false};
  // 平台后端（由壳注入）。空 = 本平台没有麦克风实现；--audio-synthetic 时壳注入合成后端。
  media::AudioCaptureBackend* audio_backend{nullptr};
  // 采集增益（dB，--audio-gain-db）。默认 0 = 一个字节都不改。
  //
  // 为什么增益放在**宿主**而不是主控端：麦克风电平低的现场在采集侧就已经低了
  // （-40 dBFS 的输入，主控端把它乘 10 倍只是把量化噪声一起放大）。这一级的实际值会
  // 随 audio_live 每秒上报，并且**按块峰值限幅**——加过头时 applied < requested，
  // 用户听到的是"没能更响"，不是"噼啪"。
  double audio_gain_db{0.0};

  // 被控端外放静音（schema_rev 29，COL-255）。平台后端由壳注入；空 = 本平台没有实现，
  // 会话层如实回 HOST_AUDIO_UNSUPPORTED（**不是**静默失败，也不是假装成功）。
  //
  // 为什么它与上面的 allow_audio 无关：那条是「允许远端听本机麦克风」，这条是「让本机的
  // 扬声器安静」。两者互不授权 —— 允许听麦克风并不等于允许替用户关外放，反过来也一样。
  session::HostMuteBackend* host_mute{nullptr};

  // ---- 故障注入：跳过 [from, from+count) 这些帧不发送 ----
  // 只服务 --keyframe-selftest：要证明「组帧器请求 → 线上 keyframe_request → 编码器强制
  // IDR」这条链，必须先在**真实链路上**制造一次整帧丢失。客户端自己丢包做不到
  // （PeerSession 拥有通道），所以在发送侧跳过。count=0 = 关闭（默认，生产路径零影响）。
  std::uint32_t drop_video_from{0};
  std::uint32_t drop_video_count{0};

  // ---- 故障注入：按概率丢帧（验收用，默认 0 = 关闭）----
  // 连续性丢包（上面那对字段）只能造一次突发；「5% 持续丢包 30 秒」这种场景需要
  // 逐帧采样。判定必须是 (frame_id, seed) 的纯函数，否则同一份数字复现不出来。
  std::uint32_t drop_video_rate_percent{0};
  std::uint32_t drop_video_rate_seed{0};

  // ---- 故障注入：周期性突发丢帧（验收用，默认 0 = 关闭）----
  // 真实弱网的丢包是**成簇**的：一次拥塞丢掉相邻几帧，客户端随即要 IDR。
  // 独立同分布的 5% 丢包极少出现「连丢 3 帧」（组帧器只在跳跃 >2 帧时才要关键帧），
  // 所以它根本触发不到闸门；要验闸门必须造可重复的簇。
  // 判定：frame_id % period < length。
  std::uint32_t drop_video_burst_period{0};
  std::uint32_t drop_video_burst_length{0};
};

// 本次配置是否说清了「怎么认证」：有配对码（SRP），或显式声明不认证。
//
// 抽成函数是因为它有两个调用点、判据必须完全一致：宿主壳用它**在副作用之前**拒绝启动
// （建 TLS 身份、连信令、注册端口都算副作用），RunHost 用它兜底（FFI/peer/单测这些
// 不经过壳的入口）。两处各写一份的话，迟早出现"壳放行、runner 拒绝"这种只有日志能看出来的分歧。
bool HostAuthConfigured(const HostConfig& config) noexcept;

// 打印「拒绝启动」的审计行与可照做的提示。壳与 RunHost 共用，避免两处文案漂移。
void ReportHostAuthRefusal();

// 返回 Ok = 正常跑完（或对端正常关闭）；其余为致命错误。
Status RunHost(const HostConfig& config);

// 长驻会话循环（`--serve`）：监听只开一次，每条会话结束后**回到同一条 listener**。
//
// @param serve false = 等价于一次 RunHost（一次性宿主，行为与以前逐字节相同）。
// @param backoff_max_ms `--serve-backoff-max`：连续失败时的最大重试间隔。
//
// 为什么端口不能在会话之间关：客户端在探测（只看证书）与会话（真正建链）之间是两条 TCP，
// 已信任地址没有确认框，第二条几乎紧接第一条拨出；旧实现里 RunHost 每次返回都会
// closesocket(listener)，排队中的第二条连接被 RST —— 用户看到的是「第一次能连，再连必失败」
// （NYCD-202）。退避保留，但它现在只影响「多快再取一条连接」，不再让端口消失。
Status RunHostServe(const HostConfig& config, bool serve, std::uint32_t backoff_max_ms);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_RUNNER_HPP_
