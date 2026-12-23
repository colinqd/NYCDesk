// 长驻会话循环（`--serve`）：监听只开一次，每条会话结束后回到同一条 listener。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一段只做「开监听 + 预热 + 循环调 RunHost」，
// 与会话本体（RunHost）没有共享状态，单独成 TU 之后 host_runner.cpp 只剩会话本体。

#include "nycdesk/session/host_runner.hpp"

#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

#include "host_runner_internal.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace session {

using transport::Listener;

Status RunHostServe(const HostConfig& config, bool serve, std::uint32_t backoff_max_ms) {
  if (!serve) {
    // 一次性宿主：跑完就退（既有行为，退出码由调用方读）。
    return RunHost(config);
  }
  const Status start = ValidateHostStart(config);
  if (!IsOk(start)) {
    return start;
  }
  // ---- 冷启动预热：**在监听之前**把第一次 MFT 激活的驱动成本走掉 ----
  //
  // 现场（pid 10208）：14:59:58.05 打印 `port=7812`，14:59:59.58 capture ready，之后
  // 6.05 秒空白，直到 15:00:05.62 才 `encoder_pick`。这段时间端口已经在内核 backlog 里
  // 接受 TCP，但没有线程做 TLS 握手 —— 客户端 2 秒就报 "Read timed out"，
  // 那条连接直到 15:00:05.729 才被 accept，然后 `tls: 服务端握手读记录失败`。
  // 第一次 Open 的成本（DLL 加载、MFT 枚举、软件编码器初始化；异步 MFT 被拒之前还有
  // 6 秒级的 NVIDIA ActivateObject）挪到 listen 之前，端口对外可用时宿主已经能接会话了。
  // 发生在"启动完成前"的失败连接比"看起来在监听却不说话"便宜得多（前者客户端立刻知道
  // 重试，后者是 2 秒超时）。
  if (config.video) {
    media::EncoderConfig warm = MakeHostEncoderConfig(config, 1920, 1080);
    media::VideoEncoder* warm_encoder = nullptr;
    const Status warm_status = media::CreateVideoEncoder(warm, &warm_encoder);
    const bool warm_ok = warm_encoder != nullptr;
    if (warm_encoder != nullptr) {
      warm_encoder->Shutdown();
      delete warm_encoder;
    }
    std::printf("host_warmup video=1 encoder=%s status=%s\n", warm_ok ? "ok" : "none",
                StatusName(warm_status));
    std::fflush(stdout);
  }

  Listener* listener = nullptr;
  Status status = transport::OpenListener(config.bind_addr, config.port, &listener);
  if (!IsOk(status) || listener == nullptr) {
    std::fprintf(stderr, "host: 监听 %s:%u 失败（%s）\n", config.bind_addr,
                 static_cast<unsigned>(config.port), StatusName(status));
    return IsOk(status) ? Status::Internal : status;
  }
  std::unique_ptr<Listener> owned_listener(listener);
  // 会话配置是**拷贝**：listener 只在这条循环里有效，不能把它写回调用方的 config
  // （否则调用方复制一份配置就等于持有一个已经销毁的指针）。
  HostConfig session_config = config;
  session_config.listener = listener;
  PrintListenBanner(session_config, *listener);

  // 文件通道服务与会话监听同一条纪律：端口只开一次、跨会话复用（NYCD-202 的同一条教训）。
  // 每场会话重开一次会在会话之间留下一段"端口关着"的窗口，而主控端拿到令牌后是立刻拨的。
  FileChannelServer file_server;
  if (config.allow_file_transfer && config.file_channel && config.file_channel_server == nullptr) {
    FileChannelServerConfig file_config;
    file_config.bind_addr = config.bind_addr;
    file_config.port = config.file_port;
    file_config.tls_identity = config.tls_identity;
    file_config.max_bytes = config.file_max_bytes;
    file_config.journal_path = config.file_channel_journal;
    if (IsOk(file_server.Open(file_config))) {
      session_config.file_channel_server = &file_server;
      std::printf("file_port=%u\n", static_cast<unsigned>(file_server.port()));
      std::fflush(stdout);
    } else {
      // 如实降级：文件端口绑不上（被占/被策略拦）时功能退回会话内文件族，
      // 而不是让整场会话不可用。这一行是"为什么没有独立通道"的唯一证据。
      std::printf("file_port=0 reason=listen_failed\n");
      std::fflush(stdout);
    }
  }

  // 退避只限制"多快再取一条连接"，不再让端口消失 —— 端口关掉的那 200ms 正是
  // 「已信任地址再连必失败」的窗口（见 header 的 RunHostServe 注释）。
  std::uint32_t backoff_ms = 200;
  std::uint32_t session_index = 0;
  while (true) {
    status = RunHost(session_config);
    ++session_index;
    if (config.stop_requested != nullptr && config.stop_requested->load()) {
      // 外部要求停不是失败：停之前那一场会话哪怕以错误收尾，进程的退出码也该是 0。
      status = Status::Ok;
      break;
    }
    std::printf("serve_session_end index=%u status=%s\n", session_index, StatusName(status));
    std::fflush(stdout);
    if (IsOk(status)) {
      backoff_ms = 200;
      continue;
    }
    std::fprintf(stderr, "host: 会话以 %s 结束，%ums 后重新等会话（长驻模式）\n",
                 StatusName(status), backoff_ms);
    std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
    backoff_ms = backoff_ms * 2 > backoff_max_ms ? backoff_max_ms : backoff_ms * 2;
    status = Status::Ok;  // 重试本身不算失败
  }
  return status;
}

}  // namespace session
}  // namespace nycdesk
