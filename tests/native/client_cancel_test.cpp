// 常驻会话的取消检查点（NYCD-396）：nycdesk_disconnect 置位 cancel 之后，不限时的
// RunVideoClient 必须自己退出并走 Bye/关通道收尾。
//
// 为什么这条用例值得单独一套：commit 1982270ed 把常驻会话的 receive_sec 改成
// kUnlimitedReceiveSec（不限时）之后，主循环没有任何取消检查点 —— 用户点「断开」，
// worker 线程里的 RunClient 永不返回，下一次连接恒报 ALREADY_RUNNING（会话线程已在运行），
// 旧 TCP 连接也不关，被控端认为旧会话还活着 → 重连被拒 BUSY。
//
// 红的方式：把 RunVideoClient 主循环顶部的 cancel 检查删掉，本用例在 3s 判据上红
// （对端 3s 后关 socket 兜底，不会挂死整轮）。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "encoder_stub.hpp"
#include "host_log_line.hpp"
#include "mini_test.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/receive_budget.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::Status;

}  // namespace

TEST(client_cancel_ends_unlimited_session_and_closes_channel) {
  nycdesk::transport::Socket* dialed = nullptr;
  nycdesk::transport::Socket* peer = nullptr;
  const bool paired = nycdesk::test::LoopbackSocketPair(&dialed, &peer);
  if (!paired || dialed == nullptr || peer == nullptr) {
    CHECK(paired);
    return;
  }

  std::atomic<bool> cancel{false};
  nycdesk::session::ClientConfig client = nycdesk::test::MakeLoopbackClientConfig(&dialed);
  client.receive_sec = nycdesk::session::kUnlimitedReceiveSec;
  client.cancel = &cancel;

  std::atomic<bool> finished{false};
  Status ran = Status::Internal;
  nycdesk::test::SetStubDecoderAvailable(true);
  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("client-cancel"));
  std::thread runner([&]() {
    ran = nycdesk::session::RunClient(client);
    finished.store(true);
  });

  // 先证明会话真的在跑（不限时的循环不会自己结束），再置取消。
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  const bool running_before_cancel = !finished.load();
  const auto cancel_at = std::chrono::steady_clock::now();
  cancel.store(true);
  for (int i = 0; i < 300 && !finished.load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const bool stopped = finished.load();
  const long long cancel_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                            cancel_at)
          .count();
  if (!stopped) {
    // 兜底：关对端让循环因通道 Closed 退出，避免用例挂死整轮。
    peer->Close();
  }
  runner.join();
  nycdesk::test::SetStubDecoderAvailable(false);

  // 收尾必须真的发了 Bye 并关通道：对端读到 Bye 之后是 EOF（IoError）。
  peer->SetTimeout(2000, 2000);
  std::string received;
  bool eof = false;
  for (int i = 0; i < 20 && !eof; ++i) {
    char buffer[512];
    std::size_t got = 0;
    const Status read = peer->Recv(buffer, sizeof(buffer), &got);
    if (read == Status::Ok && got > 0) {
      received.append(buffer, got);
      continue;
    }
    if (read == Status::IoError) {
      eof = true;
    }
  }
  peer->Close();
  delete peer;
  delete dialed;
  const std::string log = capture.Read();
  std::printf("    cancel_ms=%lld running=%d stopped=%d ran=%s eof=%d received=%zu\n", cancel_ms,
              running_before_cancel ? 1 : 0, stopped ? 1 : 0, nycdesk::StatusName(ran), eof ? 1 : 0,
              received.size());
  CHECK(running_before_cancel);
  CHECK(stopped);
  CHECK(cancel_ms < 3000);
  CHECK(ran == Status::Ok);
  CHECK(received.find("video_done") != std::string::npos);
  CHECK(eof);
  CHECK(nycdesk::test::HasLine(log, "session.done"));
}
