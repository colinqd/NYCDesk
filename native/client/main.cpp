// 主控端薄壳（P1-3 + P1-6 输入联调入口）。**只解析 flag 并调用 runner/传输层**。
//
// `--code/--save-frame/--frames` 是 P1-4/P1-5 的入口（SRP 配对、落盘一帧 BMP、跑满 N 帧），
// 这里先接受参数并**明确拒绝**尚未实现的功能：静默忽略会让联调脚本以为功能已经生效。
//
// P1-6 的 `--input-script / --on-focus-lost` 需要「连上就发」，
// 而 RunClient 的节奏是「发 N 条 Key 并校验回声」；两者用途不同，所以这三条走本文件里的
// 小循环（仍复用 transport::Channel 与协议编解码，不另开一套链路）。
// ⚠ P1 的 CLI client 没有窗口，因此没有「真实失焦事件」；`--on-focus-lost` 是手动触发路径，
//   只发送一条 ReleaseAll 消息（注入只发生在宿主侧）。
// ⚠ 原来的 `--input-selftest` 会往**当前前台窗口**打一个真实的 A（幽灵 a 的形态），
//   2026-12-01 整段删除，不留环境变量开关；要验链路用 `--input-script` + 测试宿主，
//   规则见 docs/test-injection-gate.md。

// MSVC 把 std::getenv 标成「不安全」（C4996，/W4 /WX 下直接失败）。本文件只用它读一个只读的
// 开关（NYCDESK_ALLOW_INJECT），读完立刻比较、不保存指针；换成 _dupenv_s 等于为一个环境变量
// 把平台分支塞进 CLI。抑制只在这一个 TU 生效（与 native/unlock_service/src/keyfile.cpp 同一处理）。
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/common/percentile.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/text.hpp"
#include "nycdesk/crypto/session_pin.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/candidate_reach.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/inject_gate.hpp"
#include "nycdesk/session/relay_grant.hpp"
#include "nycdesk/signaling/punch_source.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/net_local.hpp"
#include "nycdesk/transport/relay.hpp"

// 设备身份是平台无关契约（声明在 common/platform，实现在平台层）：
// Windows = CNG 容器，Linux = 本用户私有的 EC 密钥文件。主控端也要向信令服务
// 出示自己的身份，所以这条 include 不能只在 Windows 分支里。
#include "nycdesk/platform/device_identity.hpp"

namespace {

using nycdesk::Clock;
using nycdesk::MakeSpan;
using nycdesk::PercentileMs;
using nycdesk::Status;
using nycdesk::transport::Channel;
using nycdesk::transport::ChannelState;

// 自检/回放结束后等回声的时间：宿主没开 --echo-input 时也只会多等 1s。
constexpr std::uint32_t kEchoWaitMs = 1000;

// 与 InputPipeline 保持同一口径（common/input/input_pipeline.hpp 的 kAbsoluteNormScale）。
constexpr std::int32_t kAbsoluteNormScale = 10000;

struct InputMode {
  bool on_focus_lost{false};
  std::string script_path;
  // --text-script：按行回放 `session.text`（NDJSON，一行一条 Text JSON）。
  // 与 script_path 分开而不是复用：两条消息字段集完全不同，混在一个文件里
  // 就得靠猜"这一行是 Input 还是 Text"，一旦猜错就是把文本当输入注入。
  std::string text_script_path;
  // --display-id：目标屏（0 = 主屏，与协议 display_id 同口径）。显式给了才下发；
  // 不给时逐字节保持旧行为（所有输入带 display_id=0，宿主按主屏注入）。
  bool display_id_set{false};
  std::uint32_t display_id{0};
};

struct EchoTally {
  std::uint32_t received{};
  std::uint32_t undecodable{};
};

// --display-id 的取值校验（多屏）。
//
// 屏表是**唯一**的合法性依据（对端注册时上报，lookup_reply 原样回传）。不在表里的 id
// 一律报错退出：静默退回主屏会让用户以为切了屏，实际点在另一块屏上，而且没有任何提示。
// 主屏是 0 这个别名，任何表里都合法，不在这里判。
Status CheckDisplayId(const std::vector<nycdesk::protocol::Display>& displays, std::uint32_t id) {
  for (const nycdesk::protocol::Display& display : displays) {
    if (display.id == id) {
      return Status::Ok;
    }
  }
  std::fprintf(stderr, "client: --display-id %u 不在对端屏表里，拒绝连接。对端屏表：\n",
               static_cast<unsigned>(id));
  for (const nycdesk::protocol::Display& display : displays) {
    // 主屏判定用虚拟桌面原点：主屏的 rcMonitor 恒从 (0,0) 起。
    const bool primary = display.x == 0 && display.y == 0;
    std::fprintf(stderr, "  id=%u %ux%u @(%d,%d) scale=%.2f%s\n", static_cast<unsigned>(display.id),
                 static_cast<unsigned>(display.width), static_cast<unsigned>(display.height),
                 static_cast<int>(display.x), static_cast<int>(display.y),
                 static_cast<double>(display.scale), primary ? " (主屏)" : "");
  }
  std::fprintf(stderr, "  提示：display_id=0 表示主屏（与表内主屏项的 id 等价）。\n");
  return Status::InvalidArgument;
}

void PrintUsage() {
  std::printf(
      "用法: nycdesk_client [选项]\n"
      "  --host <addr>          主机地址（默认 127.0.0.1）\n"
      "  --port <port>          主机端口（必填）\n"
      "  --count <N>            发送并等回声 N 条（默认 1）\n"
      "  --timeout-ms <ms>      整轮超时（默认 15000）\n"
      "  --oversize             反证：发一条超上限消息，必须被本地拒收\n"
      "  --print-state          打印通道统计\n"
      "  --display-id <n>       目标显示器 ID（0 = 主屏，默认）。给了就写进每条输入，并\n"
      "                         发一条 session.start(display_id) 请宿主换采集目标；id 不在\n"
      "                         对端屏表里时直接报错，不静默退回主屏\n"
      "  --input-script <path>  按行回放 Input JSON（NDJSON，一行一条）\n"
      "  --text-script <path>   按行回放 Text JSON（session.text，NDJSON，一行一条）\n"
      "  --on-focus-lost        P1 CLI 无窗口：手动发送一条 ReleaseAll 消息\n"
      "  --code <配对码>        直连时与 host --require-code 做 SRP-6a 配对（6 或 8 位，A-Z、0-9）；\n"
      "                         配合 --via-signaling 时改为向信令服务 lookup\n"
      "  --via-signaling <addr:port> 先向信令服务查找（TLS 1.3 + SPKI pin）再连宿主\n"
      "  --tls-pin <64 hex>    信令服务证书 SPKI SHA-256（--via-signaling 时必填）\n"
      "  --via-relay           **强制**走中继：向信令申请中继授权，完全不尝试直连\n"
      "                         不给这一位时按候选自动判定：候选是私网地址、而本机不在那个\n"
      "                         网络里（例如手机在蜂窝网络上）就直接申请中继，不花时间拨直连；\n"
      "                         直连失败且服务器提供中继时会自动改走中继一次（日志\n"
      "                         transport_choice= / transport_fallback= 两行说明选了哪条路）\n"
      "  --relay-wait-ms <n>   等中继授权的预算（默认 20000）\n"
      "  --relay-reauth        断链后重新申请中继票并重连（默认关：断链即终态）\n"
      "  --relay-attempts <n>  --relay-reauth 时最多尝试几次（默认 4）\n"
      "  --stun <addr:port>    打洞用的 STUN（缺省：信令主机:3478 → 内置兜底；只在\n"
      "                         --via-signaling 下有效 —— 没有信令就没有 punch_offer 交换）\n"
      "  --identity-dir <dir>   设备身份密钥目录（默认 %%LOCALAPPDATA%%/NYCDesk/identity）\n"
      "  --peer-tls-pin <64 hex> 宿主会话证书 SPKI SHA-256（会话通道 TLS 1.3 的对端 pin；\n"
      "                         值与 host 启动时打印的 spki_pin= 相同）\n"
      "  --session-pin-store <file> 会话 pin 的本机记录（**仅**在 manifest 没给 session_pins 时\n"
      "                         才用它；manifest 有值时这条记录不参与判定，只在日志里报冲突）\n"
      "  --enroll-session-pin <64 hex> 显式登记会话 pin（首次部署用；已有记录只比对、不覆盖）\n"
      "  --insecure-plaintext  会话通道改为**明文 TCP**（仅开发/回环；会打印 session_tls=off）\n"
      "  --keyframe-selftest   证明「丢帧 → keyframe_request → 对端编码器强制 IDR」整条链\n"
      "                         （host 需同时加 --video --stimulus-bmp 与 --drop-video-frames <start>:<count>）\n"
      "  --frames <N>           收满 N 帧视频后打印 video_rx 并发 Bye 退出\n"
      "  --receive-sec <N>      按时长收视频（长稳用；0 = 不限，默认 0），到点打印 video_rx 退出\n"
      "  --stats-interval <sec> 每 N 秒打印一行 video_progress（长稳采样用；0 = 不打，默认 0）\n"
      "  --max-recv-kbps <kbps> 弱网复现：按这个速率读 socket（真回压；0 = 不限，默认 0）\n"
      "  --no-video-feedback    不发 video_feedback（模拟老客户端：被控端回落固定码率）\n"
      "  --camera               请求被控端打开摄像头（第二路流 stream_id=1）\n"
      "  --camera-id <id>       指定设备（不给 = 被控端选第一台）\n"
      "  --camera-size <WxH>    请求的尺寸（被控端按设备能力夹取），默认 640x480\n"
      "  --camera-fps <n>       请求帧率，默认 15\n"
      "  --camera-kbps <n>      请求码率，默认 800（被控端上限 4000）\n"
      "  --camera-frames <N>    收满 N 帧摄像头帧即收工（打印 camera_rx）\n"
      "  --save-camera-frame <path> 把第一帧摄像头画面写成 BMP（证明解码出了像素）\n"
      "  --save-frame <path>    把收到的第一帧写成 BMP\n"
      "  --save-frame-last      改为保存最后一帧（配合 --save-frame）\n"
      "  --reference-bmp <path> 与解码帧比较并打印 video_quality\n"
      "  --viewport-source <W>x<H>     采集帧尺寸（可视区归一化的基准；--viewport-rect 必填）\n"
      "  --viewport-rect <X,Y,W,H>     可视区矩形（采集帧像素，可重复给多个，按 repeat 轮循环）\n"
      "  --viewport-scale <倍数>       本端缩放倍数（1.0 = 1:1，默认 1.0）\n"
      "  --viewport-device-px <W>x<H>  可视区在本端设备上的像素尺寸（默认 = 矩形 × scale）\n"
      "  --viewport-repeat <N>         上面那组矩形循环几轮（默认 1）\n"
      "  --viewport-interval-ms <ms>   两次切换的间隔（默认 1000，最小 200）\n"
      "  --viewport-settle-ms <ms>     第一次切换前的预热（默认 1500；不足 3 帧不发）\n"
      "  --bitrate-kbps <kbps>        目标码率（只写进 viewport_probe 行；真正生效的码率由宿主\n"
      "                         --bitrate 决定，会话中的 session.config 不重配编码器）\n"
      "  --fps <fps>                  目标帧率（同上，由宿主 --fps 决定）\n"
      "                         视口模式对每次切换打印 viewport_sent / viewport_switch 两行：\n"
      "                         首帧延迟、本窗关键帧颗数、ack 的裁剪/输出与 1:1 判据都在后者。\n"
      "  --help                 显示本帮助\n");
}

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// 本机网段视图（候选"值得不值得拨"的输入）：枚举走 common 的 net_local.hpp，
// 与宿主侧 LocalIPv4Addresses 同一份实现（NYCD-146 之后不再有第二份 OS 调用）。
std::vector<nycdesk::net::LocalV4> LocalView() {
  std::vector<nycdesk::transport::LocalIpv4> found;
  (void)nycdesk::transport::EnumerateLocalIpv4(&found);
  std::vector<nycdesk::net::LocalV4> local;
  local.reserve(found.size());
  for (const nycdesk::transport::LocalIpv4& entry : found) {
    local.push_back(nycdesk::net::LocalV4{entry.addr, entry.prefix});
  }
  return local;
}

std::unique_ptr<Channel> DialChannel(const nycdesk::session::ClientConfig& config, Clock& clock) {
  const nycdesk::transport::Endpoint endpoint = config.endpoint;
  const std::uint32_t connect_timeout_ms = config.channel.connect_timeout_ms;
  const nycdesk::transport::SessionTlsConfig tls = config.tls;
  const nycdesk::transport::RelayEndpoint relay = config.relay;
  // 与 RunClient 共用同一个「直连或中继」入口：这里单独写一份的后果是输入模式
  // 忘了走中继（e2e 第一版就踩到了 —— 会话看起来通了，其实绕过了中继）。
  if (relay.configured()) {
    // 中继模式下不给 channel 重拨的机会：那张票已经用掉了，重拨只会得到一串 replay，
    // 把"该换票了"伪装成"网络抖动"（实测会连打 5 次 replay 再报连接失败）。
    // 断链 = Closed 返回调用方换票重来；建链阶段则交给共享的 DialSessionWithRefresh。
    auto live = std::make_shared<nycdesk::transport::RelayEndpoint>(relay);
    nycdesk::transport::Socket* over = nullptr;
    const Status relayed = nycdesk::transport::DialSessionWithRefresh(
        endpoint, live.get(), config.relay_refresh, config.relay_retry, tls, connect_timeout_ms, &over);
    if (!IsOk(relayed) || over == nullptr) {
      std::fprintf(stderr, "client: 中继建链失败（%s）\n", nycdesk::StatusName(relayed));
      return nullptr;
    }
    return nycdesk::transport::MakeConnectedChannel(std::unique_ptr<nycdesk::transport::Socket>(over),
                                                    config.channel, clock);
  }
  auto dial = [endpoint, connect_timeout_ms, tls, relay](nycdesk::transport::Socket** out) -> Status {
    return nycdesk::transport::DialSessionOrRelay(endpoint, relay, tls, connect_timeout_ms, out);
  };
  return nycdesk::transport::MakeMessageChannel(dial, config.channel, clock);
}

bool WaitOpen(Channel& channel, Clock& clock, std::uint32_t timeout_ms) {
  const std::uint64_t start_ms = NowMs(clock);
  while (NowMs(clock) - start_ms <= timeout_ms) {
    (void)channel.Tick(NowMs(clock));
    if (channel.state() == ChannelState::Open) {
      return true;
    }
    if (channel.state() == ChannelState::Closed) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

// Busy（发送队列满）是正常中间态：Tick 一拍再重试，与 RunClient 的处理一致。
bool SendEncoded(Channel& channel, Clock& clock, const std::string& encoded, std::uint32_t timeout_ms) {
  const std::uint64_t deadline_ms = NowMs(clock) + timeout_ms;
  while (NowMs(clock) <= deadline_ms) {
    const Status sent = channel.SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
    if (sent == Status::Busy) {
      (void)channel.Tick(NowMs(clock));
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    return IsOk(sent);
  }
  return false;
}

// 收完当前所有回声；print_echo 时逐条打印规范 JSON（这就是「实测回读」）。
//
// sent_at / rtt_ms 非空时顺便算通道往返：echo.seq 找回发出去的时刻，相减即得。
// 口径必须写清：这是「本端发出 Input → 收到宿主回显」的通道往返，宿主那一侧用的是
// **假后端**（--echo-only，不创建注入后端），所以它**不是**操作系统投递时延。
EchoTally DrainInputs(Channel& channel, Clock& clock, bool print_echo,
                      std::vector<nycdesk::protocol::Input>* collected,
                      const std::map<std::uint32_t, std::uint64_t>* sent_at = nullptr,
                      std::vector<std::uint32_t>* rtt_ms = nullptr) {
  EchoTally tally;
  std::vector<std::uint8_t> incoming;
  while (true) {
    const Status polled = channel.PollMessage(&incoming);
    if (!IsOk(polled)) {
      break;  // NotFound = 队列空；其他错误交给外层超时/关闭路径处理
    }
    const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());

    // host 会持续推送 session.input_stats（Q1）。必须先识别它，否则它会被当成
    // 「解码失败的 Input」计入 undecodable——那会让自检的 mismatches 断言假红，
    // 而真正的问题（注入被拒）反而被淹没在噪声里。
    //
    // 判别走 protocol::LooksLikeInputStats（与 PeerSession 同一份实现）。**不能**用
    // 「DecodeInputStats 成功」当判据：那条消息所有字段都刻意可选，`{}`、`session.bye`、
    // 带 kind 的 `session.input` 都会解码成功，从而把整条输入回显通道吞掉。
    nycdesk::protocol::InputStats stats{};
    if (nycdesk::protocol::LooksLikeInputStats(body) &&
        nycdesk::protocol::DecodeInputStats(body, &stats)) {
      std::printf(
          "{\"input_stats\":{\"applied\":%llu,\"dropped_stale\":%llu,\"rejected\":%llu,"
          "\"delivery_errors\":%llu,\"text_applied\":%llu,\"text_rejected\":%llu,"
          "\"release_all\":%llu}}\n",
          static_cast<unsigned long long>(stats.applied),
          static_cast<unsigned long long>(stats.dropped_stale),
          static_cast<unsigned long long>(stats.rejected),
          static_cast<unsigned long long>(stats.delivery_errors),
          static_cast<unsigned long long>(stats.text_applied),
          static_cast<unsigned long long>(stats.text_rejected),
          static_cast<unsigned long long>(stats.release_all_count));
      std::fflush(stdout);
      continue;
    }

    // 会话锁状态推送（schema_rev 13）走同一条 rx 队列，但它不是回声：计入 undecodable
    // 会让自检的 mismatches 断言假红，掩盖真正的问题。判别口径与统计/ack 一致。
    if (nycdesk::protocol::LooksLikeLockState(body)) {
      continue;
    }
    nycdesk::protocol::Input echo{};
    if (!nycdesk::protocol::DecodeInput(body, &echo)) {
      ++tally.undecodable;
      continue;
    }
    ++tally.received;
    if (sent_at != nullptr && rtt_ms != nullptr) {
      const auto it = sent_at->find(echo.seq);
      if (it != sent_at->end()) {
        const std::uint64_t now_us = clock.NowUs();
        rtt_ms->push_back(static_cast<std::uint32_t>(
            (now_us > it->second ? now_us - it->second : 0ull) / 1000ull));
      }
    }
    if (print_echo) {
      const std::string encoded = nycdesk::protocol::EncodeInput(echo);
      std::printf("{\"echo\":%s}\n", encoded.c_str());
    }
    if (collected != nullptr) {
      collected->push_back(echo);
    }
  }
  return tally;
}

void DrainFor(Channel& channel, Clock& clock, std::uint32_t duration_ms, bool print_echo,
              std::vector<nycdesk::protocol::Input>* collected, std::uint32_t* received,
              const std::map<std::uint32_t, std::uint64_t>* sent_at = nullptr,
              std::vector<std::uint32_t>* rtt_ms = nullptr) {
  const std::uint64_t start_ms = NowMs(clock);
  while (NowMs(clock) - start_ms < duration_ms) {
    (void)channel.Tick(NowMs(clock));
    const EchoTally tally = DrainInputs(channel, clock, print_echo, collected, sent_at, rtt_ms);
    *received += tally.received;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

Status ReplayScript(Channel& channel, Clock& clock, const nycdesk::session::ClientConfig& config,
                    const std::string& path, std::uint32_t* next_seq, const InputMode& mode) {
  // 用 std::ifstream 而不是 fopen：MSVC 在 /W4 /WX 下把 fopen 报成 C4996。
  std::ifstream file(path);
  if (!file) {
    std::fprintf(stderr, "input-script: 打不开 %s\n", path.c_str());
    return Status::NotFound;
  }

  std::uint32_t lines = 0;
  std::uint32_t sent = 0;
  std::uint32_t failed = 0;
  std::uint32_t echoed = 0;
  // 通道往返样本（毫秒）：key 是发出时刻，配对靠 echo.seq。
  std::map<std::uint32_t, std::uint64_t> sent_at;
  std::vector<std::uint32_t> rtt_ms;
  std::string line;
  while (std::getline(file, line)) {
    ++lines;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    std::size_t start = 0;
    while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
      ++start;
    }
    if (start == line.size() || line[start] == '#') {
      continue;  // 空行/注释行（夹具里允许写人读的注释）
    }

    nycdesk::protocol::Input message{};
    const Status decoded = nycdesk::protocol::DecodeInputEx(std::string_view(line).substr(start), &message);
    if (!IsOk(decoded)) {
      ++failed;
      std::fprintf(stderr, "input-script: 第 %u 行解码失败（%s）\n", lines, nycdesk::StatusName(decoded));
      continue;
    }
    // --display-id 显式指定时覆盖脚本里的取值：夹具是照着单屏写的，命令行里的选择才是
    // 这一次运行真正要打的那块屏。
    if (mode.display_id_set) {
      message.display_id = mode.display_id;
    }
    const std::string encoded = nycdesk::protocol::EncodeInput(message);
    sent_at[message.seq] = clock.NowUs();
    if (!SendEncoded(channel, clock, encoded, config.timeout_ms)) {
      ++failed;
      std::fprintf(stderr, "input-script: 第 %u 行发送失败\n", lines);
      break;
    }
    ++sent;
    *next_seq = message.seq + 1;
    (void)channel.Tick(NowMs(clock));
    echoed += DrainInputs(channel, clock, true, nullptr, &sent_at, &rtt_ms).received;
  }
  file.close();

  std::uint32_t drained = 0;
  DrainFor(channel, clock, kEchoWaitMs, true, nullptr, &drained, &sent_at, &rtt_ms);
  echoed += drained;

  // 往返口径：本端发出 Input → 收到宿主回显（宿主必须 --echo-input，且用 --echo-only
  // 的假后端，不碰真实桌面）。它量的是**通道**，不是操作系统投递时延。
  const std::uint32_t rtt_p50 = PercentileMs(rtt_ms, 50.0);
  const std::uint32_t rtt_p95 = PercentileMs(rtt_ms, 95.0);
  std::printf(
      "{\"input_script\":{\"lines\":%u,\"sent\":%u,\"failed\":%u,\"echoed\":%u,"
      "\"rtt_p50_ms\":%u,\"rtt_p95_ms\":%u,\"rtt_samples\":%llu}}\n",
      lines, sent, failed, echoed, rtt_p50, rtt_p95,
      static_cast<unsigned long long>(rtt_ms.size()));
  std::fflush(stdout);
  return failed == 0 ? Status::Ok : Status::InvalidArgument;
}

/**
 * 按行回放 `session.text`（NDJSON，一行一条 Text JSON）。
 *
 * 为什么要单独一个回放入口：`--input-script` 走 `DecodeInputEx`，而 `session.text`
 * 是**独立消息**（字段集完全不同：text/seq/replace_len，没有 kind），拿 Input 的解码器
 * 去解会直接失败。此前文本通道根本没有端到端验证的手段——host 侧有 `text_rx` 打印，
 * 但没有任何客户端能发出这条消息，所以 I1/I2/I3 只能算「单测过、链路未验」。
 *
 * seq 独立编号：`session.text.seq` 与 `session.input.seq` 是两个互不相干的单调序列。
 * 这里从 0 开始自增，故意不复用调用方传来的 input seq——共用会让文本把输入的 seq
 * 窗口推高，后续输入被判 stale 丢弃。
 */
Status ReplayTextScript(Channel& channel, Clock& clock,
                        const nycdesk::session::ClientConfig& config, const std::string& path) {
  std::ifstream file(path);
  if (!file) {
    std::fprintf(stderr, "text-script: 打不开 %s\n", path.c_str());
    return Status::NotFound;
  }

  std::uint32_t lines = 0;
  std::uint32_t sent = 0;
  std::uint32_t failed = 0;
  std::uint32_t next_seq = 0;
  std::string line;
  while (std::getline(file, line)) {
    ++lines;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    std::size_t start = 0;
    while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
      ++start;
    }
    if (start == line.size() || line[start] == '#') {
      continue;  // 空行/注释行
    }

    nycdesk::protocol::Text message{};
    const Status decoded =
        nycdesk::protocol::DecodeTextEx(std::string_view(line).substr(start), &message);
    if (!IsOk(decoded)) {
      ++failed;
      std::fprintf(stderr, "text-script: 第 %u 行解码失败（%s）\n", lines,
                   nycdesk::StatusName(decoded));
      continue;
    }
    // 夹具里可以不写 seq（写死反而难以插入用例）；缺省按出现顺序补一个单调值。
    if (message.seq == 0 && next_seq != 0) {
      message.seq = next_seq;
    }
    const std::string encoded = nycdesk::protocol::EncodeText(message);
    if (!SendEncoded(channel, clock, encoded, config.timeout_ms)) {
      ++failed;
      std::fprintf(stderr, "text-script: 第 %u 行发送失败\n", lines);
      break;
    }
    ++sent;
    next_seq = message.seq + 1;
    (void)channel.Tick(NowMs(clock));
  }
  file.close();

  // 必须 drain，即使文本通道本身没有回声。
  //
  // 为什么：host 每处理一条输入/文本就会推一条 session.input_stats（Q1）。client
  // 若不读，这些消息会堆在自己的**接收**缓冲里。此时 close() 会因为「接收缓冲还有
  // 未读数据」发 RST，把在途的后续文本连同 FIN 一起冲掉——实测表现是发 4 条只到了
  // 1 条，而且 client 自己还以为 sent=4 成功。这是个只在加了 stats 推送之后才暴露
  // 的回归，靠单测完全看不见。
  std::uint32_t drained = 0;
  DrainFor(channel, clock, kEchoWaitMs, false, nullptr, &drained);

  std::printf("{\"text_script\":{\"lines\":%u,\"sent\":%u,\"failed\":%u,\"drained\":%u}}\n", lines,
              sent, failed, drained);
  std::fflush(stdout);
  return failed == 0 ? Status::Ok : Status::InvalidArgument;
}

Status SendReleaseAll(Channel& channel, Clock& clock, const nycdesk::session::ClientConfig& config,
                      std::uint32_t seq) {
  nycdesk::protocol::Input message{};
  message.kind = nycdesk::protocol::InputKind::ReleaseAll;
  message.seq = seq;
  const std::string encoded = nycdesk::protocol::EncodeInput(message);
  if (!SendEncoded(channel, clock, encoded, config.timeout_ms)) {
    std::fprintf(stderr, "on-focus-lost: 发送 ReleaseAll 失败\n");
    return Status::IoError;
  }
  (void)channel.Tick(NowMs(clock));
  std::printf("{\"on_focus_lost\":\"sent\",\"seq\":%u}\n", seq);
  std::fflush(stdout);
  return Status::Ok;
}

// 会话收尾：Bye 必须带非空 code —— host 用「有 code/reason 字段」判别消息类型，
// `EncodeBye(Bye{})` 输出 `{}`，那种空对象 host 认不出来。
Status SendBye(Channel& channel, Clock& clock, const nycdesk::session::ClientConfig& config,
               const char* code) {
  nycdesk::protocol::Bye bye;
  bye.code = code;
  const std::string encoded = nycdesk::protocol::EncodeBye(bye);
  if (!SendEncoded(channel, clock, encoded, config.timeout_ms)) {
    std::fprintf(stderr, "client: 发送 Bye 失败\n");
    return Status::IoError;
  }
  // SendMessage 只是入队；Close 不会替你刷，必须一次 Tick 把发送缓冲写出去。
  (void)channel.Tick(NowMs(clock));
  return Status::Ok;
}

// 直连 + 可选 SRP：两条 CLI 模式（输入回放/关键帧自测）都要先做这一步。
// 抽出来的理由只有一条：SRP 的失败分支必须**两处一致**（打印 srp_failed 并关通道），
// 复制一份迟早会出现「一条模式在配对失败后继续发消息」。
Status ConnectAndPair(const nycdesk::session::ClientConfig& config, Channel& channel, Clock& clock) {
  if (!WaitOpen(channel, clock, config.timeout_ms)) {
    std::fprintf(stderr, "client: 连接超时或失败（%s:%u）\n", config.endpoint.host,
                 static_cast<unsigned>(config.endpoint.port));
    return Status::Timeout;
  }
  if (config.srp_code.empty()) {
    return Status::Ok;
  }
  const nycdesk::session::SrpOutcome outcome = nycdesk::session::RunClientHandshake(
      channel, clock, config.srp_code, nycdesk::session::kSrpTimeoutMs);
  if (outcome == nycdesk::session::SrpOutcome::NotRequired) {
    // 对端没要求配对：必须在 stdout 留一行。静默继续会让"这次会话没做认证"变得看不出来。
    std::printf("srp=not_required reason=host_business_frame_before_challenge\n");
    std::fflush(stdout);
    return Status::Ok;
  }
  if (outcome != nycdesk::session::SrpOutcome::Ok) {
    const char* code = outcome == nycdesk::session::SrpOutcome::Timeout ? "SRP_TIMEOUT" : "AUTH_FAILED";
    std::printf("srp_failed code=%s reason=%s\n", code, nycdesk::session::SrpOutcomeName(outcome));
    std::fflush(stdout);
    return outcome == nycdesk::session::SrpOutcome::Timeout ? Status::Timeout : Status::Internal;
  }
  std::printf("srp_ok method=%s group=%s role=client\n", nycdesk::session::kSrpMethod,
              nycdesk::session::kSrpGroup);
  std::fflush(stdout);
  return Status::Ok;
}

// --keyframe-selftest：证明「组帧器请求 → 线上 keyframe_request → 对端编码器强制 IDR」。
//
// 触发方式刻意是**真实丢帧**（host 侧 --drop-video-frames 跳过若干帧），而不是脚本直接
// 发一条请求：直接发只能证明编码器会听话，证明不了组帧器的判定被泵出来。本仓库吃过
// 一次「组帧器在正确判定、产物零调用者」的亏（PollKeyframeRequest 全仓无消费者），
// 所以这条自测把触发点钉在真实链路的丢帧上。
Status RunKeyframeSelftest(const nycdesk::session::ClientConfig& config) {
  nycdesk::SteadyClock clock;
  std::unique_ptr<Channel> channel = DialChannel(config, clock);
  if (channel == nullptr) {
    std::fprintf(stderr, "keyframe-selftest: 创建通道失败\n");
    return Status::Internal;
  }
  const Status connected = ConnectAndPair(config, *channel, clock);
  if (!IsOk(connected)) {
    channel->Close();
    return connected;
  }

  nycdesk::session::PeerSessionConfig session_config;
  session_config.local_role = nycdesk::protocol::Role::Client;
  session_config.auto_active = true;  // 与既有 smoke/CLI 同口径：不发 hello/start
  nycdesk::session::PeerSession session(*channel, clock, session_config);

  bool requested = false;
  std::uint32_t request_frame = 0;
  session.SetKeyframeSentHandler([&](const nycdesk::protocol::KeyframeRequest& request) {
    if (!requested) {
      requested = true;
      request_frame = request.frame_id;
      std::printf("keyframe_request_sent reason=%s frame_id=%u\n",
                  std::string(nycdesk::protocol::KeyframeReasonName(request.reason)).c_str(),
                  static_cast<unsigned>(request.frame_id));
      std::fflush(stdout);
    }
  });

  std::uint64_t frames = 0;
  std::uint64_t keyframes = 0;
  bool idr_seen = false;
  std::uint32_t idr_frame = 0;
  const std::uint64_t start_ms = NowMs(clock);
  while (NowMs(clock) - start_ms < config.timeout_ms) {
    (void)session.Pump();
    std::vector<std::uint8_t> assembled;
    nycdesk::protocol::MediaHeader header{};
    while (session.TakeFrame(nycdesk::session::kDirectionHostToClient, &assembled, &header)) {
      ++frames;
      const bool keyframe =
          (header.flags & static_cast<std::uint16_t>(
                             1u << static_cast<unsigned>(nycdesk::protocol::MediaFlags::Keyframe))) != 0;
      if (keyframe) {
        ++keyframes;
      }
      // 只认「请求之后到达的**新**关键帧」：请求本身的触发帧已经收过了，
      // 拿它当证据等于自己证明自己。
      if (requested && !idr_seen && keyframe && header.frame_id > request_frame) {
        idr_seen = true;
        idr_frame = header.frame_id;
        std::printf("keyframe_idr_rx frame_id=%u requested_frame=%u delta=%u\n",
                    static_cast<unsigned>(idr_frame), static_cast<unsigned>(request_frame),
                    static_cast<unsigned>(idr_frame - request_frame));
        std::fflush(stdout);
        break;
      }
    }
    if (idr_seen) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  const bool ok = requested && idr_seen;
  if (!requested) {
    std::fprintf(stderr,
                 "keyframe-selftest: 没有触发关键帧请求（host 需 --drop-video-frames <start>:<count> "
                 "制造整帧丢失）\n");
  }
  std::printf(
      "{\"keyframe_selftest\":{\"requested\":%s,\"request_frame\":%u,\"idr_frame\":%u,"
      "\"frames\":%llu,\"keyframes\":%llu,\"ok\":%s}}\n",
      requested ? "true" : "false", static_cast<unsigned>(request_frame),
      static_cast<unsigned>(idr_frame), static_cast<unsigned long long>(frames),
      static_cast<unsigned long long>(keyframes), ok ? "true" : "false");
  std::printf("keyframe_selftest ok:%s requested_frame=%u idr_frame=%u frames=%llu\n",
              ok ? "true" : "false", static_cast<unsigned>(request_frame),
              static_cast<unsigned>(idr_frame), static_cast<unsigned long long>(frames));
  std::fflush(stdout);

  const Status bye_status = SendBye(*channel, clock, config, "keyframe_done");
  channel->Close();
  if (!ok) {
    return Status::Internal;
  }
  return bye_status;
}

Status RunInputMode(const nycdesk::session::ClientConfig& config, const InputMode& mode) {
  nycdesk::SteadyClock clock;
  std::unique_ptr<Channel> channel = DialChannel(config, clock);
  if (channel == nullptr) {
    std::fprintf(stderr, "client: 创建通道失败\n");
    return Status::Internal;
  }
  const Status connected = ConnectAndPair(config, *channel, clock);
  if (!IsOk(connected)) {
    channel->Close();
    return connected;
  }

  std::uint32_t next_seq = 0;
  Status result = Status::Ok;
  // 切屏先于输入：只把 display_id 填进 session.input 不够 —— 被控端还在采原来那块屏，
  // 点击会落到一块**画面里看不见**的屏上。session.start 是协议里 display_id 的既定承载，
  // 被控端据此重建采集。
  if (mode.display_id_set) {
    nycdesk::protocol::Start start{};
    start.session_id = config.session_id.empty() ? "nycdesk-client" : config.session_id;
    start.role = nycdesk::protocol::Role::Client;
    start.profile = nycdesk::protocol::ProfileId::Office;
    start.display_id = mode.display_id;
    const std::string body = nycdesk::protocol::EncodeStart(start);
    if (!SendEncoded(*channel, clock, body, config.timeout_ms)) {
      std::fprintf(stderr, "client: 发送 session.start(display_id=%u) 失败\n",
                   static_cast<unsigned>(mode.display_id));
      channel->Close();
      return Status::IoError;
    }
    std::printf("display_request display_id=%u\n", static_cast<unsigned>(mode.display_id));
    std::fflush(stdout);
  }
  if (IsOk(result) && !mode.script_path.empty()) {
    result = ReplayScript(*channel, clock, config, mode.script_path, &next_seq, mode);
  }
  // 文本回放放在输入回放之后：真实交互里用户也是先移动鼠标/点击聚焦输入框，
  // 再打字。反过来会让文本注入落到还没聚焦的窗口上（被控端看到字符丢失）。
  if (IsOk(result) && !mode.text_script_path.empty()) {
    result = ReplayTextScript(*channel, clock, config, mode.text_script_path);
  }
  if (IsOk(result) && mode.on_focus_lost) {
    std::fprintf(stderr, "client: P1 CLI 无窗口，按 --on-focus-lost 手动发送 ReleaseAll\n");
    result = SendReleaseAll(*channel, clock, config, next_seq);
  }
  // 无论自检是否通过都发 Bye：让宿主立刻释放注入键并自然退出，而不是等 3s 看门狗。
  const Status bye_status = SendBye(*channel, clock, config, "input_done");
  channel->Close();
  if (!IsOk(result)) {
    return result;
  }
  return bye_status;
}

}  // namespace

int main(int argc, char** argv) {
  // 2026-11-30 事故后：客户端的输入/文本回放同样要过环境闸门（它会把输入发给一台
  // 真实宿主，而宿主可能在用户自己的机器上）。没有 NYCDESK_ALLOW_INJECT=1 就拒绝。
  const bool inject_env_ok = nycdesk::session::AllowInjectEnv();

  nycdesk::session::ClientConfig config;
  nycdesk::CopyTextTruncated(config.endpoint.host, sizeof(config.endpoint.host), "127.0.0.1");
  config.endpoint.port = 0;
  InputMode input_mode;
  bool keyframe_selftest = false;
  char signaling_host[64] = {0};
  std::uint16_t signaling_port = 0;
  std::string tls_pin;
  // W1.5：会话身份的下级来源（只在 manifest 没给 session_pins 时才读），
  // 以及显式登记入口。两者的优先级规则在 crypto::ChooseSessionPin 里写死。
  std::string session_pin_store;
  std::string enroll_session_pin;
  std::string pair_code;
  // --via-relay：拿到中继授权后经中继建会话（不直连候选地址）。
  bool via_relay = false;
  // 重新授权默认**关**：打开后断链会自动换票重连，代价是"一次会话的错误"会多花几次退避
  // 才浮出水面。默认关 = 既有行为逐字节不变（一次性会话、脚本断言都不受影响）。
  bool relay_reauth = false;
  std::uint32_t relay_attempts = 4;
  std::uint32_t relay_wait_ms = 20000;
  std::string identity_dir;
  // 打洞 STUN（NYCD-166）：缺省链见 BuildStunCandidates；只在 --via-signaling 下有效。
  char stun_host[64] = {0};
  std::uint16_t stun_port = 0;

  for (int index = 1; index < argc; ++index) {
    const char* flag = argv[index];
    if (std::strcmp(flag, "--help") == 0) {
      PrintUsage();
      return 0;
    }
    if (std::strcmp(flag, "--host") == 0 && index + 1 < argc) {
      nycdesk::CopyTextTruncated(config.endpoint.host, sizeof(config.endpoint.host), argv[++index]);
      continue;
    }
    if (std::strcmp(flag, "--port") == 0 && index + 1 < argc) {
      config.endpoint.port = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--count") == 0 && index + 1 < argc) {
      config.count = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--timeout-ms") == 0 && index + 1 < argc) {
      config.timeout_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--oversize") == 0) {
      config.oversize_probe = true;
      continue;
    }
    if (std::strcmp(flag, "--print-state") == 0) {
      config.print_state = true;
      continue;
    }
    if (std::strcmp(flag, "--display-id") == 0 && index + 1 < argc) {
      const char* text = argv[++index];
      char* end = nullptr;
      const unsigned long value = std::strtoul(text, &end, 10);
      if (end == text || *end != '\0' || value > 0xFFFFul) {
        std::fprintf(stderr, "--display-id 需要非负整数，收到: %s\n", text);
        return 2;
      }
      input_mode.display_id = static_cast<std::uint32_t>(value);
      input_mode.display_id_set = true;
      continue;
    }
    if (std::strcmp(flag, "--input-script") == 0 && index + 1 < argc) {
      input_mode.script_path = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--text-script") == 0 && index + 1 < argc) {
      input_mode.text_script_path = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--on-focus-lost") == 0) {
      input_mode.on_focus_lost = true;
      continue;
    }
    // --code 有两种用法：直连时是 SRP 配对码；配合 --via-signaling 时是 lookup 的输入。
    if (std::strcmp(flag, "--code") == 0 && index + 1 < argc) {
      // 规范化与判格式都在这里做一次：之后 lookup 与 SRP 用的是同一个值。
      // 打错了要当场说，而不是走到服务端拿一句 PAIR_CODE_INVALID、或走到 SRP 拿一句 AUTH_FAILED。
      pair_code = nycdesk::NormalizePairCode(argv[++index]);
      if (pair_code.empty()) {
        std::fprintf(stderr,
                     "client: --code 不是合法的配对码（6 或 8 位字母数字，A-Z、0-9；空格与连字符忽略）\n");
        return 2;
      }
      continue;
    }
    if (std::strcmp(flag, "--via-signaling") == 0 && index + 1 < argc) {
      const char* text = argv[++index];
      const char* colon = std::strrchr(text, ':');
      if (colon == nullptr || colon == text ||
          static_cast<std::size_t>(colon - text) >= sizeof(signaling_host)) {
        std::fprintf(stderr, "--via-signaling 需要 <addr:port>，收到: %s\n", text);
        return 2;
      }
      nycdesk::CopyTextTruncated(signaling_host, sizeof(signaling_host), std::string(text, colon - text).c_str());
      const long value = std::strtol(colon + 1, nullptr, 10);
      if (value <= 0 || value > 65535) {
        std::fprintf(stderr, "--via-signaling 端口非法: %s\n", text);
        return 2;
      }
      signaling_port = static_cast<std::uint16_t>(value);
      continue;
    }
    if (std::strcmp(flag, "--tls-pin") == 0 && index + 1 < argc) {
      tls_pin = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--via-relay") == 0) {
      via_relay = true;
      continue;
    }
    if (std::strcmp(flag, "--relay-reauth") == 0) {
      relay_reauth = true;
      continue;
    }
    if (std::strcmp(flag, "--relay-attempts") == 0 && index + 1 < argc) {
      relay_attempts = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      if (relay_attempts == 0) {
        std::fprintf(stderr, "--relay-attempts 必须 >= 1\n");
        return 2;
      }
      continue;
    }
    if (std::strcmp(flag, "--relay-wait-ms") == 0 && index + 1 < argc) {
      relay_wait_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--stun") == 0 && index + 1 < argc) {
      const std::string text = argv[++index];
      const std::size_t colon = text.find(':');
      const std::string host = colon == std::string::npos ? text : text.substr(0, colon);
      const unsigned long value =
          colon == std::string::npos ? 3478ul : std::strtoul(text.c_str() + colon + 1, nullptr, 10);
      if (host.empty() || value == 0 || value > 0xFFFFul) {
        std::fprintf(stderr, "--stun 需要 <addr:port>（端口 1..65535），收到: %s\n", text.c_str());
        return 2;
      }
      nycdesk::CopyTextTruncated(stun_host, sizeof(stun_host), host.c_str());
      stun_port = static_cast<std::uint16_t>(value);
      continue;
    }
    if (std::strcmp(flag, "--identity-dir") == 0 && index + 1 < argc) {
      identity_dir = argv[++index];
      // 空值必须报错，理由同 host：空串在身份模块里的语义是"用默认目录"。
      if (identity_dir.empty()) {
        std::fprintf(stderr, "--identity-dir 需要非空目录\n");
        return 2;
      }
      continue;
    }
    if (std::strcmp(flag, "--peer-tls-pin") == 0 && index + 1 < argc) {
      config.tls.peer_spki_pin_sha256_hex = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--session-pin-store") == 0 && index + 1 < argc) {
      session_pin_store = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--enroll-session-pin") == 0 && index + 1 < argc) {
      enroll_session_pin = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--insecure-plaintext") == 0) {
      config.tls.enabled = false;
      continue;
    }
    if (std::strcmp(flag, "--keyframe-selftest") == 0) {
      keyframe_selftest = true;
      continue;
    }
    if (std::strcmp(flag, "--frames") == 0 && index + 1 < argc) {
      config.frames = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--send-file") == 0 && index + 1 < argc) {
      config.send_file = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--recv-dir") == 0 && index + 1 < argc) {
      config.recv_dir = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--receive-sec") == 0 && index + 1 < argc) {
      config.receive_sec = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--no-video-feedback") == 0) {
      // 模拟老客户端：不发 video_feedback，被控端必须回落到固定码率。
      config.video_feedback = false;
      continue;
    }
    if (std::strcmp(flag, "--max-recv-kbps") == 0 && index + 1 < argc) {
      // 弱网复现：按这个速率读 socket（真回压，不是丢包模拟）。0 = 不限。
      config.max_recv_kbps = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--stats-interval") == 0 && index + 1 < argc) {
      config.stats_interval_sec = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    // ---- 摄像头（schema_rev 21 的第二路流）：CLI 一侧的验收入口 ----
    //
    // 为什么放在 CLI：ClientConfig 里这组字段本来就是为"证明画面真的出来了"准备的，
    // 但一直没有任何调用方设置它们 —— 于是 camera_start 这条链只有单测，没有端到端。
    if (std::strcmp(flag, "--camera") == 0) {
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--camera-id") == 0 && index + 1 < argc) {
      config.camera_id = argv[++index];
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--camera-size") == 0 && index + 1 < argc) {
      unsigned width = 0;
      unsigned height = 0;
      if (std::sscanf(argv[++index], "%ux%u", &width, &height) != 2 || width == 0 || height == 0) {
        std::fprintf(stderr, "client: --camera-size 需要 WxH\n");
        return 2;
      }
      config.camera_width = static_cast<std::uint16_t>(width);
      config.camera_height = static_cast<std::uint16_t>(height);
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--camera-fps") == 0 && index + 1 < argc) {
      config.camera_fps = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--camera-kbps") == 0 && index + 1 < argc) {
      config.camera_kbps = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--camera-frames") == 0 && index + 1 < argc) {
      config.camera_frames = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--save-camera-frame") == 0 && index + 1 < argc) {
      config.save_camera_frame = argv[++index];
      config.request_camera = true;
      continue;
    }
    if (std::strcmp(flag, "--save-frame") == 0 && index + 1 < argc) {
      config.save_frame = argv[++index];
      continue;
    }
    if (std::strcmp(flag, "--save-frame-last") == 0) {
      config.save_frame_last = true;
      continue;
    }
    if (std::strcmp(flag, "--reference-bmp") == 0 && index + 1 < argc) {
      config.reference_bmp = argv[++index];
      continue;
    }
    // ---- 可视区（schema_rev 22）----
    //
    // 这几条是「能发 session.viewport 的客户端」的最小参数集：源分辨率（归一化基准）、
    // 可视区矩形（采集帧像素）、本地缩放、目标码率/fps（写进测量行，由宿主实际执行）、
    // 重复次数（同一组矩形循环几轮）。故意用**像素**而不是归一化给用户填：
    // 归一化是 wire 口径，人手算 0.41666 只会错；转换在发送前一处完成。
    if (std::strcmp(flag, "--viewport-source") == 0 && index + 1 < argc) {
      unsigned width = 0;
      unsigned height = 0;
      if (std::sscanf(argv[index + 1], "%ux%u", &width, &height) != 2 || width < 16 ||
          height < 16 || width > 7680 || height > 4320) {
        std::fprintf(stderr, "--viewport-source 需要 <W>x<H>（16..7680 / 16..4320），收到: %s\n",
                     argv[index + 1]);
        return 2;
      }
      ++index;
      config.viewport.source_width = width;
      config.viewport.source_height = height;
      continue;
    }
    if (std::strcmp(flag, "--viewport-rect") == 0 && index + 1 < argc) {
      unsigned x = 0;
      unsigned y = 0;
      unsigned width = 0;
      unsigned height = 0;
      if (std::sscanf(argv[index + 1], "%u,%u,%u,%u", &x, &y, &width, &height) != 4 ||
          width < 2 || height < 2) {
        std::fprintf(stderr,
                     "--viewport-rect 需要 X,Y,W,H（采集帧像素，宽高 ≥2），收到: %s\n",
                     argv[index + 1]);
        return 2;
      }
      ++index;
      nycdesk::session::ViewportProbe::Rect rect{};
      rect.x = x;
      rect.y = y;
      rect.width = width;
      rect.height = height;
      config.viewport.rects.push_back(rect);
      config.viewport.enabled = true;
      continue;
    }
    if (std::strcmp(flag, "--viewport-scale") == 0 && index + 1 < argc) {
      const double scale = std::strtod(argv[++index], nullptr);
      if (!(scale > 0.0) || scale > 16.0) {
        std::fprintf(stderr, "--viewport-scale 需要 (0, 16] 之间的倍数，收到: %s\n", argv[index]);
        return 2;
      }
      config.viewport.scale = scale;
      continue;
    }
    if (std::strcmp(flag, "--viewport-device-px") == 0 && index + 1 < argc) {
      unsigned width = 0;
      unsigned height = 0;
      if (std::sscanf(argv[index + 1], "%ux%u", &width, &height) != 2 || width < 16 ||
          height < 16 || width > 7680 || height > 4320) {
        std::fprintf(stderr, "--viewport-device-px 需要 <W>x<H>（16..7680 / 16..4320），收到: %s\n",
                     argv[index + 1]);
        return 2;
      }
      ++index;
      config.viewport.device_px_width = width;
      config.viewport.device_px_height = height;
      continue;
    }
    if (std::strcmp(flag, "--viewport-repeat") == 0 && index + 1 < argc) {
      config.viewport.repeat =
          static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--viewport-interval-ms") == 0 && index + 1 < argc) {
      config.viewport.interval_ms =
          static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--viewport-settle-ms") == 0 && index + 1 < argc) {
      config.viewport.settle_ms =
          static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--bitrate-kbps") == 0 && index + 1 < argc) {
      config.viewport.bitrate_kbps =
          static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--fps") == 0 && index + 1 < argc) {
      config.viewport.fps = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    std::fprintf(stderr, "未知选项: %s（--help 看用法）\n", flag);
    return 2;
  }

  // 只要手上有码，本进程就是 SRP 客户端 —— **直连与信令同一条规则**（2026-11-30 P0）。
  //
  // 以前这里写着「走信令时配对码归 lookup 用」，于是信令路径永远不设 srp_code；而被控端
  // GUI 启动时**永远**带 --require-code，且 --require-code 与 --pair-code 取同一个值。
  // 结果就是「主控端 + 信令 + GUI 起的被控端」每次连都等满 10s、报 SRP_TIMEOUT
  // （Android 侧同一个病根，2026-11-30 16:14 的现场）。
  //
  // 宿主没开 --require-code 时不配对的前提是"对端先说了业务话"：RunClientHandshake 在
  // 收到业务帧而还没收到 auth_challenge 时返回 NotRequired，本进程据此继续会话并在
  // stdout 留一行 srp=not_required。一声不响仍然是 SRP_TIMEOUT。
  if (!pair_code.empty()) {
    config.srp_code = pair_code;
  }
  // 取一张中继票（首次建链与重新授权共用这一段）。
  //
  // 抽成 lambda 的理由不是省几行：两条各写一遍的握手路径，迟早出现"重连时忘了带 pub_key
  // 或忘了启动推送泵"这种只在断链后才暴露的问题。重新授权时与首次的唯一差别是
  // **不 lookup**（配对码一次性已消费）——device_id 与 session_id 都沿用第一次的。
  std::string target_device_id;
  // 对端屏表（多屏）：只有走信令 lookup 才拿得到（直连没有这一跳）。
  // known 与空表是两件事：known=false 表示「没问过」，空表表示「问了，对端没报（旧 host）」。
  std::vector<nycdesk::protocol::Display> remote_displays;
  bool remote_displays_known = false;
  // 这次会话想不想走中继：`--via-relay` 是**强制**（永不尝试直连），lookup 之后的
  // 可达性判定也可以把它置真（候选是私网地址、本机不在那个网络里）。
  bool relay_wanted = via_relay;
  // 服务端到底给没给出票：`RELAY_REQUIRED`（服务器没配中继）时必须能回落到直连，
  // 否则"没有中继的部署"会因为这条自动判定而变得连不上。
  bool relay_offered = false;
  // 服务器已经明确说过"我没有中继"：直连再失败时不要再申请一次（那只会再拿到同一个
  // RELAY_REQUIRED，把一次失败变成两次往返）。
  bool relay_refused = false;
  if (signaling_host[0] != '\0') {
    if (tls_pin.empty()) {
      std::fprintf(stderr, "client: --via-signaling 必须同时给 --tls-pin（TLS 1.3 SPKI pin）\n");
      return 2;
    }
    if (pair_code.empty()) {
      std::fprintf(stderr, "client: --via-signaling 需要 --code <配对码（6 或 8 位，A-Z、0-9）>\n");
      return 2;
    }
  }
  // 信令连接要活到会话结束（NYCD-166）：打洞端点交换（113/114）走的就是这条已经
  // 按 SPKI pin 校验过的连接，而 `punch_offer` 的转推也只从它这一条上收。以前它
  // 在 `obtain_relay_grant()` 末尾被 Close，于是主控端永远不可能提交 punch_offer。
  std::shared_ptr<nycdesk::signaling::Client> session_signaling;
  // 打洞时钟必须活到会话结束：打洞成功后的 UdpStreamSocket 持有对它的引用
  // （与宿主 main 同一条理由，NYCD-166 本机实测：局部 clock 会让会话一建立就 AV）。
  nycdesk::SteadyClock punch_clock;
  std::function<Status()> obtain_relay_grant = [&]() -> Status {
    // 重连/换票要一条新连接：旧 socket 在中继链路断掉时通常也已经半开，复用它是
    // 把"票过期"变成"信令卡住"。首次与重连只在"要不要重新 Dial"上不同。
    if (session_signaling == nullptr || !session_signaling->connected()) {
      session_signaling = std::make_shared<nycdesk::signaling::Client>();
    } else if (!target_device_id.empty()) {
      session_signaling->Close();
      session_signaling = std::make_shared<nycdesk::signaling::Client>();
    }
    nycdesk::signaling::Client& client = *session_signaling;
    const nycdesk::Status dialed =
        nycdesk::signaling::DialSignaling(&client, signaling_host, signaling_port, tls_pin, 5000);
    if (!nycdesk::IsOk(dialed)) {
      std::fprintf(stderr, "client: 连接信令服务失败（%s）\n", nycdesk::StatusName(dialed));
      return dialed;
    }
    // 中继授权是推送语义（105 由服务器推给会话两端），一请求一回复的读循环收不到它。
    // 泵一旦启动就是这条连接唯一的读者，之后所有 RPC 都改由泵分发回复。
    //
    // 以前只在 --via-relay 下启动。现在"要不要走中继"是 lookup 之后才判定的（候选是不是
    // 本机到不了的私网地址），所以泵必须无条件启动——否则自动判定选中中继时，票已经被
    // 服务器推过来了却没人收，表现成"服务器说发了、客户端说没收到"。
    {
      const nycdesk::Status pumped = client.StartPushPump();
      if (!nycdesk::IsOk(pumped)) {
        std::fprintf(stderr, "client: 信令入站泵启动失败（%s）\n", nycdesk::StatusName(pumped));
        return pumped;
      }
    }

    // 首次才 lookup：配对码是一次性的，重新授权时它已经被消费掉了。
    // device_id 在这里拿到一次，之后的重连都用它 + 同一个 session_id。
    if (target_device_id.empty()) {
      nycdesk::protocol::SignalingLookup lookup{};
      lookup.code = pair_code;
      nycdesk::protocol::SignalingLookupReply reply{};
      const nycdesk::Status looked_up = client.Lookup(lookup, &reply);
      if (!nycdesk::IsOk(looked_up)) {
        // 反证路径：错误配对码在服务器侧就是 signaling.error/code=PAIR_CODE_INVALID。
        std::fprintf(stderr, "pairing_failed code=%s message=%s status=%s\n", client.last_error().code.c_str(),
                     client.last_error().message.c_str(), nycdesk::StatusName(looked_up));
        return looked_up;
      }

      // 候选选择：两层（NYCD-146 竞速 + NYCD-145 可达性）。
      //
      // NYCD-146 的竞速解决的是"多条候选里先拨哪条"：并行拨，同网段优先、公网/中继错开
      // 300ms，先连上的赢。它解决不了"一条候选都不值得拨"——跨网络时那批私网候选拨了白拨，
      // 竞速只会把 4 秒预算耗在一条注定失败的路上，而这 4 秒里客户端连中继票都没申请过
      // （2026-12-04 现场：`failed to connect to /192.168.110.228 … after 6000ms`）。
      //
      // 所以先答**列表级**的问题（纯函数，`session/candidate_reach.hpp`）：
      //   * 至少有一条值得拨 → 交给竞速（可达性判据与竞速共用 net/candidate_race.hpp）；
      //   * 一条都不值得 → 一次都不拨，直接申请中继；中继不可用时再由壳回落到直连
      //     （`relay_unavailable … fallback=direct`）。
      //
      // `--via-relay` 是强制中继：那时判定不生效（用户点名要走中继），候选只作兜底。
      std::string candidate_addr;
      std::uint16_t candidate_port = 0;
      const nycdesk::protocol::Candidate* best = nullptr;
      for (const nycdesk::protocol::Candidate& candidate : reply.candidates) {
        if (candidate.addr.empty() || candidate.port == 0) {
          continue;
        }
        if (best == nullptr || candidate.priority > best->priority) {
          best = &candidate;
        }
      }
      if (best == nullptr) {
        std::fprintf(stderr, "pairing_failed code=NO_CANDIDATE device=%s\n",
                     reply.device.device_id.c_str());
        return Status::NotFound;
      }
      if (via_relay) {
        // 中继路径不竞速：中继地址由服务器下发，候选在这条路径上只是 endpoint 的兜底值。
        candidate_addr = best->addr;
        candidate_port = best->port;
      } else {
        // 本机网段视图：候选"是不是同一个网络"只能由本机回答（net_local.hpp 的实现是 OS 调用）。
        const std::vector<nycdesk::net::LocalV4> local = LocalView();
        const std::size_t dialable =
            nycdesk::session::DialableCandidateCount(reply.candidates, local);
        relay_wanted =
            nycdesk::session::ChooseDirectAttempt(reply.candidates, local) ==
            nycdesk::session::DirectChoice::kPreferRelay;
        std::string local_text;
        for (const nycdesk::net::LocalV4& entry : local) {
          if (!local_text.empty()) {
            local_text += ",";
          }
          local_text += entry.addr;
        }
        std::printf("transport_choice=%s candidates=%u dialable=%u local=%s\n",
                    relay_wanted ? "relay" : "direct",
                    static_cast<unsigned>(reply.candidates.size()),
                    static_cast<unsigned>(dialable),
                    local_text.empty() ? "-" : local_text.c_str());
        std::fflush(stdout);
        if (relay_wanted) {
          // 候选留作 endpoint 的兜底值：中继票到手后真正拨的是中继地址。
          candidate_addr = best->addr;
          candidate_port = best->port;
        } else {
          // 竞速只拨 TCP（TLS 与身份校验在赢家上做一次，理由见 candidate_race.hpp）。
          const std::unique_ptr<nycdesk::net::CandidateDialer> race_dialer =
              nycdesk::net::CreateTransportDialer();
          const nycdesk::net::RaceResult raced = nycdesk::net::RaceCandidates(
              reply.candidates, local, nycdesk::net::RaceOptions{}, race_dialer.get());
          for (const std::string& line : raced.trace) {
            std::printf("candidate_race %s\n", line.c_str());
          }
          if (!raced.connected()) {
            std::printf("candidate_race failed status=%s elapsed_ms=%llu\n",
                        nycdesk::StatusName(raced.status),
                        static_cast<unsigned long long>(raced.elapsed_ms));
            std::fflush(stdout);
            std::fprintf(stderr, "client: %s\n", raced.message.c_str());
            return IsOk(raced.status) ? Status::NotFound : raced.status;
          }
          std::printf("candidate_race winner=%s:%u kind=%s elapsed_ms=%llu\n",
                      raced.winner.addr.c_str(), static_cast<unsigned>(raced.winner.port),
                      raced.winner.kind.c_str(),
                      static_cast<unsigned long long>(raced.elapsed_ms));
          candidate_addr = raced.winner.addr;
          candidate_port = raced.winner.port;
          // 竞速只验 TCP 可达性；这条 socket 在这里关掉，真正的会话由 RunClient 重新拨号
          // 并做 TLS（身份校验只做一次，也不占用竞速的切片预算）。
        }
      }
      nycdesk::CopyTextTruncated(config.endpoint.host, sizeof(config.endpoint.host),
                                 candidate_addr.c_str());
      config.endpoint.port = candidate_port;
      std::printf("pairing_ok pair_code=%s device_id=%s candidate=%s:%u tls=%s\n", pair_code.c_str(),
                  reply.device.device_id.c_str(), config.endpoint.host,
                  static_cast<unsigned>(config.endpoint.port), client.tls_version().c_str());
      std::fflush(stdout);
      nycdesk::log::Event paired("signaling.paired");
      paired.Role("client")
          .Transport("tls")
          .TlsVersion(client.tls_version())
          .Count("port", config.endpoint.port);
      nycdesk::log::EventSink(std::cout).Write(paired);
      target_device_id = reply.device.device_id;
      // 会话身份（schema_rev 15）：被控端在 register 时上报了它自己会话证书的 SPKI pin，
      // 服务器在 lookup_reply 里原样回传。这里在**任何本地来源之前**用它——它是本次配对
      // 的目标身份，而 store 里可能是上一台机器/上一次换证书之前的记录。
      // 前提：这一跳走的是已按 CA pin 校验的信令 TLS 通道（`options.spki_pin_sha256_hex`），
      // 所以「传过来的时候没被改」成立；但信令服务器本身可以替换它——这是服务器可信模型。
      if (!reply.device.session_pin.empty()) {
        config.tls.peer_spki_pin_sha256_hex = reply.device.session_pin;
        std::fprintf(stderr, "client: session_pin_source=lookup device=%s\n",
                     reply.device.device_id.c_str());
      }
      remote_displays = reply.device.displays;
      remote_displays_known = true;
      if (!remote_displays.empty()) {
        std::printf("displays reported=%u\n", static_cast<unsigned>(remote_displays.size()));
        std::fflush(stdout);
      }
    }

    // 设备身份（P2.1，主控端）：与 host 同一套 CNG ECDSA P-256 + DPAPI 当前用户作用域存储。
    //
    // 为什么主控端要先 register：服务端的 TOFU 判定在 registry/peer.go ——「connect 带 pub_key
    // ⟹ 同一条连接上已注册的设备公钥必须逐字节相同」，未注册的请求方带公钥一律 AUTH_FAILED。
    // 所以想让绑定真的生效，主控端必须先把自己的公钥登记到这条信令连接上；不做这一步就只能
    // 继续发不带 pub_key 的老报文（服务端按「不做 TOFU 绑定」处理）。
    //
    // 顺序刻意是 lookup → register → connect：register 会新建一条设备记录（TTL 很短，约 9s
    // 无心跳即被清理），把它压在 connect 之前可以把「注册记录过期」这个窗口压到最小。
    nycdesk::platform::HandshakeIdentity identity =
        nycdesk::platform::LoadHandshakeIdentity(identity_dir);

    bool identity_bound = false;
    if (!identity.public_key_spki.empty()) {
      nycdesk::protocol::SignalingRegister self{};
      self.device_id =
          nycdesk::platform::DeviceIdFromFingerprint("nycdesk-viewer", identity.fingerprint_hex);
      self.pub_key = identity.public_key_spki;
      nycdesk::protocol::SignalingRegisterReply self_reply{};
      const nycdesk::Status registered = client.Register(self, &self_reply);
      if (nycdesk::IsOk(registered)) {
        identity_bound = true;
        std::printf("identity=ready fingerprint=%s binding=registered\n",
                    nycdesk::platform::ShortFingerprint(identity.fingerprint_hex).c_str());
      } else {
        // 注册失败不能让整条会话失败：主控端的老路径本来就是「不带 pub_key」。
        // 但必须说清为什么没绑上，否则日志里看不出「这次会话没有身份绑定」。
        identity.error = "主控端注册失败：" + client.last_error().code;
        std::fprintf(stderr,
                     "client: 设备身份已就位但注册被拒（code=%s），本次 connect 不带 pub_key，"
                     "服务端不做 TOFU 绑定\n",
                     client.last_error().code.c_str());
      }
    } else {
      std::fprintf(stderr, "client: 设备身份不可用（%s），本次 connect 不带 pub_key\n",
                   identity.error.c_str());
    }
    if (!identity_bound) {
      std::printf("identity=unavailable\n");
    }

    // connect 只是把「这次会话选择了哪个设备」记到服务器；真正的会话仍是下面直连的那条 TCP。
    nycdesk::protocol::SignalingConnect connect{};
    if (config.session_id.empty()) {
      config.session_id = "nycdesk-sess-" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    connect.session_id = config.session_id;
    connect.device_id = target_device_id;
    if (identity_bound) {
      connect.pub_key = identity.public_key_spki;
    }
    nycdesk::protocol::SignalingConnectReply connect_reply{};
    if (!nycdesk::IsOk(client.Connect(connect, &connect_reply))) {
      // 设计稿 §4：TOFU 不匹配一律拒绝，**不静默重置**。这里据此给出可执行的处理办法：
      // 让用户重新配对拿新码，而不是重试——重试只会一直失败。
      // schema_rev 9 起服务端发的是独立错误码 IDENTITY_CHANGED；rev 8 的服务端只能发
      // AUTH_FAILED + 文案标记。两个都认，否则升级服务端会让这段提示凭空失效。
      const bool auth_failed =
          client.last_error().code == "AUTH_FAILED" || client.last_error().code == "IDENTITY_CHANGED";
      const bool identity_changed =
          identity_bound && auth_failed &&
          client.last_error().message.find("IDENTITY_CHANGED") != std::string::npos;
      if (identity_changed) {
        std::fprintf(stderr,
                     "client: 设备身份已变更（IDENTITY_CHANGED），本次会话被拒。\n"
                     "client: 处理办法：让被控端重新启动以取得新的配对码，再用 --code 重新配对；"
                     "本机身份未改动，不需要清空任何文件。\n");
        std::printf("identity_changed server_fingerprint_unverified=true\n");
      } else {
        std::fprintf(stderr, "client: signaling.connect 失败（code=%s），继续直连\n",
                     client.last_error().code.c_str());
      }
    } else {
      std::printf("signaling_connect session=%s\n", connect_reply.session_id.c_str());
      std::fflush(stdout);
    }
    if (relay_wanted) {
      nycdesk::protocol::SignalingRelay request{};
      request.session_id = connect.session_id;
      nycdesk::protocol::SignalingRelay grant{};
      const nycdesk::Status asked = client.RequestRelay(request, &grant, relay_wait_ms);
      if (!nycdesk::IsOk(asked)) {
        const std::string code = client.last_error().code;
        // 自动模式下"服务器没配中继"是一个部署事实，不是故障：回落到直连，并**说出来**。
        // 显式 --via-relay 仍然当场失败——用户点名要走中继时，静默改走直连等于骗他。
        const bool server_has_no_relay = code == "RELAY_REQUIRED" || code == "VERSION_UNSUPPORTED";
        const bool fallback_allowed = !via_relay && (server_has_no_relay || asked == Status::Timeout);
        if (fallback_allowed) {
          std::printf("relay_unavailable code=%s fallback=direct\n",
                      code.empty() ? nycdesk::StatusName(asked) : code.c_str());
          std::fflush(stdout);
          relay_wanted = false;
          relay_refused = server_has_no_relay;
        } else {
          std::fprintf(stderr, "client: 申请中继授权失败（%s code=%s）\n", nycdesk::StatusName(asked),
                       code.c_str());
          return asked;
        }
      } else {
        std::string grant_error;
        const Status applied =
            nycdesk::session::ApplyAndLogRelayGrant(grant, &config.relay, "viewer", &grant_error);
        if (!IsOk(applied)) {
          std::fprintf(stderr, "client: %s\n", grant_error.c_str());
          return applied;
        }
        relay_offered = true;
      }
    }
    // 这里**不** Close：打洞端点交换与 punch_offer 转推都还走这条连接（NYCD-166）。
    return Status::Ok;
  };

  if (signaling_host[0] != '\0') {
    const Status granted = obtain_relay_grant();
    if (!IsOk(granted)) {
      return 1;
    }
  }

  // 第三路：UDP 打洞（NYCD-166）。158 §8 第 4 条的遗留：主控端壳从来没给
  // `ClientConfig::udp_punch` 填过东西，于是真实会话里一个 `punch_offer` 都没提交，
  // 宿主整份日志零 `p2p_path=`。端点交换走**同一条已按 SPKI pin 校验**的信令连接
  // （它也是 punch_offer 转推的唯一读者）；失败带 reason 回来，下面的直连/中继一行不改。
  auto configure_udp_punch = [&]() {
    config.udp_punch = nullptr;
    if (session_signaling == nullptr || !session_signaling->connected() ||
        config.session_id.empty()) {
      return;
    }
    std::vector<nycdesk::transport::UdpAddress> configured_stun;
    if (stun_host[0] != '\0') {
      nycdesk::transport::UdpAddress target{};
      std::snprintf(target.host, sizeof(target.host), "%s", stun_host);
      target.port = stun_port != 0 ? stun_port : 3478;
      configured_stun.push_back(target);
    }
    const std::vector<nycdesk::transport::UdpAddress> stun_candidates =
        nycdesk::session::BuildStunCandidates(configured_stun, signaling_host);
    std::string self_local_host;
    const std::vector<nycdesk::net::LocalV4> local = LocalView();
    if (!local.empty()) {
      self_local_host = local.front().addr;
    }
    nycdesk::signaling::ClientPunchOptions punch_options;
    punch_options.session_id = config.session_id;
    // 每次会话一条新票：服务端对重复提交是覆盖语义，换票才能把"这一轮"与上一轮分开。
    punch_options.ticket = static_cast<std::uint64_t>(
                               std::chrono::steady_clock::now().time_since_epoch().count()) |
                           1ull;
    punch_options.stun_candidates = stun_candidates;
    punch_options.self_local_host = self_local_host;
    config.udp_punch = nycdesk::signaling::MakeClientPunchSource(
        session_signaling.get(), punch_options, punch_clock);
  };

  if (config.endpoint.port == 0 && !config.relay.configured()) {
    std::fprintf(stderr, "--port 必填（宿主启动时打印 port=<N>）\n");
    return 2;
  }
  // --display-id 的校验必须发生在**连上宿主之前**：连上才发现 id 不存在，第一批点击
  // 已经可能发出去了；而且这时退出对用户是「连上了又断」，比一开始就拒绝更难理解。
  // 输入/文本回放的环境闸门（2026-11-30 事故后）：这三条模式都会把 Input 发给一台
  // 真实宿主，而宿主往往就是用户正在用的这台机器。没有显式授权就当场拒绝，不做"先连上
  // 再说"——一条迟到的输入落进别人的窗口，比一条被拒绝的命令贵得多。
  if ((!input_mode.script_path.empty() || !input_mode.text_script_path.empty()) &&
      !inject_env_ok) {
    std::fprintf(stderr,
                 "client: 输入/文本回放需要 NYCDESK_ALLOW_INJECT=1（环境闸门），已拒绝\n");
    return 2;
  }

  if (input_mode.display_id_set && input_mode.display_id != 0) {
    if (!remote_displays_known) {
      // 直连没有 lookup 这一跳，屏表无从校验。这里**不**替用户改成主屏（那正是要避免的
      // 静默顶替），也不拒绝：用户显式点名的那块屏，被控端会自己校验并在切不过去时
      // 回 CAPTURE_FAILED。把「没校验过」这件事说出来就够了。
      std::fprintf(stderr,
                   "client: 警告：直连模式拿不到对端屏表，--display-id %u 未经校验；"
                   "切不过去时被控端会回 CAPTURE_FAILED。\n",
                   static_cast<unsigned>(input_mode.display_id));
    } else if (remote_displays.empty()) {
      std::fprintf(stderr,
                   "client: --display-id %u 无法校验：对端未上报屏表（旧版被控端按单屏处理），"
                   "只能选 0（主屏）。\n",
                   static_cast<unsigned>(input_mode.display_id));
      return 2;
    } else {
      const Status display_ok = CheckDisplayId(remote_displays, input_mode.display_id);
      if (!IsOk(display_ok)) {
        return 2;
      }
    }
  }
  // 视频路径同样要切屏（收帧模式下输入不走 RunInputMode，START 由会话线程发）。
  // 待发标志在连接建立后的第一拍就被取走，所以「先发 START 再发第一条输入」的顺序仍然成立。
  if (input_mode.display_id_set) {
    config.display_target = std::make_shared<nycdesk::session::DisplayTarget>(input_mode.display_id);
    config.display_target->Set(input_mode.display_id);
  }
  if (via_relay && signaling_host[0] == '\0') {
    // 中继票据由信令服务签发：没有信令就没有授权，"直接连中继"这种组合不存在。
    std::fprintf(stderr, "client: --via-relay 必须同时给 --via-signaling\n");
    return 2;
  }
  if (via_relay && relay_reauth) {
    // 建链阶段的刷新：拨号就失败时不必等一整轮会话失败再重来。
    // 运行期断链的刷新在下面 run_session 的外层循环里（那里要重跑整条会话）。
    config.relay_refresh = [&obtain_relay_grant, &config](nycdesk::transport::RelayEndpoint* target) -> Status {
      const Status regranted = obtain_relay_grant();
      if (IsOk(regranted) && target != nullptr) {
        // 刷新写的是 config.relay；拨号用的是 dial 里那份副本，所以必须同步过去，
        // 否则"换到了新票却没拿新票去拨"——表现和中继拒绝一模一样。
        *target = config.relay;
      }
      return regranted;
    };
    config.relay_retry.max_attempts = relay_attempts;
  }
  // 会话身份取值：manifest/命令行给的 pin 是权威；没有时才看本机记录（pin_store）。
  // 显式登记优先于拨号：`--enroll-session-pin` 是运维动作，登记完通常还要连着验证一次。
  if (!enroll_session_pin.empty()) {
    bool matched = false;
    bool first_use = false;
    const nycdesk::Status status = nycdesk::crypto::RecordSessionPin(
        session_pin_store, enroll_session_pin, &matched, &first_use);
    if (!nycdesk::IsOk(status)) {
      std::fprintf(stderr, "client: --enroll-session-pin 登记失败：%s（会话 pin 记录路径 %s）\n",
                   nycdesk::StatusName(status), session_pin_store.c_str());
      return 2;
    }
    // 已有记录且不一致：报错而不是覆盖（后来者不能改写先前的身份）。
    if (!matched) {
      std::fprintf(stderr,
                   "client: 本机已登记过另一个会话 pin，拒绝覆盖（先删除 %s 再重新登记）\n",
                   session_pin_store.c_str());
      return 2;
    }
    std::fprintf(stderr, "client: session_pin_enrolled first_use=%d store=%s\n", first_use ? 1 : 0,
                 session_pin_store.c_str());
  }

  if (config.tls.peer_spki_pin_sha256_hex.empty() && config.tls.enabled) {
    // manifest 没给（命令行也没给）→ 只允许用本机记录；没有就明确失败。
    std::vector<std::string> manifest_pins;
    nycdesk::crypto::SessionPinDecision decision;
    const nycdesk::Status status =
        nycdesk::crypto::ChooseSessionPin(manifest_pins, session_pin_store, &decision);
    if (nycdesk::IsOk(status)) {
      // 取第一条（记录只有一个值；manifest 的空集合不会走到这里）。
      config.tls.peer_spki_pin_sha256_hex = decision.pins.front();
      std::fprintf(stderr, "client: session_pin_source=store store=%s\n", session_pin_store.c_str());
    } else if (!enroll_session_pin.empty()) {
      // 刚登记完但还没重新读取？上面已经写过盘，正常不会走到这里；真走到就是 IO 问题。
      std::fprintf(stderr, "client: 会话 pin 记录不可用：%s\n", nycdesk::StatusName(status));
      return 2;
    } else {
      std::fprintf(stderr,
                   "client: 没有会话身份（manifest 的 session_pins 为空，且本机没有记录）：%s\n"
                   "        会话通道需要对端 pin 才建立 TLS——用 --peer-tls-pin 或显式\n"
                   "        --session-pin-store/--enroll-session-pin 登记，绝不静默退回明文。\n",
                   nycdesk::StatusName(status));
      return 2;
    }
  }

  // 会话通道默认 TLS：没有 pin 就没有对端身份，宁可起不来也不静默退回明文。
  const std::string_view tls_error = nycdesk::transport::SessionTlsConfigError(config.tls);
  if (!tls_error.empty()) {
    std::fprintf(stderr, "client: %.*s\n", static_cast<int>(tls_error.size()), tls_error.data());
    return 2;
  }

  const bool input_requested = !input_mode.script_path.empty() ||
                               !input_mode.text_script_path.empty() || input_mode.on_focus_lost;
  if (keyframe_selftest && input_requested) {
    std::fprintf(stderr, "--keyframe-selftest 与输入回放/自检模式不能同时使用\n");
    return 2;
  }
  // 可视区模式：校验与预算。
  //
  // 为什么在这里（连接之前）就把非法参数拒掉：一次错误的矩形在线上表现为"宿主裁到了
  // 另一块"，事后只能靠 ack 里的 crop_* 反推，而那时候测量数字已经采到了。
  if (config.viewport.enabled) {
    if (keyframe_selftest || input_requested) {
      std::fprintf(stderr, "--viewport-* 与 --keyframe-selftest/输入回放不能同时使用\n");
      return 2;
    }
    if (config.viewport.source_width == 0 || config.viewport.source_height == 0) {
      std::fprintf(stderr, "--viewport-rect 需要配合 --viewport-source <W>x<H>（采集帧尺寸）\n");
      return 2;
    }
    if (config.viewport.repeat == 0) {
      config.viewport.repeat = 1;
    }
    if (config.viewport.interval_ms < 200) {
      std::fprintf(stderr, "--viewport-interval-ms 至少 200（一窗要装得下至少一个 GOP 片段）\n");
      return 2;
    }
    for (const nycdesk::session::ViewportProbe::Rect& rect : config.viewport.rects) {
      if (rect.x + rect.width > config.viewport.source_width ||
          rect.y + rect.height > config.viewport.source_height) {
        std::fprintf(stderr,
                     "--viewport-rect %u,%u,%u,%u 越界（源 %ux%u）；"
                     "矩形必须在采集帧之内，宿主会按越界反推，测到的就不是你填的那一块\n",
                     static_cast<unsigned>(rect.x), static_cast<unsigned>(rect.y),
                     static_cast<unsigned>(rect.width), static_cast<unsigned>(rect.height),
                     static_cast<unsigned>(config.viewport.source_width),
                     static_cast<unsigned>(config.viewport.source_height));
        return 2;
      }
    }
    // 视口模式是「收视频」的一种：给它一个够长的预算，别让 --receive-sec 的默认 0
    // 落到 timeout_ms 那条更短的预算上（一次完整测量 = 预热 + N 轮 + 收尾观察）。
    const std::uint64_t budget_ms = static_cast<std::uint64_t>(config.viewport.settle_ms) +
                                    static_cast<std::uint64_t>(config.viewport.repeat) *
                                        static_cast<std::uint64_t>(config.viewport.interval_ms) +
                                    3000ull;
    config.receive_sec = static_cast<std::uint32_t>((budget_ms + 999ull) / 1000ull);
  }
  auto run_session = [&]() -> Status {
    configure_udp_punch();
    return keyframe_selftest ? RunKeyframeSelftest(config)
                             : (input_requested ? RunInputMode(config, input_mode)
                                                : nycdesk::session::RunClient(config));
  };
  Status status = run_session();
  // 自动回落（2026-12-04，NYCD-145）：这次是**直连**、失败了、错误是链路层的（不是 pin、
  // 不是身份、不是票据），而且服务端愿意给中继票 → 换中继再跑一次。
  //
  // 为什么需要它：上面的可达性判定是启发式的（按 /24 判"同一网段"）。判成"直连值得试"
  // 但其实到不了的情形（/16 大内网、被控端端口被防火墙拦掉）不该让用户彻底连不上——
  // 那正是中继存在的理由。只重试一次，且只用白名单（IsRelayRetryable）：安全错误必须
  // 当场停下（NYCD-34：重试循环会把 TLS_PIN_MISMATCH 洗成"连接超时"）。
  if (!IsOk(status) && !via_relay && !relay_offered && !relay_refused && config.relay.host[0] == '\0' &&
      signaling_host[0] != '\0' && nycdesk::transport::IsRelayRetryable(status)) {
    std::printf("transport_fallback=relay reason=%s\n", nycdesk::StatusName(status));
    std::fflush(stdout);
    relay_wanted = true;
    const Status regranted = obtain_relay_grant();
    if (IsOk(regranted) && config.relay.configured()) {
      relay_offered = true;
      status = run_session();
    } else {
      std::printf("transport_fallback=failed reason=%s\n", nycdesk::StatusName(regranted));
      std::fflush(stdout);
    }
  }
  // 重新授权：中继模式下会话断了就换票重来（一次完整会话，不是透明续传 —— 旧连接在中继侧
  // 已经随它作废，续传是做不到的，所以断链点之前的进度会丢，这里如实重放）。
  //
  // 两条边界都要有：次数上限防"无限重连"，总预算防"每次都快失败所以永远到不了次数上限"。
  // 重试只认白名单（IsRelayRetryable）：pin 不匹配、票据被拒这类安全错误必须当场停下，
  // 让它进入重试循环就会变成用户看到的"连接超时"（NYCD-34）。
  std::uint32_t attempt = 1;
  nycdesk::transport::RelayRetryPolicy retry{};
  retry.max_attempts = relay_attempts;
  const auto retry_started = std::chrono::steady_clock::now();
  std::uint32_t backoff_ms = retry.base_backoff_ms;
  while (via_relay && relay_reauth && !IsOk(status) && nycdesk::transport::IsRelayRetryable(status)) {
    if (attempt >= retry.max_attempts || config.session_id.empty()) {
      break;
    }
    const auto elapsed = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - retry_started)
            .count());
    if (elapsed >= retry.total_budget_ms) {
      break;
    }
    std::printf("relay_reauth role=viewer attempt=%u status=%s waiting_ms=%u\n", attempt,
                nycdesk::StatusName(status), backoff_ms);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
    backoff_ms = backoff_ms * 2 > retry.max_backoff_ms ? retry.max_backoff_ms : backoff_ms * 2;
    ++attempt;
    const Status regranted = obtain_relay_grant();
    if (!IsOk(regranted)) {
      std::printf("relay_reauth=failed role=viewer attempts=%u reason=regrant_failed\n", attempt);
      std::fflush(stdout);
      status = regranted;
      break;
    }
    status = run_session();
  }
  if (attempt > 1) {
    std::printf("relay_reauth role=viewer attempts=%u status=%s\n", attempt, nycdesk::StatusName(status));
    std::fflush(stdout);
  }
  return nycdesk::IsOk(status) ? 0 : 1;
}
