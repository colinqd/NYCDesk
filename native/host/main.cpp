// 被控端薄壳（P1-3）。**只解析 flag 并调用 RunHost**，不含任何业务判断。
//
// 为什么薄：宿主是长期驻留进程，逻辑一旦写在 main() 里就不可测、不可复用。
// 会话/传输的全部行为都在 common 的 runner + channel 里（那些有单测），
// 这里只做「命令行 → 配置结构体」的翻译，坏了也只是参数错。
// 唯一例外：走信令时要把「对外公布的候选地址」和「监听地址」分开决策，
// 否则默认 127.0.0.1 会被登记成 candidate.addr，手机主控连回自己。

// Winsock2 必须在任何 windows.h 之前；这里只用到 socket/connect/getsockname，
// 库由 win_media 目标已有的 ws2_32 提供，不需要引入新的链接依赖。
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mutex>
#elif defined(__linux__) || defined(__APPLE__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "lan_address.hpp"
#include "nycdesk/common/display_wire.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/platform/display.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

constexpr const char* kSignalingHelp =
    "  --via-signaling <addr:port> 先向信令服务注册（TLS 1.3 + SPKI pin）再监听\n"
    "  --tls-pin <64 hex>    信令服务证书 SPKI SHA-256（--via-signaling 时必填）\n";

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
      "  --require-code <6 位配对码> 会话前强制 SRP-6a 配对（客户端须给 --code）\n"
      "  --print-state          每轮打印通道状态（诊断用）\n"
      "  --video                开启视频发送（捕获或激励图 → 编码 → 分片发送）\n"
      "  --fps <N>              视频帧率（默认 30）\n"
      "  --bitrate <kbps>       目标码率（默认 8000）\n"
      "  --frames <N>           发满 N 帧停发并打印 video_tx（0 = 不限，默认 0）\n"
      "  --stimulus-bmp <path>  用一张 BMP 作为每帧内容（不需要真实桌面捕获）\n"
      "  --display <id>         捕获显示器编号（默认 0）\n"
      "  --capture <wgc|dxgi|gdi> 强制捕获后端（默认按阶梯选 wgc）\n"
      "  --print-caps           探测并打印本机编码能力（QueryCaps）后退出（不监听）\n"
      "  --drop-video-frames <start>:<count> 故障注入：跳过这些帧不发送（配合 client --keyframe-selftest）\n"
      "  --advertise <addr>     登记到信令服务的候选地址（默认自动探测 LAN IPv4；显式给 127.0.0.1 即回环自测）\n"
      "  --via-signaling <addr:port> 先向信令服务注册（TLS 1.3 + SPKI pin）再监听\n"
      "  --tls-pin <64 hex>    信令服务证书 SPKI SHA-256（--via-signaling 时必填）\n"
      "  --tls-cert-pfx <path> 会话通道的服务端身份（PKCS#12；默认在本进程内生成一次性自签证书）\n"
      "  --tls-cert-password <pw> PKCS#12 口令（默认空）\n"
      "  --tls-client-pin <64 hex> 要求客户端出示证书并 pin 住它的 SPKI（双向认证；默认不要客户端证书）\n"
      "  --insecure-plaintext  会话通道**明文 TCP**（仅开发/回环；启动时打印 session_tls=off 并告警）\n"
      "  --help                 显示本帮助\n");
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
  return false;
}

// 探测「内核会用它回公网」的那张网卡的本机 IPv4。UDP connect 只查路由表、
// 不会真的发包，因此离线也能拿到 LAN IP；拿不到时返回空列表，由纯决策逻辑兜底。
std::vector<std::string> ProbeLocalIPv4() {
  std::vector<std::string> found;
#if defined(_WIN32)
  static std::once_flag once;
  static bool ready = false;
  std::call_once(once, [] {
    WSADATA data{};
    ready = (::WSAStartup(MAKEWORD(2, 2), &data) == 0);
  });
  if (!ready) {
    return found;
  }
  const SOCKET fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd == INVALID_SOCKET) {
    return found;
  }
  sockaddr_in remote{};
  remote.sin_family = AF_INET;
  remote.sin_port = htons(9);
  remote.sin_addr.s_addr = htonl(0xC0000201u);  // 192.0.2.1 TEST-NET-1
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) == 0) {
    sockaddr_in local{};
    int length = static_cast<int>(sizeof(local));
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
      char text[INET_ADDRSTRLEN]{};
      if (::inet_ntop(AF_INET, &local.sin_addr, text, sizeof(text)) != nullptr) {
        found.emplace_back(text);
      }
    }
  }
  ::closesocket(fd);
#else
  const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    return found;
  }
  sockaddr_in remote{};
  remote.sin_family = AF_INET;
  remote.sin_port = htons(9);
  remote.sin_addr.s_addr = htonl(0xC0000201u);  // 192.0.2.1 TEST-NET-1
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) == 0) {
    sockaddr_in local{};
    socklen_t length = sizeof(local);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
      char text[INET_ADDRSTRLEN]{};
      if (::inet_ntop(AF_INET, &local.sin_addr, text, sizeof(text)) != nullptr) {
        found.emplace_back(text);
      }
    }
  }
  ::close(fd);
#endif
  return found;
}

}  // namespace

int main(int argc, char** argv) {
  nycdesk::session::HostConfig config;
  char signaling_host[64] = {0};
  std::uint16_t signaling_port = 0;
  std::string tls_pin;
  nycdesk::transport::TlsServerIdentityOptions session_identity_options;
  bool insecure_plaintext = false;
  char advertise_addr[64] = {0};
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
      config.require_code = argv[++index];
      if (config.require_code.empty()) {
        std::fprintf(stderr, "--require-code 不能为空\n");
        return 2;
      }
      continue;
    }
    if (is("--print-state")) {
      continue;  // 状态行由 runner 的统计输出覆盖（P1-9 接结构化日志）
    }
    if (is("--video")) {
      config.video = true;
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
    if (is("--fps") && has_value) {
      config.video_fps = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--bitrate") && has_value) {
      config.video_bitrate_kbps = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--frames") && has_value) {
      config.video_frames = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--stimulus-bmp") && has_value) {
      config.stimulus_bmp = argv[++index];
      continue;
    }
    if (is("--display") && has_value) {
      config.display_id = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (is("--capture") && has_value) {
      if (!ParseCapture(argv[++index], &config.capture_preferred)) {
        std::fprintf(stderr, "--capture 只接受 wgc|dxgi|gdi，收到: %s\n", argv[index]);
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
    if (is("--tls-cert-pfx") && has_value) {
      session_identity_options.pfx_path = argv[++index];
      continue;
    }
    if (is("--tls-cert-password") && has_value) {
      session_identity_options.pfx_password = argv[++index];
      continue;
    }
    if (is("--tls-client-pin") && has_value) {
      session_identity_options.require_client_pin_sha256_hex = argv[++index];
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

  // 走信令时把「监听地址」与「对外公布地址」分开决策。纯逻辑在 lan_address.hpp
  // （可单测），这里只负责喂入本机探测到的 IPv4；显式 --advertise 优先。
  nycdesk::host::CandidateAddressPlan address_plan;
  if (signaling_host[0] != '\0') {
    address_plan = nycdesk::host::PlanCandidateAddress(config.bind_addr, advertise_addr,
                                                       ProbeLocalIPv4());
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

  // 会话通道的 TLS 身份（默认开）。
  //
  // 身份默认是**本进程内一次性自签证书**：开发与自动化只需要"链路加密 + pin 对得上"，
  // 部署身份由 --tls-cert-pfx 指定（运维签发，私钥不进仓库、也不由本进程生成）。
  // `session_tls=` banner 由 RunHost 打印在 `port=` **之后**（几个冒烟脚本按"第一行是 port="
  // 解析端口，banner 插在前面会让它们误报"没有 port= 行"）。
  std::unique_ptr<nycdesk::transport::TlsServerIdentity> session_identity;
  if (insecure_plaintext) {
    if (!session_identity_options.require_client_pin_sha256_hex.empty()) {
      std::fprintf(stderr, "host: --tls-client-pin 与 --insecure-plaintext 互斥（明文没有身份可验）\n");
      return 2;
    }
  } else {
    nycdesk::transport::TlsServerIdentity* raw_identity = nullptr;
    const nycdesk::Status identity_status =
        nycdesk::transport::CreateTlsServerIdentity(session_identity_options, &raw_identity);
    if (!nycdesk::IsOk(identity_status) || raw_identity == nullptr) {
      std::fprintf(stderr, "host: 会话 TLS 身份创建失败（%s）\n", nycdesk::StatusName(identity_status));
      return 1;
    }
    session_identity.reset(raw_identity);
    config.tls_identity = session_identity.get();
  }

  // 注入后端只能从平台层拿：common 没有「通用实现」，也没有 CreateInputBackend。
  // --echo-only 时**不创建**引擎，从进程层面就保证不会注入。
  // 例外：--video 且没有 --stimulus-bmp 时必须捕获，即使 echo-only 也要建引擎。
  const bool need_capture = config.video && config.stimulus_bmp.empty();
  // --print-caps 只是问能力：它不需要注入，也不需要捕获，但必须建引擎（QueryCaps 在引擎上）。
  const bool need_engine = !config.echo_only || need_capture || config.print_caps;
  std::unique_ptr<nycdesk::media::MediaEngine> engine;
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
    if (!config.echo_only) {
      config.input = &engine->input();
    }
    if (need_capture) {
      config.capture = &engine->capture();
    }
    // 能力真值随会话配置下传：会话层（common）用它判定 CONFIG 请求，
    // 平台层只负责探测（F31：报真值，查不到就报 0/false，不猜）。
    config.encoder_caps = engine->QueryCaps();
    config.encoder_caps_known = true;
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

  // E7：走信令服务时，先把「我在这里监听」登记到信令服务，再启动原有监听循环。
  // 信令连接只负责 register/heartbeat；会话本身仍是 RunHost 建立的那**同一条** TCP。
  std::unique_ptr<nycdesk::signaling::Client> signaling;
  std::atomic<bool> heartbeat_stop{false};
  std::thread heartbeat;
  if (signaling_host[0] != '\0') {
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

    signaling = std::make_unique<nycdesk::signaling::Client>();
    nycdesk::signaling::DialOptions options{};
    options.host = signaling_host;
    options.port = signaling_port;
    options.spki_pin_sha256_hex = tls_pin;
    options.timeout_ms = 5000;
    const nycdesk::Status dialed = signaling->Dial(options);
    if (!nycdesk::IsOk(dialed)) {
      std::fprintf(stderr, "host: 连接信令服务失败（%s）\n", nycdesk::StatusName(dialed));
      return 1;
    }

    nycdesk::protocol::SignalingRegister request{};
    request.device_id =
        "nycdesk-host-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    // 占位串，**不是设备公钥**：仓库里没有任何设备身份密钥对的生成路径（产品代码里
    // BCryptGenerateKeyPair / EVP_PKEY_keygen / GenerateKeyPair 零命中），devcert 用的是
    // 传输层 TLS 证书密钥，不是设备身份。这是全仓库唯一往 pub_key 写值的地方，
    // 所以 F17「客户端携带 pub_key」卡在这一环：拿字面量顶上等于把 TOFU 降级成固定字符串比对。
    // 真实密钥落地后替换本行，register / connect 两侧才谈得上一致。
    const char kPublicKey[] = "nycdesk-dev";
    request.pub_key.assign(kPublicKey, kPublicKey + sizeof(kPublicKey) - 1);
    nycdesk::protocol::Candidate candidate{};
    // 候选地址必须是客户端可达的地址。默认监听 127.0.0.1 时若原样登记，手机会连回
    // 自己；address_plan 已优先选 LAN IPv4（显式 --advertise 仍可强制回环自测）。
    const char* const candidate_addr = address_plan.candidate_addr.c_str();
    candidate.addr = candidate_addr;
    candidate.port = config.port;
    candidate.proto = "tcp";
    candidate.kind = "host";
    candidate.priority = 100;
    request.candidates.push_back(candidate);
    request.capabilities = {"input", "video"};
    request.profile = "office";
    // 屏表（schema_rev 6）：主控端要靠它决定「往哪块屏注入」，也是 display_id 的取值依据。
    // 枚举失败（无桌面）时留空表，协议里「缺省 = 单屏」的语义仍然成立。
    request.displays = nycdesk::ToProtocolDisplays(nycdesk::platform::EnumerateDisplays());

    nycdesk::protocol::SignalingRegisterReply reply{};
    const nycdesk::Status registered = signaling->Register(request, &reply);
    if (!nycdesk::IsOk(registered)) {
      std::fprintf(stderr, "host: 注册信令失败（%s code=%s）\n", nycdesk::StatusName(registered),
                   signaling->last_error().code.c_str());
      return 1;
    }
    std::printf("pair_code=%s device_id=%s candidate=%s:%u signaling=%s:%u tls=%s\n",
                reply.pair_code.c_str(), reply.device_id.c_str(), candidate_addr,
                static_cast<unsigned>(config.port), signaling_host, static_cast<unsigned>(signaling_port),
                signaling->tls_version().c_str());
    std::fflush(stdout);
    nycdesk::log::Event registered_event("signaling.registered");
    registered_event.Role("host")
        .Transport("tls")
        .TlsVersion(signaling->tls_version())
        .Count("port", config.port);
    nycdesk::log::EventSink(std::cout).Write(registered_event);

    // 注册记录的 TTL 很短（服务器 ~9s 无心跳即清除）。心跳跑在独立线程，
    // 与 RunHost 的阻塞循环并行；一旦 RPC 失败就停，不假装还在线。
    heartbeat = std::thread([&signaling, &heartbeat_stop] {
      std::uint64_t nonce = 1;
      while (!heartbeat_stop.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        if (heartbeat_stop.load()) {
          break;
        }
        nycdesk::protocol::SignalingPingReply ping_reply{};
        if (!nycdesk::IsOk(signaling->Ping(nonce++, &ping_reply))) {
          std::fprintf(stderr, "host: 信令心跳失败，停止心跳\n");
          break;
        }
      }
    });
  }

  const nycdesk::Status status = nycdesk::session::RunHost(config);
  heartbeat_stop.store(true);
  if (heartbeat.joinable()) {
    heartbeat.join();
  }
  if (signaling != nullptr) {
    signaling->Close();
  }
  if (!nycdesk::IsOk(status)) {
    std::fprintf(stderr, "host: 退出（%s）\n", nycdesk::StatusName(status));
    return 1;
  }
  return 0;
}
