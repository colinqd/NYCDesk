// 被控端薄壳（P1-3）。**只解析 flag 并调用 RunHost**，不含任何业务判断。
//
// 为什么薄：宿主是长期驻留进程，逻辑一旦写在 main() 里就不可测、不可复用。
// 会话/传输的全部行为都在 common 的 runner + channel 里（那些有单测），
// 这里只做「命令行 → 配置结构体」的翻译，坏了也只是参数错。
// 唯一例外：走信令时要把「对外公布的候选地址」和「监听地址」分开决策，
// 否则默认 127.0.0.1 会被登记成 candidate.addr，手机主控连回自己。
// 另外一处同样是**入参规范化**而不是会话策略：`--bitrate` 不得低于该分辨率档位的码率地板，
// 参数定型后立刻纠正并留 reason=below_floor（见下面 bitrate_floor 那段）。

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "lan_address.hpp"
#include "desktop_watch.hpp"
#include "capabilities.hpp"
#include "port_map.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/display_wire.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/common/redact.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/host_settings.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/config_trace.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/platform/user_directories.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/camera.hpp"
#include "nycdesk/media/frame_scale.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/platform/display.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/clipboard_channel.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/inject_gate.hpp"
#include "nycdesk/session/relay_grant.hpp"
#include "nycdesk/session/synthetic_cursor.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/signaling/link_supervisor.hpp"
#include "nycdesk/signaling/punch_exchange.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/net_local.hpp"

// 设备身份是**平台无关契约**（声明在 common/platform，实现在平台层）：
// Windows = CNG 容器 + 不可导出策略，Linux = 本用户私有的 EC 密钥文件。
// 放在这里而不是 #if _WIN32 里面，是因为「Linux 宿主没有身份」正是本交付要消掉的缺口。
#include "nycdesk/platform/device_identity.hpp"
#include "nycdesk/platform/app_data_directory.hpp"
#include "nycdesk/platform/host_instance.hpp"
#include "nycdesk/platform/parent_lifetime.hpp"

#if defined(_WIN32)
// 会话控制（锁屏 + 隐私遮罩）只有 Windows 实现。非 Windows 宿主不注入后端，
// 收到请求一律回 CAPABILITY_UNSUPPORTED —— 如实说不支持，不假装做了。
#include "session_control_win.hpp"
// 顶层异常取证（NYCD-136）：真机上崩一次只留下事件日志的一行「模块 unknown / 偏移 0x2」，
// 没有调用方、没有符号，归因无从上手。Windows 侧在进程内把「死在哪」写下来。
#include "crash_handler.hpp"
// 显示拓扑自证（NYCD-243）：Flutter 窗口在「只有间接/虚拟显示器」的机器上整块空白，
// 而同机 Chrome/记事本正常 —— 用户看到的是「你们的 App 坏了」。枚举在这里、判定在 common。
#include "nycdesk/platform/display_topology_win.hpp"
#include "precise_sleep.hpp"
#endif

namespace {

// 平台层自己那道注入闸门是否开着。**只有 Windows 有这一道**：`win_media/input_win.cpp`
// 的 Send() 判 NYCDESK_ALLOW_INJECT（2026-11-30「注入落进用户真实桌面焦点窗口」事故的护栏）。
// Linux 的 XTest 后端没有这道判定——能连上 X server 就是它的授权粒度。
//

// 通用 addr:port 解析（--via-signaling 用；--listen 已有自己的 ParseListen）。
bool ParseEndpoint(const char* text, char* host, std::size_t host_capacity, std::uint16_t* port) {
  const char* colon = std::strrchr(text, ':');
  if (colon == nullptr || colon == text || host_capacity == 0) {
    return false;
  }
  const std::size_t length = static_cast<std::size_t>(colon - text);
  if (length >= host_capacity) {
    return false;
  }
  std::memcpy(host, text, length);
  host[length] = '\0';
  const long value = std::strtol(colon + 1, nullptr, 10);
  if (value <= 0 || value > 65535) {
    return false;
  }
  *port = static_cast<std::uint16_t>(value);
  return true;
}

void PrintUsage() {
  std::printf(
      "用法: nycdesk_host [选项]\n"
      "  --listen <addr:port>   监听地址（默认 127.0.0.1:0；走信令且需对外可达时自动改绑 0.0.0.0）\n"
      "  --print-port           启动后打印真实端口（联调脚本读这一行）\n"
      "  --echo-input           收到 Input 解码后再编码回发，并向 stdout 打印 input_rx <json>\n"
      "  --echo-only            只回声/只统计，不创建注入后端（自动化测试必用）\n"
      "  --max-messages <N>     处理 N 条后退出（0 = 不限，默认 0）\n"
      "  --require-code <配对码> 会话前强制 SRP-6a 配对（6–64 位，字符不限，不能用 @；客户端须给 --code）\n"
      "  --require-code-file <path> 同 --require-code，但从文件读（一行、去掉首尾空白）；码不进 argv，\n"
      "                         适合 systemd/service 单元（与 --require-code 只能给一个）\n"
      "  --allow-unauthenticated 显式声明本会话**不认证**（任何能连上端口的人都能看画面、发输入）。\n"
      "                         不给 --require-code 也不给这一位时宿主拒绝启动（2026-12-01）\n"
      "  --log-code-digest      认证失败时额外打印口令的 sha8 指纹（默认关；sha8 可被穷举还原成码）\n"
      "  --video                开启视频发送（捕获或激励图 → 编码 → 分片发送）\n"
      "  --fps <N>              视频帧率（默认 30）\n"
      "  --bitrate <kbps>       目标码率（默认 8000）\n"
      "  --max-width <px>       降规格：宽度缩到这么小、高度等比（弱网出不来画面时用；默认不缩）\n"
      "  --scale <0.25..1.0>    降规格：等比缩小系数（与 --max-width 二选一）\n"
      "  --frames <N>           发满 N 帧停发并打印 video_tx（0 = 不限，默认 0）\n"
      "  --duration-ms <ms>     视频发满这么多毫秒就收工（0 = 不限，默认 0；静止跳帧时按帧数卡不住窗口）\n"
      "  --no-static-skip       关掉静止画面跳过（对照测量用：同一段内容在改前/改后各跑一次）\n"
      "  --static-cell-threshold <n> 静止检测的脏块亮度阈值（默认 6；越小越敏感）\n"
      "  --text-protect <auto|0|1|2> 文字区域保护强度（默认 auto = 按目标码率双阈值滞回开关；给固定档位即关自动）\n"
      "  --text-protect-enter-kbps <kbps> 自动开启文字保护的码率阈值（默认 800）\n"
      "  --text-protect-exit-kbps <kbps> 自动关闭文字保护的码率阈值（默认 1200）\n"
      "  --region-smooth <0|1|2> 非文字区域平滑档位（默认 0）\n"
      "  --stimulus-bmp <path>  用一张 BMP 作为每帧内容（不需要真实桌面捕获）\n"
      "  --stimulus-seq <dir>   用目录里按文件名排序的 *.bmp 轮流作每帧内容（复现「窗口在动」）\n"
      "  --stimulus-frame-ms <N>  --stimulus-seq 的每帧时长（默认 33ms ≈ 30fps）\n"
      "  --display <id>         捕获显示器编号（默认 0）\n"
      "  --capture <wgc|dxgi|gdi> 强制捕获后端（默认按阶梯选 wgc）\n"
      "  --encoder <mf_software|mf_hardware|auto> 编码器选择（默认 auto = 有 usable 硬编就用它，\n"
      "                         拿不到才回退软编；mf_software 是显式回退，不再当默认）\n"
      "  --print-caps           探测并打印本机编码能力（QueryCaps）后退出（不监听）\n"
      "  --drop-video-frames <start>:<count> 故障注入：跳过这些帧不发送（配合 client --keyframe-selftest）\n"
      "  --drop-video-rate <pct>[:<seed>] 故障注入：按百分比逐帧丢包（帧号+seed 决定，可复现）\n"
      "  --drop-video-burst <period>:<len> 故障注入：每 period 帧丢前 len 帧（造可重复的丢包簇）\n"
      "  --advertise <addr[:port]> 登记到信令服务的候选地址（默认自动探测 LAN IPv4；显式给 127.0.0.1\n"
      "                         即回环自测；带端口 = 登记端口的覆盖值，走中继/隧道时用；暂不支持 IPv6 字面量）\n"
      "  --via-signaling <addr:port> 先向信令服务注册（TLS 1.3 + SPKI pin）再监听；\n"
      "                         挂上信令后同时接受推送来的中继票（直连与中继两条路同时武装，\n"
      "                         没有「切换模式」这种参数）\n"
      "  --tls-pin <64 hex>    信令服务证书 SPKI SHA-256（--via-signaling 时必填）\n"
      "  --stun <addr:port>    打洞用的 STUN（缺省：信令主机:3478 → 内置兜底；只在 --via-signaling 下有效）\n"
      "  --via-relay            兼容保留：收下但不改变行为（中继与直连同时武装）；无 --via-signaling 时报错\n"
      "  --relay-reauth / --relay-sessions / --relay-wait-ms 已删除（2026-12-04）：传入即报错退出\n"
      "  --identity-dir <dir>   设备身份密钥目录（默认 %%LOCALAPPDATA%%/NYCDesk/identity）\n"
      "  --instance-dir <dir>   实例锁记录的目录（默认 %%LOCALAPPDATA%%/NYCDesk；只给联调/验收用，\n"
      "                         桌面壳永远读默认目录）\n"
      "  --print-identity       只打印本机设备身份（不连信令、不监听）后退出\n"
      "  --tls-cert-pfx <path> 会话通道的服务端身份（PKCS#12；部署身份，优先于持久自签）\n"
      "  --tls-identity <path>  会话身份落盘的基础路径（默认 %%LOCALAPPDATA%%/NYCDesk/host-identity，\n"
      "                         写 <path>.pfx（证书+私钥；Linux 0600 / Windows DACL）；跨重启复用同一张证书）\n"
      "  --reset-tls-identity   删除会话身份后退出（下次运行生成新身份，主控端需重新确认指纹）\n"
      "  --tls-cert-password <pw> PKCS#12 口令（默认空）\n"
      "  --tls-client-pin <64 hex> 要求客户端出示证书并 pin 住它的 SPKI（双向认证；默认不要客户端证书；\n"
      "                         空串或非 64 位 hex 在启动时即拒，不会静默关闭双向认证）\n"
      "  --insecure-plaintext  会话通道**明文 TCP**（仅开发/回环；启动时打印 session_tls=off 并告警）\n"
      "  --no-input             只传画面、不注入键鼠（反方向的调试开关；桌面壳不传它）\n"
      "  --allow-input          显式授权远程注入（默认**拒绝**：长驻不等于默认放权）\n"
      "  --allow-camera         显式授权采集本机摄像头并推给主控端（默认**拒绝**；与 --allow-audio 互不牵连）\n"
      "  --camera-synthetic     用合成摄像头替代真实设备（没有摄像头的机器/CI；仍需 --allow-camera）\n"
      "  --allow-audio          显式授权采集本机麦克风并推给主控端（默认**拒绝**；与 --allow-camera 互不牵连）\n"
      "  --deny-media           测试与取证用（不是产品开关）：即使给了 --allow-camera/--allow-audio\n"
      "                         也按拒绝处理，日志打 reason=deny-media\n"
      "  --audio-synthetic      用合成麦克风替代真实设备（没有声卡的机器/CI；仍需 --allow-audio）\n"
      "  --audio-gain-db <db>   采集增益（默认 0）。按块峰值自动限幅，加过头时实际值会低于请求值，\n"
      "                         每秒的 audio_live 行同时给出 rms_dbfs 与实际应用值（-24..24）\n"
      "  --cursor-synthetic    光标通道用「合成指针」验收：指针位置 = 最近一条入站输入的位置，\n"
      "                         不读也不写系统光标、不注入。只给自动化验收用（日志打\n"
      "                         cursor_source=synthetic），产品路径不要开。\n"
      "  --serve                长驻：一条会话结束后继续等会话（直连或中继，先到先得；需固定 --listen 端口）\n"
      "  --file-port <port>     独立文件通道的端口（默认 7813；0 = 内核分配）。文件字节走这条\n"
      "                         独立连接，不再与画面/输入共用一条 TCP（schema_rev 33）\n"
      "  --no-file-channel      关掉独立文件通道，退回会话内文件族（排障用：\n"
      "                         \"是不是那条新连接的问题\"必须能用一个开关回答）\n"
      "  --allow-file-transfer  显式授权文件互传（默认**拒绝**）\n"
      "  --file-recv-dir <dir>  接收文件的落盘目录（默认 <下载目录>/NYCDesk；需 --allow-file-transfer）\n"
      "  --browse-root <dir>    远端文件浏览的根目录（默认用户主目录；需 --allow-file-transfer）\n"
      "  --send-file <path>     会话建立后主动把这份文件发给主控端，传完收工（需 --allow-file-transfer）\n"
      "  --pull-clipboard       收到对端剪贴板通知后拉一次内容写进本机剪贴板并收工\n"
      "  --parent-pid <pid>     生命周期归属：起我的那个进程（桌面壳）。它一消失，本进程走正常\n"
      "                         收工路径退出（放锁、删实例记录、停采集）。不给 = 手工起的，\n"
      "                         不受任何人收走。\n"
      "  --profile <prod|test>  档位（默认 prod）。test = 测试台：独立身份/锁作用域、不读写生产设置，\n"
      "                         且生产宿主在跑时拒绝启动（残留的测试台不会再顶掉正在用的被控端）。\n"
      "  --serve-backoff-max <ms> 长驻时连续失败的最大退避（默认 5000）\n"
      "  --peer-silent-ms <ms>   对端一个字节都不发持续这么久就收工（默认由心跳窗口推出 = 12000；0 = 关）\n"
      "  --host-stall-ms <ms>    会话循环这么久没有推进就按卡死退出、由壳重启（默认 45000；0 = 关）\n"
      "  --reset-identity       删除本机设备身份后退出（下次运行会生成新身份）\n"
      "  --pair-code <配对码>  自设配对码：长期有效，直到下次改码（6–64 位，字符不限，不能用 @；空格与连字符忽略）\n"
      "  --settings-file <path> 自设配对码的保存位置（默认 %%LOCALAPPDATA%%\\NYCDesk\\host-settings.json）\n"
      "  --privacy-text <text>  自定义隐私屏文本（支持多行；仅本次运行覆盖设置文件里的 privacy_text）\n"
      "  --privacy-image <path> 自定义隐私屏图片（PNG/JPG 本地路径；仅本次运行覆盖 privacy_image；\n"
      "                         有图片时优先于文本；加载失败保持纯黑并打一行日志）\n"
      "  --reset-pair-code      清除本机保存的自设配对码后退出（下次运行回到随机码）\n"
      "  --help                 显示本帮助\n");
}

// 会话身份基础路径（NYCD-171）：显式优先，否则平台默认目录。
// 测试档位默认**不落盘**：ctest / 联调脚本每跑一次就在用户的 LOCALAPPDATA 里种一张长期
// 身份（以及一个 CNG 容器），既违反"测试不留持久状态"，也会让测试之间互相共享同一个身份；
// 显式给 --tls-identity 时才持久化。
std::string ResolveSessionIdentityPath(const std::string& explicit_path, bool test_profile) {
  if (!explicit_path.empty()) {
    return explicit_path;
  }
  if (test_profile) {
    return std::string();
  }
  const std::string app_data = nycdesk::platform::DefaultAppDataDirectory();
  return app_data.empty() ? std::string() : app_data + "/host-identity";
}

// 两个目录是否指向同一个身份：只做大小写/分隔符规范化，不做 realpath。
//
// 用在这里的唯一目的，是在「删除身份 / 注册身份」之前拦住手滑：
// 测试档位指着生产身份目录跑，隔离就是假的。规范化足以覆盖 Windows 大小写不敏感
// 与用户手打斜杠这两种常见写法；不做 realpath 是因为符号链接不是这条判定的对手。
bool SameIdentityDirectory(const std::string& left, const std::string& right) {
  if (left.empty() || right.empty()) {
    return false;
  }
  const auto normalize = [](const std::string& path) {
    std::string text = path;
    while (!text.empty() && (text.back() == '\\' || text.back() == '/')) {
      text.pop_back();
    }
#if defined(_WIN32)
    for (char& character : text) {
      if (character == '/') {
        character = '\\';
      }
      character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
#endif
    return text;
  };
  return normalize(left) == normalize(right);
}

bool ParseListen(const char* text, nycdesk::session::HostConfig* config) {
  const char* colon = std::strrchr(text, ':');
  if (colon == nullptr || colon == text) {
    return false;
  }
  const std::size_t host_length = static_cast<std::size_t>(colon - text);
  if (host_length >= sizeof(config->bind_addr)) {
    return false;
  }
  std::memcpy(config->bind_addr, text, host_length);
  config->bind_addr[host_length] = '\0';
  const long port = std::strtol(colon + 1, nullptr, 10);
  if (port < 0 || port > 65535) {
    return false;
  }
  config->port = static_cast<std::uint16_t>(port);
  return true;
}

bool ParseCapture(const char* text, nycdesk::CaptureLevel* level) {
  if (std::strcmp(text, "wgc") == 0) {
    *level = nycdesk::CaptureLevel::WgcDisplay;
    return true;
  }
  if (std::strcmp(text, "dxgi") == 0) {
    *level = nycdesk::CaptureLevel::DxgiDuplication;
    return true;
  }
  if (std::strcmp(text, "gdi") == 0) {
    *level = nycdesk::CaptureLevel::GdiDesktop;
    return true;
  }
#if !defined(_WIN32)
  if (std::strcmp(text, "x11") == 0 || std::strcmp(text, "x11_shm") == 0) {
    *level = nycdesk::CaptureLevel::X11Shm;
    return true;
  }
#endif
  return false;
}

// 本平台真实存在的捕获档位（从优到劣）。宿主壳是唯一知道平台的地方，这张表由它注入
// HostConfig：此前 common 里写死的那张 Windows 四级链在 Linux 上会先白试三个不存在的级别，
// 然后把「从未发生的降级」写进日志（NYCD-47）。所以 Linux 只有一档 X11Shm。
#if defined(_WIN32)
constexpr nycdesk::CaptureLevel kPlatformCaptureLadder[] = {
    nycdesk::CaptureLevel::WgcDisplay, nycdesk::CaptureLevel::DxgiDuplication,
    nycdesk::CaptureLevel::WgcWindow, nycdesk::CaptureLevel::GdiDesktop};
#else
constexpr nycdesk::CaptureLevel kPlatformCaptureLadder[] = {nycdesk::CaptureLevel::X11Shm};
#endif

// 本机 IPv4（含前缀）：枚举走 common 的 net_local.hpp（net_bsd.cpp 里唯一一份实现），
// 这里只把结果摊成地址表交给纯决策逻辑 —— 候选地址挑谁由 lan_address.hpp 决定。
std::vector<std::string> LocalIPv4Addresses() {
  std::vector<nycdesk::transport::LocalIpv4> found;
  (void)nycdesk::transport::EnumerateLocalIpv4(&found);
  std::vector<std::string> addresses;
  addresses.reserve(found.size());
  for (const nycdesk::transport::LocalIpv4& entry : found) {
    addresses.emplace_back(entry.addr);
  }
  return addresses;
}

// 建信令连接的超时：一次 TLS 1.3 握手 + 一个 RTT，5s 对跨洲链路也够；
// 首次启动与运行期重连**用同一个值**（两处各写一个会得到「重连比启动更急」的怪行为）。
constexpr std::uint32_t kSignalingDialTimeoutMs = 5000;

// 信令链路的两个外部实现：IO（ClientLink）与状态出口（LinkStateReporter）。
// 定义在文件级而不是 main 里：心跳线程在会话期间一直跑，而首次注册那个 if 块
// 在会话开始前就结束了 —— 把这两个对象留在块内就是给线程一个悬垂引用。
class ClientLink final : public nycdesk::signaling::Link {
 public:
  ClientLink(nycdesk::signaling::Client* client, const char* host, std::uint16_t port,
             std::string_view pin, const nycdesk::protocol::SignalingRegister* request)
      : client_(client), host_(host), port_(port), pin_(pin), request_(request) {}

  nycdesk::Status Connect() override {
    const nycdesk::Status dialed =
        nycdesk::signaling::DialSignaling(client_, host_, port_, pin_, kSignalingDialTimeoutMs);
    if (!nycdesk::IsOk(dialed)) {
      return dialed;
    }
    // 入站泵是唯一的读者：没有它，心跳的回复与中继推送会互相拆行。
    const nycdesk::Status pumped = client_->StartPushPump();
    if (!nycdesk::IsOk(pumped)) {
      client_->Close();
    }
    return pumped;
  }

  // 重连后的注册必须**复用同一个** device_id 与配对码：服务端对同一设备的重复注册
  // 是幂等的（registry.go 的 Register），这是「断线能自愈」的前提；换一个身份就是新设备。
  nycdesk::Status Register() override {
    nycdesk::protocol::SignalingRegisterReply reply{};
    return client_->Register(*request_, &reply);
  }

  nycdesk::Status Heartbeat() override {
    nycdesk::protocol::SignalingPingReply reply{};
    return client_->Ping(++nonce_, &reply);
  }

  void Drop() override { client_->Close(); }

  std::string LastErrorCode() const override { return client_->last_error().code; }

 private:
  nycdesk::signaling::Client* client_;
  const char* host_;
  std::uint16_t port_;
  std::string pin_;
  const nycdesk::protocol::SignalingRegister* request_;
  std::uint64_t nonce_{0};
};

// 状态的两条出口：stdout 给桌面壳（被控页那一行「信令在线 / 重连中」），
// stderr 给人读（宿主日志）。**只在状态变化时**打印 —— 每 3s 一行心跳没人看得下去。
class LinkStateReporter final : public nycdesk::signaling::Observer {
 public:
  void OnLinkState(const nycdesk::signaling::LinkSnapshot& snapshot) override {
    const char* state = nycdesk::signaling::LinkStateName(snapshot.state);
    if (snapshot.state == nycdesk::signaling::LinkState::Reconnecting) {
      std::printf("signaling_state state=%s attempt=%u next_in_ms=%u reason=%s code=%s\n", state,
                  static_cast<unsigned>(snapshot.attempts),
                  static_cast<unsigned>(snapshot.next_in_ms),
                  nycdesk::StatusName(snapshot.last_status), snapshot.last_error_code.c_str());
      std::fflush(stdout);
      // 身份类错误（pin 不符 / 链不完整）重试不会变好，但**必须原样说出来**：
      // 把它们洗成一句「正在重连」，用户会以为等一会儿就好（CREW：安全错误不许被重试洗掉）。
      std::fprintf(stderr,
                   "host: 信令链路断开（%s%s%s），第 %u 次重连将在 %ums 后"
                   "（同一设备身份与配对码，成功后自动重新注册）\n",
                   nycdesk::StatusName(snapshot.last_status),
                   snapshot.last_error_code.empty() ? "" : " code=",
                   snapshot.last_error_code.c_str(), static_cast<unsigned>(snapshot.attempts),
                   static_cast<unsigned>(snapshot.next_in_ms));
    } else if (snapshot.state == nycdesk::signaling::LinkState::Online) {
      std::printf("signaling_state state=online attempt=0\n");
      std::fflush(stdout);
      std::fprintf(stderr, "host: 信令在线（已注册）\n");
    } else {
      std::printf("signaling_state state=%s\n", state);
      std::fflush(stdout);
    }
    // 机器可读的一行：日志里「什么时候掉的、重连几次、为什么」不靠读人读文案。
    nycdesk::log::Event event("signaling.link");
    event.Role("host").Text("state", state).Count("attempt", snapshot.attempts);
    if (snapshot.state == nycdesk::signaling::LinkState::Reconnecting) {
      event.Count("next_in_ms", snapshot.next_in_ms)
          .Text("reason", nycdesk::StatusName(snapshot.last_status));
      if (!snapshot.last_error_code.empty()) {
        event.Text("code", snapshot.last_error_code);
      }
    }
    nycdesk::log::EventSink(std::cout).Write(event);
  }
};

}  // namespace

int RunMain(int argc, char** argv) {
#if defined(_WIN32)
  // 第一件事就装，参数解析期崩了也要有归因。没有开关：宿主一旦崩了，日志里没有
  // `host_crash` 那一行本身就是「这次没走到取证」的证据，而不是「取证被关掉了」。
  {
    const std::string app_data = nycdesk::platform::DefaultAppDataDirectory();
    const std::string crash_dir = app_data.empty() ? std::string() : app_data + "/crashes";
    nycdesk::platform::InstallCrashHandler("nycdesk_host", crash_dir.c_str());
  }
  // 显示拓扑自证（NYCD-243）：只有间接/虚拟显示器（ToDesk、云桌面）的机器上，Flutter 的
  // 窗口表面经 DWM 不呈现，桌面壳整块空白，而同机其它程序正常 —— 看起来就是我们 App 的 bug。
  // 启动时就写进宿主日志：排障不必再问用户「你是不是在用远程桌面」。
  // 每次启动都打（含 --print-identity 这类诊断）：结论是环境事实，不是错误。
  {
    const nycdesk::platform::DisplayTopologyProbe display = nycdesk::platform::ProbeDisplayTopology();
    if (display.measured) {
      std::fprintf(stderr, "host_display %s\n",
                   nycdesk::FormatDisplayTopologySummary(display.topology, display.outputs).c_str());
    } else {
      // 没测出来就说没测出来：打 state=ok 会被读成「有直连输出」，把排障带偏。
      std::fprintf(stderr, "host_display unavailable\n");
    }
  }
#endif
  nycdesk::session::HostConfig config;
  char signaling_host[64] = {0};
  std::uint16_t signaling_port = 0;
  // UDP 打洞用的 STUN 服务器（NYCD-158）。缺省跟信令服务同一个 IP 的 3478 ——
  // 服务端的主端口与 port+1（3478/3479）就是 RFC 5780 的"两个目标"，映射行为靠它们区分。
  char stun_host[64] = {0};
  std::uint16_t stun_port = 0;
  std::string tls_pin;
  std::string identity_dir;
  // 实例锁记录的落盘目录：默认与身份同族；显式给值只出现在验收脚本里（隔离真实用户目录）。
  std::string instance_dir;
  // 中继不再是"模式"（2026-12-04，NYCD-145）：只要挂了信令，宿主就**同时**监听本地端口
  // 并接受推送来的中继票。通道选择从参数空间里删掉之后，就没有"换网络要换启动参数"这件事。
  // 因此 --via-relay 收下但不改变任何行为（旧脚本不会因为这一位而失效），
  // --relay-reauth / --relay-sessions / --relay-wait-ms 一并删除：它们的语义已经被
  // --serve 的会话获取循环整体取代，留成"不起作用但能传"的开关会把运维骗进错误的预期。
  bool legacy_via_relay = false;
  bool print_identity = false;
  // 只传画面、不注入：被控端设置页的「允许远程输入」关闭时由桌面壳传进来。
  // 做成显式参数而不是环境变量：宿主是一份可独立运行的 CLI，参数就是它的契约。
  bool no_input = false;
  // 注入授权：**默认拒绝**（两个平台一致，理由见下方 input_authorized 处的注释）：
  // 必须显式 --allow-input，否则会静默变成「只传画面」。
  bool allow_input = false;
  // 文件通道：默认关闭（与 --allow-input 同一哲学）。--send-file 也要求它，因为
  // "文件通道"是一条通道，不该出现"能发不能收"的半开状态。
  bool allow_file_transfer = false;
  // 剪贴板（schema_rev 34）：默认开启，与摄像头/麦克风/输入同一口径（用户 2026-12-27）。
  // 不设启用闸门：三端各模式一致，界面不设开关；协议侧只保留观测日志。
  // 一次性拉取对端剪贴板（NYCD-332）：与 --send-file 同一条 CLI 口径，做完收工。
  bool pull_clipboard_flag = false;
  std::string file_recv_dir_flag;
  std::string file_browse_root_flag;
  std::uint16_t file_port_flag = nycdesk::session::kDefaultFilePort;
  bool file_channel_flag = true;
  std::string send_file_flag;
  // 摄像头：--allow-camera 是唯一放行入口（与 --allow-input 同一条纪律）。
  bool allow_camera = false;
  bool camera_synthetic = false;
  // 麦克风：--allow-audio 是唯一放行入口（与 --allow-input / --allow-camera 同一条纪律）。
  // 它与 --allow-camera **互不牵连**：只开麦克风、只开摄像头、两个都开都是合法配置。
  bool allow_audio = false;
  // 测试与取证用，**不是产品开关**（用户 2026-12-10 定：桌面壳默认授权摄像头/麦克风/键鼠，
  // 界面上没有关闭入口）。它只让测试能证明「未授权时确实不采集、不注入」：给了 --allow-*
  // 也照样压回拒绝，日志里的 reason 会写成 deny-media 而不是 no-allow-*，取证时一眼能分开
  // 「调用方没给」与「这一轮故意关掉」。产品路径永远不传它。
  bool deny_media = false;
  bool audio_synthetic = false;
  double audio_gain_db = 0.0;
  // 光标通道的合成源（只服务自动化验收，三条边界见
  // native/common/include/nycdesk/session/synthetic_cursor.hpp）。
  bool cursor_synthetic = false;
  // 长驻：一条会话结束后继续监听。systemd 的 Restart=always 兜的是**进程崩溃**，
  // 这个循环兜的是「会话正常结束」—— 两者不是一回事，缺一个就会表现为「连一次就再也连不上」。
  bool serve_forever = false;
  std::uint32_t serve_backoff_max_ms = 5000;
  // 测试档位（--profile test）：测试台与生产共用身份是"红字让用户杀进程"那次事故的根因
  // （NYCD-75 的摄像头长验证在后台留了一个宿主，占了设备身份）。
  bool test_profile = false;
  // 生命周期归属（--parent-pid）：桌面壳把自己写进命令行。0 = 手工起的，行为与以前一致。
  int parent_pid = 0;
  bool reset_identity = false;
  // 自设配对码（schema_rev 17）：空 = 沿用服务器随机码（老行为）。
  // 两个来源：CLI 显式给的（--pair-code）优先，其次是本机保存的那一份。
  std::string preset_pair_code;
  std::string settings_file;
  bool pair_code_from_cli = false;
  bool reset_pair_code = false;
  // 自定义隐私画面（schema_rev 38）：CLI 覆盖设置文件（仅本次运行）。
  std::string privacy_text_cli;
  std::string privacy_image_cli;
  bool privacy_text_from_cli = false;
  bool privacy_image_from_cli = false;
  nycdesk::transport::TlsServerIdentityOptions session_identity_options;
  // 会话身份（NYCD-171）的落盘基础路径。空 = 用平台默认目录；显式给值只出现在验收脚本里
  // （隔离真实用户目录）。身份与端口/信令解耦：换端口、换信令地址都不该换这张证书。
  std::string session_identity_path;
  bool reset_tls_identity = false;
  bool insecure_plaintext = false;
  char advertise_addr[64] = {0};
  std::string require_code_file;
  bool require_code_from_cli = false;
  for (int index = 1; index < argc; ++index) {
    const char* flag = argv[index];
    const auto is = [flag](const char* name) { return std::strcmp(flag, name) == 0; };
    const bool has_value = index + 1 < argc;
    if (is("--help")) {
      PrintUsage();
      return 0;
    }
    if (is("--listen") && has_value) {
      if (!ParseListen(argv[++index], &config)) {
        std::fprintf(stderr, "--listen 需要 <addr:port>，收到: %s\n", argv[index]);
        return 2;
      }
      continue;
    }
    if (is("--print-port")) {
      config.print_port = true;
      continue;
    }
    if (is("--echo-input")) {
      config.echo = true;
      config.echo_input = true;
      continue;
    }
    if (is("--echo-only")) {
      config.echo_only = true;
      continue;
    }
    if (is("--max-messages") && has_value) {
      config.max_messages = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--require-code") && has_value) {
      // 规范化在解析这一层做一次：后面的会话层、日志、与主控端比较都只看这一个值。
      // 空输入与"给了但不是码"必须报不同的错 —— 前者是漏参数，后者是打错了。
      const char* raw = argv[++index];
      if (raw[0] == '\0') {
        std::fprintf(stderr, "--require-code 不能为空\n");
        return 2;
      }
      config.require_code = nycdesk::NormalizePairCode(raw);
      if (config.require_code.empty()) {
        // 不回显收到的值：用户可能把别的凭证粘到了这个参数上。
        // 具体原因（太短 / 太长 / 哪个字符）比一句"不合法"有用：码是用户自己起的。
        const nycdesk::PairCodeCheck check = nycdesk::ParsePairCode(raw);
        std::fprintf(stderr, "--require-code 不能用：%s\n",
                     check.ok() ? "不是合法的配对码" : check.error.c_str());
        return 2;
      }
      require_code_from_cli = true;
      continue;
    }
    if (is("--require-code-file") && has_value) {
      require_code_file = argv[++index];
      if (require_code_file.empty()) {
        std::fprintf(stderr, "--require-code-file 需要非空路径\n");
        return 2;
      }
      continue;
    }
    if (is("--allow-unauthenticated")) {
      config.allow_unauthenticated = true;
      continue;
    }
    if (is("--log-code-digest")) {
      // 默认关：sha8 可被 10^6 穷举还原成码（R-13）。只在排障时显式打开。
      config.log_code_digest = true;
      continue;
    }
    if (is("--video")) {
      config.video = true;
      continue;
    }
    if (is("--encoder") && has_value) {
      const char* text = argv[++index];
      if (std::strcmp(text, "mf_software") == 0) {
        config.encoder_choice = nycdesk::session::HostConfig::EncoderChoice::MfSoftware;
      } else if (std::strcmp(text, "mf_hardware") == 0) {
        config.encoder_choice = nycdesk::session::HostConfig::EncoderChoice::MfHardware;
      } else if (std::strcmp(text, "auto") == 0) {
        config.encoder_choice = nycdesk::session::HostConfig::EncoderChoice::Auto;
      } else {
        // 拼错就报错退出，不静默退回默认：静默退回会让"我选了硬件"的实验其实是软件跑的，
        // 而两边的数字差得不多时，这个错误可以骗过一整个评审。
        std::fprintf(stderr, "--encoder 只接受 mf_software|mf_hardware|auto，收到: %s\n", text);
        return 2;
      }
      continue;
    }
    if (is("--print-caps")) {
      config.print_caps = true;
      continue;
    }
    if (is("--drop-video-frames") && has_value) {
      // 不用 std::sscanf：MSVC 在 /W4 /WX 下把它当成 C4996 错误，而 _CRT_SECURE_NO_WARNINGS
      // 是全局开关——为一行参数解析把整个目标的弃用检查关掉不值得。
      const char* text = argv[++index];
      char* end = nullptr;
      const unsigned long from = std::strtoul(text, &end, 10);
      const bool has_separator = end != nullptr && *end == ':';
      const char* count_text = has_separator ? end + 1 : "";
      char* count_end = nullptr;
      const unsigned long count = std::strtoul(count_text, &count_end, 10);
      if (!has_separator || count_end == count_text || *count_end != '\0' || count == 0) {
        std::fprintf(stderr, "--drop-video-frames 需要 <start>:<count>（count>0），收到: %s\n", text);
        return 2;
      }
      config.drop_video_from = static_cast<std::uint32_t>(from);
      config.drop_video_count = static_cast<std::uint32_t>(count);
      continue;
    }
    if (is("--drop-video-rate") && has_value) {
      // 语法 <pct> 或 <pct>:<seed>；pct 取 1..99 —— 0 等于关闭、100 等于"一帧都不发"，
      // 两者都该用别的开关表达，静默接受只会让"注入没生效"变得更难看出来。
      const char* text = argv[++index];
      char* end = nullptr;
      const unsigned long percent = std::strtoul(text, &end, 10);
      const bool has_seed = end != nullptr && *end == ':';
      char* seed_end = nullptr;
      const unsigned long seed = has_seed ? std::strtoul(end + 1, &seed_end, 10) : 0ul;
      const bool seed_ok = !has_seed || (seed_end != end + 1 && *seed_end == '\0');
      if (end == text || percent == 0ul || percent >= 100ul || !seed_ok) {
        std::fprintf(stderr, "--drop-video-rate 需要 <1..99>[:<seed>]，收到: %s\n", text);
        return 2;
      }
      config.drop_video_rate_percent = static_cast<std::uint32_t>(percent);
      config.drop_video_rate_seed = static_cast<std::uint32_t>(seed);
      continue;
    }
    if (is("--drop-video-burst") && has_value) {
      const char* text = argv[++index];
      char* end = nullptr;
      const unsigned long period = std::strtoul(text, &end, 10);
      const bool has_separator = end != nullptr && *end == ':';
      const char* length_text = has_separator ? end + 1 : "";
      char* length_end = nullptr;
      const unsigned long length = std::strtoul(length_text, &length_end, 10);
      if (!has_separator || length_end == length_text || *length_end != '\0' || period < 2ul ||
          length == 0ul || length >= period) {
        std::fprintf(stderr,
                     "--drop-video-burst 需要 <period>:<len>（period>=2、1<=len<period），收到: %s\n",
                     text);
        return 2;
      }
      config.drop_video_burst_period = static_cast<std::uint32_t>(period);
      config.drop_video_burst_length = static_cast<std::uint32_t>(length);
      continue;
    }
    if (is("--fps") && has_value) {
      config.video_fps = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--bitrate") && has_value) {
      config.video_bitrate_kbps = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--max-width") && has_value) {
      // 降规格：把宽度缩到这么大，高度等比。带宽是外部事实（2026-11-30 用户家里 WiFi
      // 约 24 KB/s），1080p 关键帧 169 KB 在这种链路上永远拼不起来——能改的只有像素数。
      char* end = nullptr;
      const char* text = argv[++index];
      const unsigned long pixels = std::strtoul(text, &end, 10);
      if (end == text || *end != '\0' || pixels == 0 || pixels > 7680) {
        std::fprintf(stderr, "--max-width 需要 1..7680 的整数（像素），收到: %s\n", text);
        return 2;
      }
      if (config.scale.factor > 0.0) {
        std::fprintf(stderr, "--max-width 与 --scale 只能给一个（两者同时给时缩到哪一档没有正确答案）\n");
        return 2;
      }
      config.scale.max_width = static_cast<std::uint32_t>(pixels);
      continue;
    }
    if (is("--scale") && has_value) {
      // 倍率上下限与 ComputeScaledSize 的夹取一致：0.25 以下用 --max-width 表达，
      // 1.0 等于不缩（允许，脚本里做开关比删参数方便，但会如实打印"未缩"）。
      char* end = nullptr;
      const char* text = argv[++index];
      const double factor = std::strtod(text, &end);
      if (end == text || *end != '\0' || factor < nycdesk::media::kMinScaleFactor ||
          factor > nycdesk::media::kMaxScaleFactor) {
        std::fprintf(stderr, "--scale 需要 0.25..1.0 之间的数，收到: %s\n", text);
        return 2;
      }
      if (config.scale.max_width > 0) {
        std::fprintf(stderr, "--scale 与 --max-width 只能给一个\n");
        return 2;
      }
      config.scale.factor = factor;
      continue;
    }
    if (is("--frames") && has_value) {
      config.video_frames = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--duration-ms") && has_value) {
      config.video_duration_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--no-static-skip")) {
      // 对照测量开关：同一段内容在「改前/改后」两种行为下各跑一次，
      // 数字才有可比性（谁也别拿两棵树上的旧数字来比）。
      config.static_skip = false;
      continue;
    }
    if (is("--static-cell-threshold") && has_value) {
      const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
      config.change.cell_threshold = static_cast<std::uint8_t>(value > 255 ? 255 : value);
      continue;
    }
    if (is("--text-protect") && has_value) {
      const std::string value(argv[++index]);
      if (value == "auto") {
        // 显式写 auto 与不写等价：按目标码率双阈值滞回自动开关。
        config.text_protect_auto = true;
        config.region_filter.text_sharpen = 0;
        continue;
      }
      const unsigned long strength = std::strtoul(value.c_str(), nullptr, 10);
      if (strength > 2 || value.empty()) {
        std::fprintf(stderr, "--text-protect 只接受 auto|0|1|2，收到: %s\n", value.c_str());
        return 2;
      }
      // 给了固定强度就关掉自动切换：脚本/基准要能复现同一条像素路径。
      config.text_protect_auto = false;
      config.region_filter.text_sharpen = static_cast<std::uint8_t>(strength);
      continue;
    }
    if (is("--text-protect-enter-kbps") && has_value) {
      config.text_protect_enter_kbps =
          static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--text-protect-exit-kbps") && has_value) {
      config.text_protect_exit_kbps =
          static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--region-smooth") && has_value) {
      const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
      if (value > 2) {
        std::fprintf(stderr, "--region-smooth 只接受 0|1|2，收到: %s\n", argv[index]);
        return 2;
      }
      config.region_filter.background_smooth = static_cast<std::uint8_t>(value);
      continue;
    }
    if (is("--stimulus-bmp") && has_value) {
      config.stimulus_bmp = argv[++index];
      continue;
    }
    if (is("--stimulus-seq") && has_value) {
      // 帧序列激励（复现「窗口在动」的一条可控、可重复的内容）：
      // 目录里按文件名排序的 *.bmp 轮流播放，索引由**会话时间**决定（见 HostConfig 的说明）。
      const std::string directory = argv[++index];
      std::error_code error;
      std::vector<std::string> paths;
      for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_regular_file() && entry.path().extension() == ".bmp") {
          paths.push_back(entry.path().string());
        }
      }
      std::sort(paths.begin(), paths.end());
      if (paths.empty()) {
        std::fprintf(stderr, "--stimulus-seq 目录里没有 .bmp：%s\n", directory.c_str());
        return 2;
      }
      for (const std::string& path : paths) {
        std::vector<std::uint8_t> pixels;
        int width = 0;
        int height = 0;
        const nycdesk::Status loaded = nycdesk::media::ReadBmpBgra32(path, &pixels, &width, &height);
        if (!IsOk(loaded)) {
          std::fprintf(stderr, "读取激励帧 %s 失败（%s）\n", path.c_str(),
                       nycdesk::StatusName(loaded));
          return 2;
        }
        if (!config.stimulus_frames.empty() &&
            (width != config.stimulus_frame_width || height != config.stimulus_frame_height)) {
          std::fprintf(stderr, "激励帧尺寸不一致：%s 是 %dx%d，前面的是 %dx%d\n",
                       path.c_str(), width, height, config.stimulus_frame_width,
                       config.stimulus_frame_height);
          return 2;
        }
        config.stimulus_frame_width = width;
        config.stimulus_frame_height = height;
        config.stimulus_frames.push_back(std::move(pixels));
      }
      std::printf("stimulus_seq frames=%zu size=%dx%d\n", config.stimulus_frames.size(),
                  config.stimulus_frame_width, config.stimulus_frame_height);
      std::fflush(stdout);
      continue;
    }
    if (is("--stimulus-frame-ms") && has_value) {
      config.stimulus_frame_interval_ms =
          static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--display") && has_value) {
      config.display_id = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--capture") && has_value) {
      if (!ParseCapture(argv[++index], &config.capture_preferred)) {
#if defined(_WIN32)
        std::fprintf(stderr, "--capture 只接受 wgc|dxgi|gdi，收到: %s\n", argv[index]);
#else
        std::fprintf(stderr, "--capture 只接受 x11|gdi，收到: %s\n", argv[index]);
#endif
        return 2;
      }
      config.capture_forced = true;
      continue;
    }
    if (is("--via-signaling") && has_value) {
      if (!ParseEndpoint(argv[++index], signaling_host, sizeof(signaling_host), &signaling_port)) {
        std::fprintf(stderr, "--via-signaling 需要 <addr:port>，收到: %s\n", argv[index]);
        return 2;
      }
      continue;
    }
    if (is("--tls-pin") && has_value) {
      tls_pin = argv[++index];
      continue;
    }
    if (is("--stun") && has_value) {
      if (!ParseEndpoint(argv[++index], stun_host, sizeof(stun_host), &stun_port)) {
        std::fprintf(stderr, "--stun 需要 <addr:port>，收到: %s\n", argv[index]);
        return 2;
      }
      continue;
    }
    if (is("--via-relay")) {
      // 收下但不改变行为：中继与直连现在是同一个进程的两条路（见上面的注释）。
      // 打一行是必须的——不说话地忽略会让运维以为"没给这一位，所以没开中继"。
      legacy_via_relay = true;
      continue;
    }
    if (is("--relay-reauth") || is("--relay-sessions") || is("--relay-wait-ms")) {
      std::fprintf(stderr,
                   "host: %s 已删除（2026-12-04）：中继现在与直连**同时**武装，"
                   "会话获取由 --serve 统一承担，不再有\"只等中继\"的循环与次数上限。\n"
                   "host: 长驻请用 --serve；去掉这一位重跑即可。\n",
                   flag);
      return 2;
    }
    if (is("--identity-dir") && has_value) {
      identity_dir = argv[++index];
      // 空值必须报错：LoadOrCreateDeviceIdentity("") 的语义是"用默认目录"，
      // 若把空串当默认放过去，一个拼错的脚本会悄悄换到另一把身份上（实测撞到过：
      // cygpath 对不可解析的路径返回空串，于是 host 用了 %LOCALAPPDATA% 的默认身份）。
      if (identity_dir.empty()) {
        std::fprintf(stderr, "--identity-dir 需要非空目录\n");
        return 2;
      }
      continue;
    }
    if (is("--instance-dir") && has_value) {
      instance_dir = argv[++index];
      if (instance_dir.empty()) {
        std::fprintf(stderr, "--instance-dir 需要非空目录\n");
        return 2;
      }
      continue;
    }
    if (is("--print-identity")) {
      print_identity = true;
      continue;
    }
    if (is("--no-input")) {
      no_input = true;
      continue;
    }
    if (is("--allow-input")) {
      allow_input = true;
      continue;
    }
    if (is("--allow-file-transfer")) {
      allow_file_transfer = true;
      continue;
    }
    if (is("--pull-clipboard")) {
      pull_clipboard_flag = true;
      continue;
    }
    if (is("--file-recv-dir") && has_value) {
      file_recv_dir_flag = argv[++index];
      continue;
    }
    if (is("--file-port") && has_value) {
      // 独立文件通道的端口（schema_rev 33）。0 = 由内核分配（诊断/多实例用）。
      const long parsed = std::strtol(argv[++index], nullptr, 10);
      if (parsed < 0 || parsed > 65535) {
        std::fprintf(stderr, "host: --file-port 取值非法（%s）\n", argv[index]);
        return 2;
      }
      file_port_flag = static_cast<std::uint16_t>(parsed);
      continue;
    }
    if (is("--no-file-channel")) {
      // 显式关掉独立文件通道：退回会话内文件族（与 rev 21 逐字节相同的行为）。
      // 存在的理由是排障 —— "是不是那条新连接的问题"必须能用一个开关回答。
      file_channel_flag = false;
      continue;
    }
    if (is("--browse-root") && has_value) {
      file_browse_root_flag = argv[++index];
      continue;
    }
    if (is("--send-file") && has_value) {
      send_file_flag = argv[++index];
      continue;
    }
    if (is("--allow-camera")) {
      allow_camera = true;
      continue;
    }
    if (is("--camera-synthetic")) {
      camera_synthetic = true;
      continue;
    }
    if (is("--allow-audio")) {
      allow_audio = true;
      continue;
    }
    if (is("--deny-media")) {
      deny_media = true;
      continue;
    }
    if (is("--audio-synthetic")) {
      audio_synthetic = true;
      continue;
    }
    if (is("--audio-gain-db") && has_value) {
      // 只收有限范围内的数：+40 dB 的请求在实现里会一路限幅到 0 dB 附近，用户会以为
      // "参数没生效"。范围外的值当场报错，比在日志里出现一个永远达不到的请求值好。
      char* end = nullptr;
      const double parsed = std::strtod(argv[++index], &end);
      if (end == nullptr || *end != '\0' || parsed < -24.0 || parsed > 24.0) {
        std::fprintf(stderr, "host: --audio-gain-db 需要 -24..24 之间的数（收到 \"%s\"）\n",
                     argv[index]);
        return 2;
      }
      audio_gain_db = parsed;
      continue;
    }
    if (is("--cursor-synthetic")) {
      cursor_synthetic = true;
      continue;
    }
    if (is("--serve")) {
      serve_forever = true;
      continue;
    }
    if (is("--parent-pid")) {
      // 只收正整数：0/负数/非数字都是"脚本拼错了"，静默当成"没有绑定"会让孤儿问题
      // 在下一个现场重新出现，而日志里看不出这次少了绑定。
      //
      // 三件事必须一起做对，否则事后都看不出来（2026-12-02 实测 `--parent-pid 7030abc`
      // 被 `strtol` 静默吃成 7030，宿主转去观察一个**陌生**进程）：
      //   1) 值必须整个是数字。带尾巴时绑到别的 pid 比"没绑定"更坏 —— 宿主会在一个
      //      无关进程退出时收工，而日志里 `state=armed parent_pid=7030` 看起来一切正常；
      //   2) 没有值时给出**针对这一位**的报错。旧的兜底（本函数末尾的「未知选项」）也会
      //      exit 2，但报的是"这个选项不认识"，而真相是"值没给"；
      //   3) 0/负数照旧拒绝。
      if (!has_value) {
        std::fprintf(stderr, "--parent-pid 需要一个正整数进程号，但后面没有值\n");
        return 2;
      }
      const char* text = argv[++index];
      bool digits_only = text[0] != '\0';
      for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
          digits_only = false;
          break;
        }
      }
      const long value = digits_only ? std::strtol(text, nullptr, 10) : 0;
      if (!digits_only || value <= 0 || value > 2147483647L) {
        std::fprintf(stderr, "--parent-pid 需要正整数进程号，收到: %s\n", text);
        return 2;
      }
      parent_pid = static_cast<int>(value);
      continue;
    }
    if (is("--profile") && has_value) {
      const char* value = argv[++index];
      if (std::strcmp(value, "test") == 0) {
        test_profile = true;
      } else if (std::strcmp(value, "prod") == 0 || std::strcmp(value, "production") == 0) {
        test_profile = false;
      } else {
        std::fprintf(stderr, "--profile 只认 prod / test，收到: %s\n", value);
        return 2;
      }
      continue;
    }
    if (is("--serve-backoff-max") && has_value) {
      serve_backoff_max_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--peer-silent-ms") && has_value) {
      config.peer_silent_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--host-stall-ms") && has_value) {
      // 两个阈值都落在 HostConfig：RunHost 是唯一用它们的地方，壳再存一份就是第二份事实源。
      config.host_stall_exit_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--reset-identity")) {
      reset_identity = true;
      continue;
    }
    if (is("--pair-code") && has_value) {
      // 格式在这里就拒：服务端也会拒（协议是公开的，本地校验不算数），但宿主先拒能给出
      // 一条"改 --pair-code"的提示，而不是连上服务器拿一句 PAIR_CODE_INVALID。
      // 落盘与打印都用规范化后的值：否则日志里是 ABCD-1234、设置文件里是 ABCD1234，
      // 同一个码两种写法，排查时对不上账。
      // 不回显收到的值：用户可能把别的凭证粘到了这个参数上。
      preset_pair_code = nycdesk::NormalizePairCode(argv[++index]);
      if (preset_pair_code.empty()) {
        const nycdesk::PairCodeCheck check = nycdesk::ParsePairCode(argv[index]);
        std::fprintf(stderr, "--pair-code 不能用：%s\n",
                     check.ok() ? "不是合法的配对码" : check.error.c_str());
        return 2;
      }
      pair_code_from_cli = true;
      continue;
    }
    if (is("--settings-file") && has_value) {
      settings_file = argv[++index];
      if (settings_file.empty()) {
        std::fprintf(stderr, "--settings-file 需要非空路径\n");
        return 2;
      }
      continue;
    }
    if (is("--privacy-text") && has_value) {
      privacy_text_cli = argv[++index];
      privacy_text_from_cli = true;
      continue;
    }
    if (is("--privacy-image") && has_value) {
      privacy_image_cli = argv[++index];
      if (privacy_image_cli.empty()) {
        std::fprintf(stderr, "--privacy-image 需要非空路径\n");
        return 2;
      }
      privacy_image_from_cli = true;
      continue;
    }
    if (is("--reset-pair-code")) {
      reset_pair_code = true;
      continue;
    }
    if (is("--tls-cert-pfx") && has_value) {
      session_identity_options.pfx_path = argv[++index];
      continue;
    }
    if (is("--tls-identity") && has_value) {
      session_identity_path = argv[++index];
      if (session_identity_path.empty()) {
        std::fprintf(stderr, "--tls-identity 需要非空路径（不带扩展名；.pfx 由宿主加）\n");
        return 2;
      }
      continue;
    }
    if (is("--reset-tls-identity")) {
      reset_tls_identity = true;
      continue;
    }
    if (is("--tls-cert-password") && has_value) {
      session_identity_options.pfx_password = argv[++index];
      continue;
    }
    if (is("--tls-client-pin") && has_value) {
      const char* client_pin = argv[++index];
      if (!nycdesk::IsSha256PinHex(client_pin)) {
        // 空串（脚本变量没展开）曾让 require_client_pin 判 false，双向认证被静默关掉
        // （NYCD-351 N-04）；非法 hex 则是启动正常、每条连接都失败。两种都在这里拒。
        std::fprintf(stderr,
                     "--tls-client-pin 必须是 64 位十六进制的 SPKI pin（空串/非法值会让双向认证失效）；"
                     "收到 %zu 字符\n",
                     std::strlen(client_pin));
        return 2;
      }
      session_identity_options.require_client_pin_sha256_hex = nycdesk::LowercaseAscii(client_pin);
      continue;
    }
    if (is("--insecure-plaintext")) {
      insecure_plaintext = true;
      continue;
    }
    if (is("--advertise") && has_value) {
      std::snprintf(advertise_addr, sizeof(advertise_addr), "%s", argv[++index]);
      continue;
    }
    std::fprintf(stderr, "未知选项: %s（--help 看用法）\n", flag);
    return 2;
  }

  if (require_code_from_cli && !require_code_file.empty()) {
    // 两个来源同时给：不猜哪个优先（猜错就是主控端拿着另一个码永远连不上）。
    std::fprintf(stderr, "host: --require-code 与 --require-code-file 只能给一个\n");
    return 2;
  }
  if (!require_code_file.empty()) {
    std::ifstream input(require_code_file, std::ios::binary);
    if (!input) {
      std::fprintf(stderr, "host: --require-code-file 打不开：%s\n", require_code_file.c_str());
      return 2;
    }
    // 多读一个字节用来让 ParsePairCodeFileContent 报「过大」，不把整个文件读进内存。
    char buffer[4097] = {};
    input.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
    if (input.bad()) {
      std::fprintf(stderr, "host: --require-code-file 读取失败：%s\n", require_code_file.c_str());
      return 2;
    }
    const std::string content(buffer, static_cast<std::size_t>(input.gcount()));
    const nycdesk::PairCodeCheck check = nycdesk::ParsePairCodeFileContent(content);
    if (!check.ok()) {
      // 不回显文件内容：里面就是凭证本身。
      std::fprintf(stderr, "--require-code-file 不能用（%s）：%s\n", require_code_file.c_str(),
                   check.error.c_str());
      return 2;
    }
    config.require_code = check.normalized;
  }

  // ---- 认证闸门（2026-12-01，NYCD-82）----
  //
  // 与 RunHost 里那道判据同一个函数，放在这里只是为了**早于任何副作用**：读设置文件、
  // 建会话 TLS 身份、连信令注册都会让这台机器先"露面"，然后才被拒绝。
  // 诊断类入口（--print-caps / --print-identity / --reset-*）不建立会话，因此不受约束。
  const bool session_entry = !config.print_caps && !print_identity && !reset_identity &&
                             !reset_pair_code && !reset_tls_identity;
  if (session_entry && !nycdesk::session::HostAuthConfigured(config)) {
    nycdesk::session::ReportHostAuthRefusal();
    return 3;  // 3 = 被安全策略拒（不是网络故障，也不是参数拼错）
  }

  // ---- 分辨率 × 码率的硬地板（2026-12-01）----
  // 设置层已经不允许「不缩放 + 300 kbps」这种必然糊的组合（desktop_settings.dart 的
  // fixQualityFloor 与这里共用同一张表），但宿主还会被脚本、旧配置文件、手改参数的运维
  // 直接启动。所以启动时兜一次：把码率抬到该分辨率档位的地板上，留下 reason=below_floor。
  // 位置不能往后挪：自适应上限、编码器目标、stats 上报（客户端信息面板读的就是它）
  // 全部读 config.video_bitrate_kbps，晚一步客户端看到的还是 300。
  const nycdesk::media::BitrateFloorDecision bitrate_floor =
      nycdesk::media::EnforceBitrateFloor(config.scale.max_width, config.video_bitrate_kbps);
  if (bitrate_floor.corrected) {
    std::printf("%s\n",
                nycdesk::media::FormatParamTrace(nycdesk::media::ParamTrace{
                    "bitrate_kbps", static_cast<std::int64_t>(bitrate_floor.requested_kbps),
                    static_cast<std::int64_t>(bitrate_floor.effective_kbps), -1,
                    "below_floor"})
                    .c_str());
    std::fflush(stdout);
    config.video_bitrate_kbps = bitrate_floor.effective_kbps;
  }

  // 档位（--profile test）：测试台与生产必须用**两套身份**。
  // NYCD-75 现场的根因不是"另一个宿主"，而是"另一个宿主用的是同一份设备身份"——
  // 摄像头长验证的进程被重启打断后留在后台，任何一次正常授权都会撞上它。
  const nycdesk::platform::HostProfile host_profile =
      test_profile ? nycdesk::platform::HostProfile::kTest
                   : nycdesk::platform::HostProfile::kProduction;
  const std::string production_identity_dir = nycdesk::platform::DefaultIdentityDirectory();
  std::string instance_scope;
  if (test_profile) {
    // 测试台不得指向生产身份目录：那等于换了个参数继续共用身份，隔离就是假的。
    if (!identity_dir.empty() && SameIdentityDirectory(identity_dir, production_identity_dir)) {
      std::fprintf(stderr,
                   "host: --profile test 不能指向生产身份目录（%s）——测试台必须用独立身份\n",
                   production_identity_dir.c_str());
      return 2;
    }
    if (signaling_host[0] != '\0' && identity_dir.empty()) {
      std::fprintf(stderr,
                   "host: --profile test 走信令必须显式 --identity-dir（不得注册生产身份）\n");
      return 2;
    }
    // 作用域按端口派生：同端口上的两个测试台互斥（本来也抢端口），不同端口可以并行。
    // 不用 PID：按 PID 派生等于"永不冲突"，并行跑两个用例时谁也不知道对方占着同一端口。
    instance_scope = "test|" +
                     (config.port != 0 ? std::to_string(config.port) : std::string("port0"));
  } else {
    instance_scope = "prod|" + (identity_dir.empty() ? production_identity_dir : identity_dir);
  }

  // 文件通道（schema_rev 21）：默认关闭，--allow-file-transfer 是唯一的开关（连 --send-file
  // 也要它：一条通道不该出现"能发不能收"的半开状态）。
  config.allow_file_transfer = allow_file_transfer;
  // 剪贴板（schema_rev 34）：默认开启，不设启用闸门（用户 2026-12-27）。
  // 后端由平台工厂给（Linux 本版返回 NotSupported → 如实降级为 enabled_no_backend）。
  // 后端由本函数持有（跨会话复用）：建后端不碰用户剪贴板，读才碰。
  std::unique_ptr<nycdesk::session::ClipboardBackend> owned_clipboard;
  config.pull_clipboard = pull_clipboard_flag;
  {
    nycdesk::session::ClipboardBackend* raw_clipboard = nullptr;
    const nycdesk::Status created = nycdesk::session::CreateClipboardBackend(&raw_clipboard);
    if (nycdesk::IsOk(created) && raw_clipboard != nullptr) {
      owned_clipboard.reset(raw_clipboard);
      config.clipboard_backend = owned_clipboard.get();
    } else {
      // 后端起不来**不**让整场会话失败：剪贴板是次要功能，它起不来不该让画面不可用。
      std::printf("clipboard backend ok=0 reason=%s\n", nycdesk::StatusName(created));
      std::fflush(stdout);
    }
  }
  // 授权观测：剪贴板默认开启，日志照打（观测不是界面）。
  std::printf("clipboard_authorization=granted\n");
  std::fflush(stdout);
  config.send_file = send_file_flag;
  config.file_recv_dir = file_recv_dir_flag;
  // 独立文件通道（schema_rev 33）：端口与开关。任务表只活在当前连接，跨会话自动续传
  // 未实现（NYCD-349 S-11）；同名文件重发时靠接收端 .part 实际长度续传。
  config.file_port = file_port_flag;
  config.file_channel = file_channel_flag;
  // 浏览根（schema_rev 30）：缺省 = 用户主目录。空串（拿不到主目录）如实禁用浏览，
  // 不退回任何"看起来能用"的目录。
  config.file_browse_root = file_browse_root_flag;
  if (config.allow_file_transfer && config.file_browse_root.empty()) {
    config.file_browse_root = nycdesk::platform::DefaultHomeDirectory();
    if (config.file_browse_root.empty()) {
      std::fprintf(stderr,
                   "host: 拿不到用户主目录，远端浏览将一律拒绝（用 --browse-root 指定）\n");
    }
  }
  if (config.allow_file_transfer && config.file_recv_dir.empty()) {
    const std::string downloads = nycdesk::platform::DefaultDownloadsDirectory();
    if (!downloads.empty()) {
      std::filesystem::path path(downloads);
      path /= "NYCDesk";
      config.file_recv_dir = path.u8string();
    } else {
      std::fprintf(stderr,
                   "host: 拿不到用户下载目录，文件通道将拒绝接收（用 --file-recv-dir 指定）\n");
    }
  }
  if (!config.send_file.empty() && !config.allow_file_transfer) {
    std::fprintf(stderr, "host: --send-file 需要同时给 --allow-file-transfer（文件通道默认关闭）\n");
    return 2;
  }

  // 档位表与默认首选级别都按平台给真名：Windows 是 WGC→DXGI→WGC 窗口→GDI，
  // Linux 只有 x11_shm 一档。未显式 --capture 时首选 = 本平台的第一档，
  // 这样启动行不会把「本来就只有这一档」报成 degraded。
  config.capture_ladder.assign(
      kPlatformCaptureLadder,
      kPlatformCaptureLadder + sizeof(kPlatformCaptureLadder) / sizeof(kPlatformCaptureLadder[0]));
  if (!config.capture_forced) {
    config.capture_preferred = kPlatformCaptureLadder[0];
  }

  // 重置身份：删除容器后**立刻退出**，不顺手新建。新建留给下一次正常启动——
  // 这样"重置"这个动作的语义是单一的（删掉旧的），失败也不会留下半新半旧的状态。
  if (reset_identity) {
    std::string reset_error;
    if (!nycdesk::platform::DeleteDeviceIdentity(identity_dir, &reset_error)) {
      std::printf("identity=reset-failed reason=%s\n", reset_error.c_str());
      return 1;
    }
    std::printf("identity=reset\n");
    return 0;
  }

  // 重置会话身份（NYCD-171）：删完立刻退出，重建留给下一次正常启动 —— 与 --reset-identity
  // 同一口气。必须有一条显式入口：身份文件坏了/要轮换时，用户不该靠"手动删一堆文件"，
  // 更不该被"删了证书但密钥容器还在"这种半状态卡住。
  if (reset_tls_identity) {
    if (!session_identity_options.pfx_path.empty()) {
      std::fprintf(stderr,
                   "host: --reset-tls-identity 不能与 --tls-cert-pfx 同时用（部署身份的私钥不归本机管）\n");
      return 2;
    }
    const std::string base = ResolveSessionIdentityPath(session_identity_path, test_profile);
    if (base.empty()) {
      std::fprintf(stderr, "host: 拿不到本用户私有目录，无法定位会话身份\n");
      return 1;
    }
    std::string reset_error;
    const nycdesk::Status cleared = nycdesk::transport::DeleteStoredTlsIdentity(base, &reset_error);
    if (!nycdesk::IsOk(cleared)) {
      std::printf("session_identity=reset-failed\n");
      std::fprintf(stderr, "host: 重置会话身份失败：%s\n", reset_error.c_str());
      return 1;
    }
    std::printf("session_identity=reset\n");
    return 0;
  }

  // 设置文件的位置只解析一次：显式 --settings-file 优先，否则用平台默认目录
  // （与设备身份同目录，见 docs/pairing-codes.md）。空串 = 这台机器上没有私有目录，
  // 后面的读/写会各自报"无法持久化"，不会退化成写到当前目录。
  std::string settings_target = settings_file;
  if (settings_target.empty()) {
    // 文件名在这里拼而不是在平台层：平台层只回答"本用户的私有目录在哪"，
    // 具体文件叫什么属于这个薄壳的产品决定（boundary 规则 ③ 也不许平台层出现格式字样）。
    const std::string app_data = nycdesk::platform::DefaultAppDataDirectory();
    if (!app_data.empty()) {
      settings_target = app_data + "/host-settings.json";
    }
  }
  if (test_profile && settings_file.empty()) {
    // 测试档位不读也不写生产那份码：两个测试台共用生产码，等于把"码是唯一凭证"当摆设，
    // 而且测完一保存就把用户手里的码换掉了。
    const std::string app_data = nycdesk::platform::DefaultAppDataDirectory();
    if (!app_data.empty()) {
      settings_target = app_data + "/test/host-settings.json";
    }
  }

  // 清除自设配对码：与 --reset-identity 同一口气（删掉就退出，不顺手重建）。
  // 它是「回到随机码」的唯一合法入口 —— 用户忘了自己设过什么，或者码泄漏要作废。
  if (reset_pair_code) {
    const nycdesk::Status cleared = nycdesk::host::ClearHostSettings(settings_target);
    if (!nycdesk::IsOk(cleared)) {
      std::printf("pair_code=reset-failed reason=%s path=%s\n", nycdesk::StatusName(cleared),
                  settings_target.c_str());
      return 1;
    }
    std::printf("pair_code=reset\n");
    return 0;
  }

  // 设置文件读一次：自设配对码（信令模式）与自定义隐私画面（直连/信令都要）共用。
  // 读失败不退出：配对码退回 CLI/随机码，隐私画面退回默认纯黑，但必须大声告警。
  const nycdesk::host::HostSettingsResult loaded_settings =
      nycdesk::host::LoadHostSettings(settings_target);
  if (loaded_settings.status == nycdesk::host::HostSettingsLoad::kUnreadable) {
    std::fprintf(stderr,
                 "host: 设置文件不可用（%s），本次自设配对码与自定义隐私画面均回退默认。\n"
                 "host: 文件位置：%s（修好或用 --reset-pair-code 清掉后重启）\n",
                 loaded_settings.error.c_str(), settings_target.c_str());
    std::printf("pair_code_settings=unreadable\n");
    std::fflush(stdout);
  }
  // 自定义隐私画面（schema_rev 38）：设置文件为底，CLI 覆盖（仅本次运行）。
  nycdesk::session::PrivacyScreenContent privacy_content;
  if (loaded_settings.status == nycdesk::host::HostSettingsLoad::kLoaded) {
    privacy_content.text = loaded_settings.settings.privacy_text;
    privacy_content.image_path = loaded_settings.settings.privacy_image;
  }
  if (privacy_text_from_cli) {
    privacy_content.text = privacy_text_cli;
  }
  if (privacy_image_from_cli) {
    privacy_content.image_path = privacy_image_cli;
  }

  // 直连模式下 --pair-code 收下但不参与鉴权。
  //
  // 为什么不再 exit 2：桌面壳的参数是「用户设定的码始终带上」，两套启动路径只记一套参数。
  // 参数校验去拦一个无害但无用的组合，是拿用户的简单换实现的洁癖。
  // 但**必须打一行日志**：不说话的忽略会让用户以为码生效了，然后拿着它去主控端连不上。
  if (!preset_pair_code.empty() && signaling_host[0] == '\0') {
    std::printf("pair_code_ignored mode=direct\n");
    std::fflush(stdout);
  }

  // 诊断入口：只回答"这台机器的设备身份是什么"，不碰信令、不监听。
  // 为什么需要它：身份是否就位决定了 register 带的是真公钥还是占位串，而这条结论
  // 现在只有连上信令服务后才打得出来——排障与自动化断言都要先起一个服务器，太重。
  if (print_identity) {
    // 目录与容器名单独打两行，而不是塞进 identity=ready 那一行：
    // 那一行被 tools/test/e2e/device-identity-e2e.sh 按 key=value 解析，动它有回归风险；
    // 这两项是给人看的诊断信息，多两行没有任何脚本依赖。
    const std::string identity_target_dir =
        identity_dir.empty() ? nycdesk::platform::DefaultIdentityDirectory() : identity_dir;
    std::printf("identity_dir=%s\n", identity_target_dir.c_str());
    const std::string identity_container =
        nycdesk::platform::ContainerNameForDirectory(identity_target_dir);
    if (!identity_container.empty()) {
      std::printf("identity_meta container=%s\n", identity_container.c_str());
    }
    const nycdesk::platform::IdentityResult identity =
        nycdesk::platform::LoadOrCreateDeviceIdentity(identity_dir);
    if (identity.status == nycdesk::platform::IdentityStatus::kNotReady) {
      std::printf("identity=absent reason=%s\n", identity.error.c_str());
      return 1;
    }
    std::printf("identity=ready fingerprint=%s device_id=%s\n",
                nycdesk::platform::ShortFingerprint(identity.identity.fingerprint_sha256_hex).c_str(),
                nycdesk::platform::DeviceIdFromFingerprint("nycdesk-host",
                                                           identity.identity.fingerprint_sha256_hex)
                    .c_str());
    return 0;
  }


  // 单实例所有权（B）：同一身份只能有一个宿主。互斥由内核裁定，元数据交给桌面壳接管。
  //
  // 为什么在这里而不是更早：诊断入口（--print-identity / --print-caps）不该被锁挡住 ——
  // 它们是"问一句就走"，不是"开始被控"。其余任何路径（含 --via-relay、--serve）都算。
  //
  // 摘要里剔掉 `--parent-pid <pid>`：它是**生命周期**参数，不是配置。桌面壳每次启动
  // 自己那一头的 PID 都不同，留在摘要里会让"本版本、同配置"永远不成立，于是接管永远不可用
  // （桌面壳那一侧同一段剔除，见 controlled_host.dart 的 argumentsDigest）。
  std::vector<std::string> invocation_arguments;
  invocation_arguments.reserve(static_cast<std::size_t>(argc));
  bool skip_next_argument = false;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (skip_next_argument) {
      skip_next_argument = false;
      continue;
    }
    if (argument == "--parent-pid") {
      skip_next_argument = true;
      continue;
    }
    invocation_arguments.emplace_back(argument);
  }
  nycdesk::platform::HostInstanceGuard host_instance;
  if (!print_identity && !config.print_caps) {
    nycdesk::platform::HostInstanceRequest instance_request;
    instance_request.profile = host_profile;
    instance_request.scope = instance_scope;
    instance_request.metadata_directory =
        instance_dir.empty() ? nycdesk::platform::DefaultAppDataDirectory() : instance_dir;
    instance_request.exe_path = nycdesk::platform::SelfExecutablePath();
    instance_request.port = config.port;
    instance_request.parent_pid = parent_pid;
    instance_request.args_sha256 =
        nycdesk::platform::HostInstanceArgumentsDigest(invocation_arguments);
    const nycdesk::platform::HostInstanceResult instance =
        nycdesk::platform::AcquireHostInstance(instance_request);
    const int self_pid = instance.self_pid;
    switch (instance.kind) {
      case nycdesk::platform::HostInstanceResult::Kind::kAcquired:
        std::printf("host_instance pid=%d lock=acquired owner_pid=%d profile=%s\n", self_pid,
                    instance.owner.pid, nycdesk::platform::HostProfileName(host_profile));
        std::fflush(stdout);
        break;
      case nycdesk::platform::HostInstanceResult::Kind::kAdopted:
        // 无主锁：上一任已经死了，记录还躺在盘上。留一行可查的痕迹，
        // 否则"为什么这个进程没有锁文件/为什么接管了"只能靠猜。
        std::printf(
            "host_instance pid=%d lock=adopted owner_pid=%d profile=%s stale_owner=%d\n",
            self_pid, instance.owner.pid, nycdesk::platform::HostProfileName(host_profile),
            instance.stale_pid);
        if (!instance.reason.empty()) {
          std::printf("host_instance_note reason=%s\n", instance.reason.c_str());
        }
        std::fflush(stdout);
        break;
      case nycdesk::platform::HostInstanceResult::Kind::kRefused: {
        std::printf("host_instance pid=%d lock=refused owner_pid=%d profile=%s reason=%s\n",
                    static_cast<int>(instance.owner.pid), instance.owner.pid,
                    nycdesk::platform::HostProfileName(host_profile), instance.reason.c_str());
        std::fflush(stdout);
        if (instance.reason == "production_running") {
          std::fprintf(stderr,
                       "host: 本机已有生产宿主在运行（PID %d，端口 %u）。测试台不会顶掉它，"
                       "本次启动终止。\n",
                       instance.owner.pid, static_cast<unsigned>(instance.owner.port));
          return 4;
        }
        if (instance.reason == "another_test_instance") {
          std::fprintf(stderr,
                       "host: 同一端口上已有测试宿主在运行（PID %d）。换端口，或先停掉它。\n",
                       instance.owner.pid);
          return 3;
        }
        if (instance.owner.pid > 0) {
          std::fprintf(stderr,
                       "host: 本机已有另一个被控端在运行（PID %d，端口 %u）。本进程不再启动："
                       "桌面壳会自动接管它；命令行下请直接用已在运行的那个。\n",
                       instance.owner.pid, static_cast<unsigned>(instance.owner.port));
        } else {
          std::fprintf(stderr,
                       "host: 本机已有另一个被控端在运行（持有者身份不明，%s）。"
                       "桌面壳会提示一键重启；命令行下请先确认进程再启动。\n",
                       instance.reason.c_str());
        }
        return 3;
      }
      case nycdesk::platform::HostInstanceResult::Kind::kUnavailable:
        // 拿不到锁属于环境降级：照常启动（等价于改造前的行为），但必须留证据，
        // 否则"为什么这次没有锁"在日志里查不到。
        std::printf("host_instance pid=%d lock=error profile=%s reason=%s\n", self_pid,
                    nycdesk::platform::HostProfileName(host_profile), instance.reason.c_str());
        std::fflush(stdout);
        break;
    }
  }

  // 生命周期归属：桌面壳用 --parent-pid 把自己写进命令行，父进程一消失本进程就**收工**
  // （放锁、删实例记录、停采集），而不是被强杀。没有这一条，壳退出后留下的就是一个
  // 没有界面的孤儿：它占着生产锁，用户再打开桌面端只会看到"本机已有另一个被控端在运行"，
  // 而那个"另一个"没有任何入口能停（2026-12-02 现场）。
  //
  // 手工从命令行起的宿主不带这一位，行为与以前完全一致 —— 那是用户显式起的，
  // 不该被任何人收走。
  //
  // 接线本身在 platform/parent_lifetime.hpp 里只有一份：宿主壳与跨进程验收（ctest 的
  // host_parent_gone、tools/test/host-instance-accept.ps1）走同一个 Arm()，否则"验的"
  // 就只是一份照着实现抄的剧本（NYCD-18）。
  nycdesk::platform::ParentLifetime parent_lifetime;
  config.stop_requested = parent_lifetime.stop();
  if (parent_pid > 0) {
    (void)parent_lifetime.Arm(parent_pid);
  }

  // 走信令时把「监听地址」与「对外公布地址」分开决策。纯逻辑在 lan_address.hpp
  // （可单测），这里只负责喂入本机探测到的 IPv4；显式 --advertise 优先。
  nycdesk::host::CandidateAddressPlan address_plan;
  if (signaling_host[0] != '\0') {
    address_plan = nycdesk::host::PlanCandidateAddress(config.bind_addr, advertise_addr,
                                                       LocalIPv4Addresses());
    if (!address_plan.error.empty()) {
      std::fprintf(stderr, "host: %s\n", address_plan.error.c_str());
      return 2;
    }
    if (address_plan.needs_explicit_advertise) {
      std::fprintf(stderr,
                   "host: 未探测到本机 LAN IPv4；--listen 为通配地址时必须给 --advertise <本机可达 IP>\n");
      return 2;
    }
    if (address_plan.listen_addr.size() >= sizeof(config.bind_addr)) {
      std::fprintf(stderr, "host: 监听地址过长\n");
      return 2;
    }
    std::memcpy(config.bind_addr, address_plan.listen_addr.c_str(),
                address_plan.listen_addr.size() + 1);
    if (nycdesk::host::IsLoopbackAddress(address_plan.candidate_addr)) {
      std::fprintf(stderr,
                   "host: 候选地址为回环地址 %s：只有本机自测可连，远端主控会连回自身\n",
                   address_plan.candidate_addr.c_str());
    }
  }

  // 启动横幅要给人看的「本机地址」：用户拿它去主控端填 `配对码@地址:端口`。
  // 不参与候选决策（那条仍走 PlanCandidateAddress），这里只过滤回环/APIPA 并去重。
  config.lan_ipv4 = nycdesk::host::LanIPv4Candidates(LocalIPv4Addresses());

  // 会话通道的 TLS 身份（默认开）。
  //
  // 身份默认**落盘并在重启后复用**（NYCD-171）：主控端的 TOFU 判据是"指纹变了就必须拒绝"，
  // 而旧行为每次启动都新生成一张自签证书 —— 两者凑一起，宿主重启一次就再也连不上。
  // 部署身份仍由 --tls-cert-pfx 指定（运维签发，私钥不进仓库、也不由本进程生成）；
  // 拿不到本用户私有目录时退回一次性自签并**明确告警**（那种配置下 pin 每跑一次都变）。
  // `session_tls=` banner 由 RunHost 打印在 `port=` **之后**（几个冒烟脚本按"第一行是 port="
  // 解析端口，banner 插在前面会让它们误报"没有 port= 行"）。
  std::unique_ptr<nycdesk::transport::TlsServerIdentity> session_identity;
  if (insecure_plaintext) {
    if (!session_identity_options.require_client_pin_sha256_hex.empty()) {
      std::fprintf(stderr, "host: --tls-client-pin 与 --insecure-plaintext 互斥（明文没有身份可验）\n");
      return 2;
    }
  } else {
    if (session_identity_options.pfx_path.empty()) {
      const std::string base = ResolveSessionIdentityPath(session_identity_path, test_profile);
      if (!base.empty()) {
        session_identity_options.stored_identity_path = base;
      } else if (test_profile) {
        std::fprintf(stderr, "host: 测试档位不落盘会话身份（一次性自签；pin 每次启动都会变）\n");
      } else {
        std::fprintf(stderr, "host: 拿不到本用户私有目录，会话身份退回**进程内一次性自签**（每次启动换 pin）\n");
      }
    }
    nycdesk::transport::TlsServerIdentityInfo identity_info;
    nycdesk::transport::TlsServerIdentity* raw_identity = nullptr;
    const nycdesk::Status identity_status = nycdesk::transport::CreateTlsServerIdentity(
        session_identity_options, &raw_identity, &identity_info);
    if (!nycdesk::IsOk(identity_status) || raw_identity == nullptr) {
      // 机器可读的一行 + 人读的处置建议。**不静默重建**是这条路径的全部意义：
      // 文件坏掉时重新生成一个新身份，主控端会把它当成攻击（TOFU 拒绝），用户却不知道
      // 是自己机器上的一个坏文件造成的。
      std::printf("session_identity=failed\n");
      std::fflush(stdout);
      std::fprintf(stderr, "host: 会话 TLS 身份不可用（%s）：%s\n", nycdesk::StatusName(identity_status),
                   identity_info.error.c_str());
      return 1;
    }
    session_identity.reset(raw_identity);
    config.tls_identity = session_identity.get();
    if (identity_info.identity_file.empty()) {
      std::printf("session_identity=ephemeral\n");
      std::fflush(stdout);
    } else if (identity_info.created_first_time) {
      std::printf("session_identity=stored created=1\n");
      std::fflush(stdout);
      // 迁移提示必须在**第一次**就说清楚：升级后的现有安装必然换 pin，主控端会弹一次
      // 「证书变了」的确认。用户不知道这是预期行为时，最自然的解读就是"被攻击了"。
      std::fprintf(stderr,
                   "host: 首次生成会话身份（%s）。主控端需要重新确认一次指纹（TOFU）—— 这是预期行为，不是攻击。\n",
                   identity_info.identity_file.c_str());
    } else {
      std::printf("session_identity=stored created=0\n");
      std::fflush(stdout);
    }
    if (signaling_host[0] != '\0') {
      // 挂信令时对端（主控端）不在同一台机器上，读不到本机 stdout。这里在**连信令之前**
      // 就把会话 pin 打出来，联调脚本才能把它喂给客户端；生产环境由 lookup_reply 下发。
      // RunHost 还会再打一次同样的行（直连脚本按那次解析），所以这里用 first-match 就能读。
      // 以前这条只在 --via-relay 下打；现在两条路同时武装，中继会话随时可能来，
      // 所以判据改成"挂了信令"。
      const std::string_view early_pin = config.tls_identity->SpkiPin();
      std::printf("session_tls=on spki_pin=%.*s\n", static_cast<int>(early_pin.size()), early_pin.data());
      std::fflush(stdout);
    }
  }

  // 会话控制（schema_rev 12）：锁屏与隐私遮罩的平台实现在 win_media，由壳注入。
  // 为什么**即使 --echo-only 也注入**：这两个动作不碰输入注入，也不是媒体行为；
  // 而 --echo-only 的宿主照样在被控端屏幕上，用户点「隐私屏」时它必须能盖住屏幕。
#if defined(_WIN32)
  nycdesk::session::SessionControlBackend* const session_control =
      nycdesk::platform::WindowSessionControl();
  config.session_control = session_control;
  // 会话循环用高分辨率等待定时器（NYCD-506 P1）：Win11 新版本会合并普通
  // Sleep(1)/sleep_for，timeBeginPeriod(1) 也挡不住，采集态循环会掉到 ~30 拍/秒以下。
  // NYCD-511 L2：只在 HostVideoPipeline 有活跃视频/采集时使用，空闲/关视频仍 sleep_for。
  config.sleep_ms = &nycdesk::media::win::PreciseSleepMs;
  // 自定义隐私画面（schema_rev 38）：本地配置在会话开始前交给平台后端。
  session_control->SetPrivacyScreenContent(privacy_content);
  if (!privacy_content.image_path.empty() || !privacy_content.text.empty()) {
    std::printf("privacy_screen content image=%d text=%d\n",
                privacy_content.image_path.empty() ? 0 : 1,
                privacy_content.text.empty() ? 0 : 1);
    std::fflush(stdout);
  }
#endif

  // --deny-media 在参数全部解析完之后才生效：它压的是「本轮最终结果」，
  // 与 --allow-camera / --allow-audio 谁先谁后无关（见该参数的定义处注释）。
  if (deny_media) {
    allow_camera = false;
    allow_audio = false;
  }

  // 注入后端只能从平台层拿：common 没有「通用实现」，也没有 CreateInputBackend。
  // --echo-only 时**不创建**引擎，从进程层面就保证不会注入。
  // 例外：--video 且没有 --stimulus-bmp 时必须捕获，即使 echo-only 也要建引擎。
  const bool need_capture = config.video && config.stimulus_bmp.empty();
  // --print-caps 只是问能力：它不需要注入，也不需要捕获，但必须建引擎（QueryCaps 在引擎上）。
  const bool need_engine = !config.echo_only || need_capture || config.print_caps;
  std::unique_ptr<nycdesk::media::MediaEngine> engine;
  // 合成光标源的生命周期必须盖住整场会话（config 里只存裸指针）。
  std::unique_ptr<nycdesk::session::SyntheticCursorSource> cursor_source_synthetic;
  std::unique_ptr<nycdesk::media::CameraBackend> camera_backend;
  if (allow_camera) {
    nycdesk::media::CameraBackend* raw_camera = nullptr;
    const nycdesk::Status camera_created =
        camera_synthetic ? nycdesk::media::CreateSyntheticCameraBackend(&raw_camera)
                         : nycdesk::media::CreateCameraBackend(&raw_camera);
    if (!nycdesk::IsOk(camera_created) || raw_camera == nullptr) {
      // 创建失败不是"拒绝"：仍然把 allow_camera 置真（会话层据此回 denied/error 的差别），
      // 但明确说清本进程没有可用后端 —— 静默降级会让客户端以为对方没有摄像头。
      std::fprintf(stderr, "host: 摄像头后端创建失败（%s），本机摄像头不可用\n",
                   nycdesk::StatusName(camera_created));
      std::printf("camera_backend ok=0 reason=%s\n", nycdesk::StatusName(camera_created));
      std::fflush(stdout);
    } else {
      camera_backend.reset(raw_camera);
      std::printf("camera_backend ok=1 synthetic=%d\n", camera_synthetic ? 1 : 0);
      std::fflush(stdout);
    }
  } else {
    // reason 分开写：deny-media = 这一轮故意关掉（测试/取证），no-allow-camera = 调用方没给授权。
    // 合成一个词会让「这一轮没授权」和「这个版本不授权」在日志里长得一样。
    std::printf("camera_authorization=denied reason=%s\n",
                deny_media ? "deny-media" : "no-allow-camera");
    std::fflush(stdout);
  }
  config.allow_camera = allow_camera;
  config.camera_backend = camera_backend.get();

  // 麦克风后端：与摄像头同一套纪律 —— 未授权时连创都不创。
  std::unique_ptr<nycdesk::media::AudioCaptureBackend> audio_backend;
  if (allow_audio) {
    nycdesk::media::AudioCaptureBackend* raw_audio = nullptr;
    const nycdesk::Status audio_created =
        audio_synthetic ? nycdesk::media::CreateSyntheticAudioCaptureBackend(&raw_audio)
                        : nycdesk::media::CreateAudioCaptureBackend(&raw_audio);
    if (!nycdesk::IsOk(audio_created) || raw_audio == nullptr) {
      // 创建失败不是"拒绝"：仍然把 allow_audio 置真（会话层据此区分 denied 与 error），
      // 但明确说清本进程没有可用后端 —— 静默降级会让客户端以为对方没有麦克风。
      std::fprintf(stderr, "host: 麦克风后端创建失败（%s），本机麦克风不可用\n",
                   nycdesk::StatusName(audio_created));
      std::printf("audio_backend ok=0 reason=%s\n", nycdesk::StatusName(audio_created));
      std::fflush(stdout);
    } else {
      audio_backend.reset(raw_audio);
      std::printf("audio_backend ok=1 synthetic=%d\n", audio_synthetic ? 1 : 0);
      std::fflush(stdout);
    }
  } else {
    std::printf("audio_authorization=denied reason=%s\n",
                deny_media ? "deny-media" : "no-allow-audio");
    std::fflush(stdout);
  }
  config.allow_audio = allow_audio;
  config.audio_backend = audio_backend.get();
  config.audio_gain_db = audio_gain_db;

  // 外放静音后端（schema_rev 29，COL-255）：**不**挂在 --allow-audio/--allow-camera 上。
  // 那两个开关的语义是"允许远端听/看本机"，而这条是"允许远端让本机扬声器安静"——
  // 它不泄露任何内容，也不改变隐私边界。不创建后端时（Linux 本版）会话层如实回
  // HOST_AUDIO_UNSUPPORTED，主控端显示"被控端不支持"，按钮仍然可点。
  std::unique_ptr<nycdesk::session::HostMuteBackend> host_mute_backend;
  {
    nycdesk::session::HostMuteBackend* raw_mute = nullptr;
    const nycdesk::Status mute_created = nycdesk::session::CreateHostMuteBackend(&raw_mute);
    if (!nycdesk::IsOk(mute_created) || raw_mute == nullptr) {
      std::printf("host_mute_backend ok=0 reason=%s\n", nycdesk::StatusName(mute_created));
      std::fflush(stdout);
    } else {
      host_mute_backend.reset(raw_mute);
      std::printf("host_mute_backend ok=1\n");
      std::fflush(stdout);
    }
  }
  config.host_mute = host_mute_backend.get();

  if (need_engine) {
    nycdesk::media::MediaEngine* raw_engine = nullptr;
    const nycdesk::Status created = nycdesk::media::CreateMediaEngine(&raw_engine);
    if (!nycdesk::IsOk(created) || raw_engine == nullptr) {
      std::fprintf(stderr, "host: 创建媒体引擎失败（%s）\n", nycdesk::StatusName(created));
      return 1;
    }
    engine.reset(raw_engine);
    nycdesk::media::MediaConfig media_config;
    media_config.max_fps = config.video_fps;
    media_config.max_bitrate_kbps = config.video_bitrate_kbps;
    // input() 只在 Init 之后有效；Start() 是捕获生命周期，输入不需要。
    const nycdesk::Status initialized = engine->Init(media_config);
    if (!nycdesk::IsOk(initialized)) {
      std::fprintf(stderr, "host: 媒体引擎初始化失败（%s）\n", nycdesk::StatusName(initialized));
      return 1;
    }
    // 注入授权：**两个平台都默认拒绝**（长驻不等于默认放权），必须显式 --allow-input。
    //
    // 2026-12-01：宿主级的 NYCDESK_ALLOW_INJECT 判定已删除。它是「需要两个开关才能开」的
    // 那一半——用户的原则是：能用一个环境变量绕过的护栏不算护栏，反过来，要两个开关才开得
    // 起来的功能等于没开。产品开关只有 --allow-input 这一个，反方向只有 --no-input。
    // 2026-12-21：Windows 平台层那道 `NYCDESK_ALLOW_INJECT` 闸门也删了（见
    // `win_media/input_win.cpp` 的理由）—— 它让「忘了给环境变量」变成「输入静默失效、
    // 客户端毫无提示」，等于把产品开关变成了两个。
    const bool input_authorized = allow_input && !no_input;
    if (!config.echo_only && input_authorized) {
      config.input = &engine->input();
    }
    if (no_input) {
      // 不注入时也要说清：日志里"没有输入"与"输入被关了"是两件事。
      std::fprintf(stderr, "host: 远程输入已禁用（--no-input），本次会话只传画面\n");
      // 关掉也是一种状态，必须如实上报（理由与摄像头/麦克风相同）：只写 stderr 时，
      // 读 stdout 的主控端与排障脚本会分不清「没授权」和「这个版本根本不报这行」。
      std::printf("input_authorization=denied reason=no-input\n");
      std::fflush(stdout);
    } else if (!input_authorized) {
      // 这条必须打：运维看到「点了没反应」时，第一件事是确认被控端到底授没授权。
      std::fprintf(stderr,
                   "host: 远程输入未授权（默认拒绝；需要注入请显式 --allow-input），"
                   "本次会话只传画面\n");
      std::printf("input_authorization=denied reason=no-allow-input\n");
      std::fflush(stdout);
    } else {
      // 显式 --allow-input 且没被 --no-input 关掉才算 granted。
      std::printf("input_authorization=granted\n");
      std::fflush(stdout);
    }
    if (need_capture) {
      config.capture = &engine->capture();
    }
    // 降规格后端：平台层实现（Windows = GDI StretchDIBits），拿不到就留空 ——
    // runner 会打印 `video_scale available=0` 并照原尺寸发，绝不假装缩过。
    config.frame_scaler = engine->scaler();
    // 能力真值随会话配置下传：会话层（common）用它判定 CONFIG 请求，
    // 平台层只负责探测（F31：报真值，查不到就报 0/false，不猜）。
    config.encoder_caps = engine->QueryCaps();
    config.encoder_caps_known = true;
    // 编码器候选清单：启动时打一次，运维/评审据此知道本机到底有哪些编码器可选，
    // 以及"GOP 能不能设"是哪个 MFT 的属性。--print-caps 也带上（它就是诊断出口）。
    if (config.video || config.print_caps) {
      nycdesk::media::LogEncoderCandidates();
    }
    if (config.print_caps) {
      std::printf("host_caps h264=%d h265=%d av1=%d hardware=%d max_width=%u max_height=%u\n",
                  config.encoder_caps.h264 ? 1 : 0, config.encoder_caps.h265 ? 1 : 0,
                  config.encoder_caps.av1 ? 1 : 0, config.encoder_caps.hardware ? 1 : 0,
                  static_cast<unsigned>(config.encoder_caps.max_width),
                  static_cast<unsigned>(config.encoder_caps.max_height));
      std::fflush(stdout);
      return 0;
    }
  }

  // 光标通道的**只读**指针来源（schema_rev 26）：平台引擎给真实指针，--cursor-synthetic
  // 换成合成源。这一段**不在 need_engine 里**：`--echo-only --stimulus-bmp` 是光标通道的
  // 主验收路径（没有采集就没有烘焙，合成源的位移直接来自入站输入），要求「必须有引擎」
  // 会把这条路整条堵死。日志必须留下这一行，否则「这组数字是不是真指针」无从判断。
  if (cursor_synthetic) {
    cursor_source_synthetic = std::make_unique<nycdesk::session::SyntheticCursorSource>();
    config.cursor_source = cursor_source_synthetic.get();
  } else if (engine) {
    config.cursor_source = engine->cursor_source();
  }
  std::printf("cursor_source=%s has_source=%d\n",
              cursor_synthetic ? "synthetic" : "platform",
              config.cursor_source != nullptr ? 1 : 0);
  std::fflush(stdout);

  // E7：走信令服务时，先把「我在这里监听」登记到信令服务，再启动原有监听循环。
  // 信令连接只负责 register/heartbeat；会话本身仍是 RunHost 建立的那**同一条** TCP。
  std::unique_ptr<nycdesk::signaling::Client> signaling;
  std::atomic<bool> heartbeat_stop{false};
  // 心跳线程的睡眠必须**可打断**：旧实现是 sleep_for(3s)，退出要等满一拍，
  // 断线后的重连也只能等到下一个整拍。cv + 「距下一次动作多少毫秒」既让 Stop 立刻生效，
  // 也让退避等待精确到毫秒。
  std::mutex heartbeat_mu;
  std::condition_variable heartbeat_cv;
  std::thread heartbeat;
  // 监护对象与它引用的注册请求都必须活到 main 结束：心跳线程在会话期间一直在跑。
  nycdesk::protocol::SignalingRegister register_request{};
  // NYCD-146：端口映射会话与它换来的那一条公网候选。声明在这里（而不是 register 附近）
  // 是为了让映射发生在**连信令之前** —— 协商最长要几秒，压在注册之前会把"注册太久"
  // 变成另一个问题。对象活到 main 结束，析构时主动回收映射。
  std::unique_ptr<nycdesk::host::PortMapSession> port_map;
  nycdesk::protocol::Candidate wan_candidate{};
  bool has_wan_candidate = false;
  std::unique_ptr<ClientLink> signaling_link;
  std::unique_ptr<nycdesk::signaling::LinkSupervisor> supervisor;
  LinkStateReporter link_reporter;
  if (signaling_host[0] != '\0') {
    // 自设配对码的来源决议：CLI 显式给的优先；否则读本机保存的那一份。
    //
    // 为什么读不到就只告警、不退出：设置文件坏了不该让用户**连**都连不上。
    // 退回去的行为是随机码（老行为），但必须大声说出来 —— 用户会以为自设码还在生效，
    // 然后拿着它去主控端输，得到的是 PAIR_CODE_INVALID，而屏幕上什么提示都没有。
    if (!pair_code_from_cli) {
      // 设置文件已在前面统一读过一次（隐私画面也要用）；这里只取自设配对码。
      // 读失败时上面已经打过告警与 pair_code_settings=unreadable，这里不再重复。
      if (loaded_settings.status == nycdesk::host::HostSettingsLoad::kLoaded) {
        preset_pair_code = loaded_settings.settings.pair_code;
      }
    }
    // 配对码必填（rev 19）：服务端已经不再生成随机码，没码的注册一定失败。
    // 在连信令**之前**就拒，用户拿到的是一条能照做的提示，而不是一条网络错误。
    if (preset_pair_code.empty()) {
      std::fprintf(stderr,
                   "host: 走信令必须自设配对码：--pair-code <配对码>（6–64 位，字符不限，不能用 @）\n"
                   "host: （设过一次会存到 %s，以后不用再带；服务端不会再替你生成随机码）\n",
                   settings_target.c_str());
      std::printf("pair_code_required reason=missing-preset\n");
      std::fflush(stdout);
      return 2;
    }
    if (tls_pin.empty()) {
      std::fprintf(stderr, "host: --via-signaling 必须同时给 --tls-pin（TLS 1.3 SPKI pin）\n");
      return 2;
    }
    // 端口 0 时先借一次 bind 拿内核分配的端口：登记给客户端候选地址必须是真实端口。
    if (config.port == 0) {
      nycdesk::transport::Listener* probe = nullptr;
      const nycdesk::Status opened = nycdesk::transport::OpenListener(config.bind_addr, 0, &probe);
      if (!nycdesk::IsOk(opened) || probe == nullptr) {
        std::fprintf(stderr, "host: 为信令登记分配端口失败（%s）\n", nycdesk::StatusName(opened));
        return 1;
      }
      config.port = probe->bound_port();
      probe->Close();
      delete probe;
    }

    // NYCD-146：为本机监听端口要一条**公网可达**的候选（路由器端口映射）。
    //
    // 为什么必须在注册之前：register 里登记的候选是主控端唯一的信息来源。只登记局域网地址，
    // 主控端在移动网络/别的局域网时就必然超时（现场：192.168.110.228:7812）。
    // 证书：PCP → NAT-PMP → UPnP-IGD 依次尝试（见 port_map.hpp）。
    //
    // 不谎报：映射成功但 WAN IP 是 CGNAT/RFC1918 时**不登记**（登记出去等于宣称公网可达），
    // 打一行 wan_map=cgnat 并立刻回收，不在路由器上留一条没人用的映射。
    if (config.port != 0) {
      nycdesk::host::PortMapConfig map_config;
      map_config.internal_port = config.port;
      // 只映射这一个监听端口、只映射 TCP（安全边界：不做全端口映射）。
      map_config.internal_ipv4 = nycdesk::host::SelectLanIPv4(LocalIPv4Addresses());
      map_config.timeout_ms = 500;
      map_config.ssdp_timeout_ms = 1000;
      // 启动阶段打点：2026-12-22 18:35 那次「宿主起不来」只有「最后一行是 NAT-PMP」
      // 这一条线索，而日志是壳 tee 出来的（壳一停抽管道，宿主写什么都看不见）。
      // 打点让下一次能直接说出卡在哪一段，不用再从最后一行反推。
      std::fprintf(stderr, "host: 启动阶段 port_map begin\n");
      std::fflush(stderr);
      port_map = std::make_unique<nycdesk::host::PortMapSession>(
          map_config, nycdesk::host::CreatePortMapIo());
      (void)port_map->Start(nullptr);
      std::fprintf(stderr, "host: 启动阶段 port_map end\n");
      std::fflush(stderr);
      const nycdesk::host::PortMapOutcome& mapped_outcome = port_map->outcome();
      const nycdesk::host::WanRegistration registration =
          nycdesk::host::DecideWanRegistration(map_config, mapped_outcome);
      std::printf("%s\n", registration.log_line.c_str());
      if (registration.register_candidate) {
        wan_candidate.addr = mapped_outcome.external_ipv4;
        // 外部端口可能与内部端口不同：登记的是**外部**那个，否则主控端连不到。
        wan_candidate.port = mapped_outcome.external_port;
        wan_candidate.proto = "tcp";
        wan_candidate.kind = "wan";
        // 比局域网低：同网段直连永远更优；priority 只在同族（同为 wan）内排序。
        wan_candidate.priority = 50;
        has_wan_candidate = true;
        port_map->StartMaintenance([](const nycdesk::host::PortMapOutcome& renewed) {
          if (renewed.reachable()) {
            std::printf("wan_map=renew provider=%s wan_ip=%s ext_port=%u lease_s=%u\n",
                        renewed.provider.c_str(), renewed.external_ipv4.c_str(),
                        static_cast<unsigned>(renewed.external_port),
                        static_cast<unsigned>(renewed.lease_seconds));
          } else {
            std::printf("wan_map=renew_failed provider=%s reason=%s\n",
                        renewed.provider.c_str(), renewed.reason.c_str());
          }
          std::fflush(stdout);
        });
      } else if (mapped_outcome.external_port != 0) {
        // 映射建出来了但不可达（CGNAT / 上一级私有）：立刻回收，不留僵尸映射。
        port_map->Release();
      }
      std::fflush(stdout);
    }

    std::fprintf(stderr, "host: 启动阶段 signaling begin\n");
    std::fflush(stderr);
    signaling = std::make_unique<nycdesk::signaling::Client>();
    const nycdesk::Status dialed = nycdesk::signaling::DialSignaling(
        signaling.get(), signaling_host, signaling_port, tls_pin, kSignalingDialTimeoutMs);
    if (!nycdesk::IsOk(dialed)) {
      std::fprintf(stderr, "host: 连接信令服务失败（%s）\n", nycdesk::StatusName(dialed));
      return 1;
    }
    std::fprintf(stderr, "host: 启动阶段 signaling end\n");
    std::fflush(stderr);
    // 入站泵：中继授权是**推送**（105），而且心跳线程会在这条连接上继续发 ping。
    // 两个读者会互相拆行，所以从这里开始由泵独占读端，RPC 改成等泵分发。
    const nycdesk::Status pumped = signaling->StartPushPump();
    if (!nycdesk::IsOk(pumped)) {
      std::fprintf(stderr, "host: 信令入站泵启动失败（%s）\n", nycdesk::StatusName(pumped));
      return 1;
    }

    // 设备身份（P2.1）：第一次运行时生成 CNG ECDSA P-256 密钥对，私钥用 DPAPI
    // **当前用户作用域** 加密落盘，之后每次运行解出同一把公钥。公钥的线上格式是 DER X.509
    // SubjectPublicKeyInfo —— 与 Android Keystore 的 publicKey.encoded 同一口径，
    // 服务端 TOFU 逐字节比对的就是这串字节。
    //
    // 拿不到身份时**如实说**（stderr + 结构化事件），并回退到既有占位串：那把字符串不是身份，
    // 只是让 schema 里 required 的字段仍有值；服务端的 TOFU 对固定字符串没有任何约束力，
    // 所以这条路径必须留下「身份未就位」的证据，不能静默。
    nycdesk::platform::HandshakeIdentity identity =
        nycdesk::platform::LoadHandshakeIdentity(identity_dir);
    {
      nycdesk::log::Event identity_event("device.identity");
      identity_event.Role("host");
      if (!identity.public_key_spki.empty()) {
        // 只打指纹前 8 字节：完整指纹与公钥都不是机密，但日志里没有它们的用途。
        identity_event.Text("status", "ready").Text(
            "fingerprint", nycdesk::platform::ShortFingerprint(identity.fingerprint_hex));
        std::printf("identity=ready fingerprint=%s\n",
                    nycdesk::platform::ShortFingerprint(identity.fingerprint_hex).c_str());
      } else {
        identity_event.Text("status", "unavailable").Text("reason", identity.error);
        // 设计稿 §5：身份不可用时**降级成"没有身份"，绝不降级成"假装有身份"**。
        // 但 register.pub_key 在 schema 里是 required=true（rev 8），空值过不了生成物的
        // Validate()——所以这里仍写一个**明确不是密钥**的标记串，并在同一行日志里说清它是什么。
        // 服务端只会把它当作"该设备没有可用公钥"：host 永不 connect，而主控端在身份不可用时
        // 根本不 register，于是 TOFU 永远不会拿这个标记去做比对（形式主义的那条路被堵住）。
        std::fprintf(stderr,
                     "host: 设备身份不可用（%s），本次注册不带真公钥，服务端 TOFU 不绑定身份；"
                     "排查后重启即可，无需重新配对\n",
                     identity.error.c_str());
        std::printf("identity=unavailable\n");
      }
      nycdesk::log::EventSink(std::cout).Write(identity_event);
    }

    // 引用而不是局部对象：这个请求要被心跳线程在重连时反复复用（同一个 device_id
    // 与配对码），所以它的生命周期必须覆盖整条线程，而不是这个 if 块。
    nycdesk::protocol::SignalingRegister& request = register_request;
    if (!identity.public_key_spki.empty()) {
      // device_id 由公钥指纹派生（schema 里它的 doc 就是「设备稳定标识」）：跨重启稳定、
      // 与身份同生共死。丢钥匙＝新设备，不需要再维护第二个持久字段。
      request.device_id =
          nycdesk::platform::DeviceIdFromFingerprint("nycdesk-host", identity.fingerprint_hex);
      request.pub_key = identity.public_key_spki;
    } else {
      // 老路径：占位串 + 每次运行随机的 device_id（P2.1 之前的原样行为）。
      request.device_id = "nycdesk-host-" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
      const char kPublicKey[] = "nycdesk-dev";
      request.pub_key.assign(kPublicKey, kPublicKey + sizeof(kPublicKey) - 1);
    }
    nycdesk::protocol::Candidate candidate{};
    // 候选地址必须是客户端可达的地址。默认监听 127.0.0.1 时若原样登记，手机会连回
    // 自己；address_plan 已优先选 LAN IPv4（显式 --advertise 仍可强制回环自测）。
    const char* const candidate_addr = address_plan.candidate_addr.c_str();
    candidate.addr = candidate_addr;
    // 登记端口可以与监听端口不同：走中继/隧道时，被控端对外的入口是 8443，
    // 本地仍在 config.port 上监听。0 = 用户没指定，沿用监听端口。
    candidate.port = address_plan.candidate_port != 0 ? address_plan.candidate_port : config.port;
    candidate.proto = "tcp";
    candidate.kind = "host";
    candidate.priority = 100;
    request.candidates.push_back(candidate);
    // 公网那条（映射成功才有）：kind="wan"，proto 与局域网那条一致。
    // 协议不新增字段 —— Candidate 的 addr/port/proto/kind/priority 本来就是按列表设计的。
    if (has_wan_candidate) {
      request.candidates.push_back(wan_candidate);
    }
    // 能力声明必须与本次实际授权一致：没给 --allow-input 就不宣称 input，开了
    // audio/file 就如实宣称；剪贴板默认开启，始终宣称（NYCD-351 N-11）。
    const bool input_authorized = allow_input && !no_input && !config.echo_only;
    request.capabilities = nycdesk::host::HostCapabilities(
        input_authorized, allow_camera, allow_audio, allow_file_transfer);
    request.profile = "office";
    // 屏表（schema_rev 6）：主控端要靠它决定「往哪块屏注入」，也是 display_id 的取值依据。
    // 枚举失败（无桌面）时留空表，协议里「缺省 = 单屏」的语义仍然成立。
    request.displays = nycdesk::ToProtocolDisplays(nycdesk::platform::EnumerateDisplays());
    // 会话通道身份（schema_rev 15）：把**本次会话证书**的 SPKI pin 一并上报，lookup_reply
    // 原样回传给主控端。用户只输配对码时，身份只能从这条路过来——这张证书是每台机器、
    // 每次换证书都不同的，内置一个全局默认根本不可能对。
    // 只报**证书**的 pin，不报设备身份公钥：前者决定"连到的 TLS 对端是不是它"，
    // 后者已经被 register.pub_key + TOFU 覆盖，混在一起会让两种信任被当成一件事。
    if (config.tls_identity != nullptr) {
      request.session_pin = std::string(config.tls_identity->SpkiPin());
    }
    // 自设配对码（schema_rev 17）：空 = 服务器随机生成（老行为，wire 上也不发这个键）。
    request.pair_code = preset_pair_code;

    nycdesk::protocol::SignalingRegisterReply reply{};
    const nycdesk::Status registered = signaling->Register(request, &reply);
    if (!nycdesk::IsOk(registered)) {
      const std::string error_code = signaling->last_error().code;
      if (error_code == "PAIR_CODE_TAKEN") {
        // 明确拒绝，**不**静默换成随机码：用户会以为自设码生效了，实际主控端输进去的
        // 是另一个码，于是"连不上"没有任何线索。这里的处置只有两个 —— 换码，或把占用
        // 这个码的那台被控端停掉。
        // 不回显码值：日志会被壳 tee 落盘（NYCD-351 N-01），遇到冲突时用户本来就知道自己设的码。
        std::fprintf(stderr,
                     "host: 自设配对码已被另一台**在线**被控端占用（服务端 PAIR_CODE_TAKEN）。\n"
                     "host: 换一个码重试：--pair-code <配对码>；查看本机保存的位置：%s\n"
                     "host: 本次启动已终止，没有注册，也不会改成随机码。\n",
                     settings_target.c_str());
        std::printf("pair_code_conflict code=PAIR_CODE_TAKEN\n");
        std::fflush(stdout);
        return 2;
      }
      if (error_code == "PAIR_CODE_REQUIRED") {
        // 服务端配了 preset-only：它不再替被控端发码。这里唯一正确的处置是告诉用户
        // 「去设一个码」，绝不落回随机码 —— 那条路在 preset-only 下已经不存在，硬塞一个
        // 只会让主控端输的码与服务器认的码不是同一个，表现为"码填对了却连不上"。
        std::fprintf(stderr,
                     "host: 这台信令服务器要求被控端自己设配对码（服务端 PAIR_CODE_REQUIRED）。\n"
                     "host: 设一个 6–64 位的码再来：--pair-code <配对码>"
                     "（设过一次就会存进 %s，以后不用再带）\n"
                     "host: 本次启动已终止，没有注册，也没有改用随机码。\n",
                     settings_target.c_str());
        std::printf("pair_code_required code=PAIR_CODE_REQUIRED\n");
        std::fflush(stdout);
        return 2;
      }
      std::fprintf(stderr, "host: 注册信令失败（%s code=%s）\n", nycdesk::StatusName(registered),
                   error_code.c_str());
      return 1;
    }

    // 只有服务端确认了才落盘：注册失败（含 PAIR_CODE_TAKEN）不该覆盖本机已经能用的旧码。
    // 写失败同样不许静默 —— 用户以为设上了，重启后却回到随机码。
    if (!preset_pair_code.empty() && pair_code_from_cli) {
      // 保存配对码时保留设置文件里已有的自定义隐私画面（schema_rev 38）：
      // 只写 pair_code 会把用户配好的 privacy_text / privacy_image 一起抹掉。
      nycdesk::host::HostSettings to_save;
      to_save.pair_code = preset_pair_code;
      if (loaded_settings.status == nycdesk::host::HostSettingsLoad::kLoaded) {
        to_save.privacy_text = loaded_settings.settings.privacy_text;
        to_save.privacy_image = loaded_settings.settings.privacy_image;
      }
      const nycdesk::Status saved =
          nycdesk::host::SaveHostSettings(settings_target, to_save);
      if (!nycdesk::IsOk(saved)) {
        std::fprintf(stderr,
                     "host: 自设配对码已生效，但保存失败（%s）—— 重启后会回到随机码。\n"
                     "host: 目标路径：%s\n",
                     nycdesk::StatusName(saved), settings_target.c_str());
        std::printf("pair_code_persist=failed reason=%s\n", nycdesk::StatusName(saved));
      } else {
        std::printf("pair_code_persist=saved path=%s\n", settings_target.c_str());
      }
    }

    // 码值**不进 stdout/日志**（NYCD-351 N-01：壳会把宿主 stdout tee 成日志文件，码是唯一
    // 凭证）：只留固定占位与长度。桌面壳本来就知道自己传给 --pair-code 的码；这一行是
    // 「注册成功 + 实际挂在哪台信令」的机器信号，消费方认 `pair_code=<redacted>` 即可。
    std::printf("pair_code=%s device_id=%s candidate=%s:%u signaling=%s:%u tls=%s\n",
                nycdesk::RedactedPairCodeTag(preset_pair_code).c_str(), reply.device_id.c_str(),
                candidate_addr, static_cast<unsigned>(candidate.port), signaling_host,
                static_cast<unsigned>(signaling_port), signaling->tls_version().c_str());
    std::printf("pair_code_source=preset expires=never\n");
    std::fflush(stdout);
    nycdesk::log::Event registered_event("signaling.registered");
    registered_event.Role("host")
        .Transport("tls")
        .TlsVersion(signaling->tls_version())
        .Count("port", config.port);
    nycdesk::log::EventSink(std::cout).Write(registered_event);

    // 心跳 + 自愈（P0，2026-12-02）。
    //
    // 旧行为：任一 ping 失败就 break，心跳永久停止。服务端 Sweep 之后删掉设备与配对码，
    // 这台机器从所有主控端的视野里消失，而界面上一切正常 —— 只能靠人重启被控端。
    // 现在的语义：心跳失败只说明**这条连接**没了（Wi-Fi 漫游、NAT 重绑定、RTT 尖峰、
    // 服务端重启都是预期事件），带退避重建连接并重新注册，直到成功。
    // 策略在 common 的 LinkSupervisor 里（可用假时钟单测），这里只提供 IO 与状态出口。
    signaling_link = std::make_unique<ClientLink>(signaling.get(), signaling_host, signaling_port,
                                                  tls_pin, &register_request);
    supervisor = std::make_unique<nycdesk::signaling::LinkSupervisor>(
        signaling_link.get(), nycdesk::signaling::SupervisorConfig{});
    supervisor->SetObserver(&link_reporter);
    supervisor->MarkOnline(nycdesk::SteadyNowMs());
    heartbeat = std::thread([&supervisor, &heartbeat_stop, &heartbeat_mu, &heartbeat_cv] {
      while (!heartbeat_stop.load()) {
        const std::uint32_t wait_ms = supervisor->Step(nycdesk::SteadyNowMs());
        std::unique_lock<std::mutex> lock(heartbeat_mu);
        heartbeat_cv.wait_for(lock, std::chrono::milliseconds(wait_ms),
                              [&heartbeat_stop] { return heartbeat_stop.load(); });
      }
      supervisor->Stop();
    });
  } else {
    // 不挂信令 = 主控端只能手填地址直连。界面据此说「未启用信令」，
    // 而不是让用户对着一行「信令：<addr>」去猜为什么主控端找不到这台机器。
    std::printf("signaling_state state=disabled\n");
    std::fflush(stdout);
  }

  // 停心跳：先置位（监护线程在下一个 Step 前会看到），再唤醒等待。
  // 两步缺一不可 —— 只置位的话线程正睡在退避里，最长要等 30s 才退出。
  const auto stop_heartbeat = [&] {
    heartbeat_stop.store(true);
    {
      std::lock_guard<std::mutex> lock(heartbeat_mu);
    }
    heartbeat_cv.notify_all();
    if (heartbeat.joinable()) {
      heartbeat.join();
    }
  };

  // 打洞用的 STUN 候选链（NYCD-158）：显式 --stun → 信令主机:3478 → 内置兜底。
  // 为什么不再是单目标：用户自建的信令机实测只有 8443/TCP 通、3478/UDP 不回包，单目标
  // 会让整条打洞先白等一轮 STUN 超时，日志里看起来却像"对端不可达"。换目标必须留痕
  // （ProbeStunChain 打 `stun=…(fallback#N from=… reason=…)`），否则用户不知道自己在用谁。
  // 没有信令就没有 punch_offer 的交换，所以这条只在 --via-signaling 下存在。
  std::vector<nycdesk::transport::UdpAddress> stun_candidates;
  {
    std::vector<nycdesk::transport::UdpAddress> configured_stun;
    if (stun_host[0] != '\0') {
      nycdesk::transport::UdpAddress explicit_stun{};
      std::snprintf(explicit_stun.host, sizeof(explicit_stun.host), "%s", stun_host);
      explicit_stun.port = stun_port != 0 ? stun_port : 3478;
      configured_stun.push_back(explicit_stun);
    }
    stun_candidates = nycdesk::session::BuildStunCandidates(configured_stun, signaling_host);
  }
  nycdesk::transport::UdpAddress stun_endpoint{};
  if (!stun_candidates.empty()) {
    stun_endpoint = stun_candidates.front();
  }

  // 打洞用的时钟必须活到**会话结束**：打洞成功后 `UdpStreamSocket` 持有对它的引用
  // （TakeStream → MakeUdpStreamSocket），回调返回后那条可靠流还在被会话使用。作为
  // 回调里的局部变量时，流的每一次 NowMs() 都在读一个已析构的对象 —— MSVC 上表现为
  // 会话刚建起来就 AV（NYCD-166 本机实测）。放在 main 作用域，与 serve 循环同寿。
  nycdesk::SteadyClock punch_clock;
  nycdesk::Status status = nycdesk::Status::Ok;
  if (signaling == nullptr) {
    if (legacy_via_relay) {
      // 给了 --via-relay 却没挂信令：中继票只能由信令签发，这条组合没有意义。
      // 明确拒绝而不是静默忽略——静默忽略会让脚本以为"这次是中继会话"。
      std::fprintf(stderr, "host: --via-relay 需要同时给 --via-signaling（中继票由信令服务签发）\n");
      return 2;
    }
  } else {
    // 中继与直连**同时**武装（2026-12-04，NYCD-145）：这里只提供"取一张票"的回调，
    // 调度交给 RunHost —— 它在等会话时同时轮询监听与这张票，先到先得。
    //
    // 为什么回调是**非阻塞**的（1ms 的等待预算）：RunHost 每 200ms 问一次，票晚 200ms
    // 被取走无关紧要（票有效期 60s），但阻塞在这里会让直连侧整整一段都接不到人。
    config.relay_grant = [&signaling](nycdesk::transport::RelayEndpoint* out) -> nycdesk::Status {
      if (signaling == nullptr || out == nullptr) {
        return nycdesk::Status::InvalidArgument;
      }
      nycdesk::protocol::SignalingRelay grant{};
      const nycdesk::Status waited = signaling->WaitRelayGrant(&grant, 1);
      if (!nycdesk::IsOk(waited)) {
        return waited;  // Timeout = 这一刻没有票（正常的空轮询）
      }
      std::string grant_error;
      const nycdesk::Status applied =
          nycdesk::session::ApplyAndLogRelayGrant(grant, out, "host", &grant_error);
      if (!nycdesk::IsOk(applied)) {
        // 票过期/字段缺失：说清是哪一张、为什么用不了，然后照常等下一张。
        std::fprintf(stderr, "host: 中继票不可用（%s）\n", grant_error.c_str());
        return applied;
      }
      std::printf("relay_grant role=host session=%s addr=%s port=%u\n", out->session_id.c_str(), out->host,
                  static_cast<unsigned>(out->port));
      std::fflush(stdout);
      return nycdesk::Status::Ok;
    };

    // 第三路：UDP 打洞（NYCD-158）。被控端只在对端发起 punch_offer(113) 时才动 ——
    // 没人想打洞就一个 socket 都不开（理由见 p2p_wiring.hpp 的 PunchRole）。
    //
    // 这里会阻塞最多 HostConfig::budget.punch_ms（默认 5s）把打洞跑完：这是**故意的**。
    // 打洞必须两端的探测在同一时间窗里互相穿过，中途放弃等于白打。
    //
    // 但它**不再占住等待线程**（2026-12-07，NYCD-170）：RunHost 把这条回调放在自己的
    // 线程上跑，等待线程同时继续取中继票 —— 先成的先用。`cancel` 是那一边赢下之后
    // 打过来的中止信号，一路传到探测循环（20 ms 粒度）与 STUN 收包，所以"中继已接上"
    // 与"打洞线程还在跑"不会叠加成 3 秒的等待。
    config.udp_punch = [&signaling, &stun_candidates, &config, &punch_clock](
                           const std::atomic<bool>* cancel,
                           std::unique_ptr<nycdesk::transport::Socket>* out, std::string* reason,
                           nycdesk::session::LinkFacts* facts) -> nycdesk::Status {
      if (signaling == nullptr || out == nullptr) {
        return nycdesk::Status::InvalidArgument;
      }
      nycdesk::protocol::SignalingPunchOffer offer{};
      const nycdesk::Status waited = signaling->WaitPunchOffer(&offer, 1);
      if (!nycdesk::IsOk(waited)) {
        return waited;  // Timeout = 这一刻没有对端在打洞（正常的空轮询）
      }
      nycdesk::signaling::ClientPunchExchange exchange(signaling.get());
      exchange.SeedOffer(offer);
      nycdesk::session::PunchWiringConfig punch;
      punch.session_id = offer.session_id;
      // 打洞窗口与会话里另外三个窗口同源（SessionBudget）：总预算改一处，四个一起变。
      // 以前这里各自是 PunchConfig 的默认 3000，于是慢机器上「本端打通、对端还在打」（NYCD-250）。
      punch.punch.timeout_ms = config.budget.punch_ms;
      punch.peer_wait_ms = config.budget.punch_ms;
      if (!stun_candidates.empty()) {
        punch.stun_server = stun_candidates.front();
      }
      punch.stun_candidates = stun_candidates;
      punch.ticket = offer.endpoint.ticket;
      // 报给对端的内网地址：与 `lan_addr=` 同一份来源（壳探测的 LAN IPv4）。没有 LAN 口
      // （只有公网/蜂窝）时留空，对端只用 STUN 的 observed —— 不拿 0.0.0.0 冒充。
      if (!config.lan_ipv4.empty()) {
        punch.self_local_host = config.lan_ipv4.front();
      }
      punch.open_socket = nycdesk::session::OpenPunchSocket;
      punch.cancel = cancel;
      // 一个产物两种证据：`p2p_path=udp_punched`（打洞这一级）与 `p2p=punched role=host`
      // （被控端壳给出的对端/映射/计数）。交出流的顺序与失败原因只在 RunPunchSource 里。
      return nycdesk::session::RunPunchSource(
          nycdesk::session::PunchRole::kHost, exchange, punch, punch_clock, out, reason, facts,
          [&offer](const nycdesk::session::PunchAttempt& attempt) {
            std::printf(
                "p2p=punched role=host session=%s peer=%s:%u mapping=%s stats=%u/%u/%u rtt_ms=%u\n",
                offer.session_id.c_str(), attempt.peer.observed_addr.c_str(),
                static_cast<unsigned>(attempt.peer.observed_port), attempt.mapping.detail.c_str(),
                attempt.stats.probes_sent, attempt.stats.probes_received,
                attempt.stats.acks_received, attempt.stats.rtt_ms);
            std::fflush(stdout);
          });
    };
  }

  // 长驻：一条会话结束后**继续等会话**（直连或中继，先到先得）。与 systemd 的
  // Restart=always 是两件事 —— 后者兜进程崩溃，这里兜「会话正常结束」（对端 Bye、
  // max_messages 到点、握手失败、中继链路断开）。
  // 端口必须固定：端口 0 会让每次重启换一个端口，而信令服务里登记的候选地址就作废了。
  if (serve_forever && config.port == 0) {
    std::fprintf(stderr, "host: --serve 需要固定端口（--listen <addr>:<port>），端口 0 会每次换端口\n");
    return 2;
  }
  // 桌面看门狗：解锁助手把输入桌面切到 Winlogon 之后，如果会话已经解锁而桌面没被切回来，
  // 用户看到的是黑屏（2026-12-22 P0）。恢复动作不能只挂在助手的退出路径上 —— 那一刻会话
  // 还锁着，`SwitchDesktop(Default)` 必然失败。所以由宿主这条常驻线程兜底，判据是
  // 「LogonUI 不在 + 输入桌面不是 Default」，与任何一次解锁尝试的成败无关。
  // 与 `启动阶段 port_map begin/end` 配对：这两行之间是信令注册 + 预热。
  // 只看到 port_map end 而没有这一行，就说明卡在信令那一段。
  std::fprintf(stderr, "host: 启动阶段 serve begin\n");
  std::fflush(stderr);
#if defined(_WIN32)
  nycdesk::host::StartDesktopWatch();
#endif
  // 监听与循环都在 RunHostServe 里：端口只开一次，会话结束后回到同一条 listener
  // （NYCD-202：会话之间关端口会让已信任地址的第二次连接被 RST）。
  status = nycdesk::session::RunHostServe(config, serve_forever, serve_backoff_max_ms);
  stop_heartbeat();
  if (signaling != nullptr) {
    signaling->Close();
  }
  if (!nycdesk::IsOk(status)) {
    std::fprintf(stderr, "host: 退出（%s）\n", nycdesk::StatusName(status));
    return 1;
  }
  return 0;
}

// 退出漏斗（2026-12-10，COL-242）。
//
// 现场：`meta host exited code=-1` 之前**一行都没有**，于是"宿主为什么没了"只能靠猜。
// 这一行把"进程自己走出去"的每种结局都留成证据：0 = 正常收工，1 = 运行失败，
// 2 = 参数错误，3 = 本机已有另一个宿主，70 = 会话循环卡死（见 host_runner.cpp 的看门狗）。
// **本行缺席**恰好是另一类事实：进程被外部终止——Dart 的 `Process.kill()` 在 Windows 上
// 走 TerminateProcess(-1)，壳记下的就是 `host exited code=-1`（本地实测 kill() → -1）。
// 那种情况下任何进程内代码都没有机会执行，所以"壳为什么杀它"必须由壳自己记
// （见 controlled_host.dart 的 `shell kill requested` 行）。
int main(int argc, char** argv) {
  // 崩溃转储助手模式（2026-12-12）：必须在装崩溃处理器与任何初始化之前认出来。
  // 它由崩溃线程以 `--crash-dump-helper` 拉起，只做"把目标进程的 minidump 写出来"。
#if defined(_WIN32)
  const int helper = nycdesk::platform::RunCrashDumpHelperIfRequested(argc, argv);
  if (helper >= 0) {
    return helper;
  }
#endif
  const int code = RunMain(argc, argv);
  std::printf("host_exit code=%d reason=%s\n", code, code == 0 ? "ok" : "abnormal");
  std::fflush(stdout);
  return code;
}
