// 跨机复制双向补齐（v1.28）的 FFI 端到端验收：真 host + 真 DLL + 真磁盘。
//
// 为什么必须跨进程、走真 FFI：target_dir 上传与 file_get 下载各经过一条独立文件通道，
// 桩住任何一头都会把「协议字段有没有真的落到对端目录」变成「我桩的值等于我桩的值」。
// 判据是两边文件的 SHA-256 逐字节相等，不是「事件说成功了」。
//
// 覆盖四段：本机 → 被控端指定目录（1 KB 改名 + 10 MB 根目录）、被控端 → 本机
// （1 KB + 10 MB）。每段都等 FILE_RESULT 的终态，再读盘算哈希。

#include "nycdesk_ffi.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "byte_pattern.hpp"
#include "check.hpp"
#include "ffi_host_proc.hpp"
#include "file_io.hpp"
#include "nycdesk/crypto/sha2.hpp"

namespace {

using nycdesk::test_support::Check;
using nycdesk::test_support::Finish;
using nycdesk_ffi_test::HostProc;
using nycdesk_ffi_test::HostSandboxDirectory;
using nycdesk_ffi_test::ReportHostStartFailure;
using nycdesk_ffi_test::SiblingExePath;
using nycdesk_ffi_test::StartHost;
using nycdesk_ffi_test::StopHost;
using nycdesk_ffi_test::SweepStaleSessionContainers;

struct TransferEvent {
  int32_t kind{0};
  uint32_t id{0};
  int32_t outcome{0};
  int32_t outgoing{0};
  uint64_t total{0};
  uint64_t transferred{0};
  std::string name;
  std::string path;
  std::string detail;
};

struct EventLog {
  NycdeskInstance* instance{nullptr};
  std::mutex mutex;
  std::vector<TransferEvent> events;
  std::atomic<int> connected{0};
  std::atomic<int> failed{0};
};

void OnEvent(void* ctx, int32_t kind, const uint8_t*, uint32_t) {
  auto* log = static_cast<EventLog*>(ctx);
  if (log == nullptr) {
    return;
  }
  if (kind == NYCDESK_EVENT_CONNECTED) {
    log->connected.fetch_add(1);
    return;
  }
  if (kind == NYCDESK_EVENT_FAILED) {
    log->failed.fetch_add(1);
    return;
  }
  if (kind != NYCDESK_EVENT_FILE_INCOMING && kind != NYCDESK_EVENT_FILE_PROGRESS &&
      kind != NYCDESK_EVENT_FILE_RESULT) {
    return;
  }
  NycdeskTransferInfo info{};
  info.struct_size = sizeof(info);
  if (nycdesk_transfer_snapshot(log->instance, &info) != NYCDESK_OK) {
    return;
  }
  TransferEvent event;
  event.kind = kind;
  event.id = info.id;
  event.outcome = info.outcome;
  event.outgoing = info.outgoing;
  event.total = info.total;
  event.transferred = info.transferred;
  // 三个取字符串的导出共用线程私有缓冲：必须逐个立刻拷走，不能先存指针再一起用。
  const char* name = nycdesk_transfer_name(log->instance);
  event.name = name != nullptr ? name : "";
  const char* path = nycdesk_transfer_path(log->instance);
  event.path = path != nullptr ? path : "";
  const char* detail = nycdesk_transfer_detail(log->instance);
  event.detail = detail != nullptr ? detail : "";
  std::lock_guard<std::mutex> lock(log->mutex);
  log->events.push_back(std::move(event));
}

template <typename Predicate>
bool WaitForEvent(EventLog* log, Predicate predicate, uint32_t timeout_ms, TransferEvent* out) {
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  while (::GetTickCount64() < deadline) {
    {
      std::lock_guard<std::mutex> lock(log->mutex);
      for (const TransferEvent& event : log->events) {
        if (predicate(event)) {
          if (out != nullptr) {
            *out = event;
          }
          return true;
        }
      }
    }
    ::Sleep(20);
  }
  return false;
}

std::string Sha256OfFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return {};
  }
  nycdesk::crypto::Sha256Hasher hasher;
  std::vector<char> buffer(64 * 1024);
  while (in) {
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) {
      break;
    }
    hasher.Update(nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                                    static_cast<std::size_t>(got)));
  }
  const nycdesk::crypto::Sha256Digest digest = hasher.Finish();
  static const char* const kHex = "0123456789abcdef";
  std::string hex;
  hex.reserve(digest.size() * 2);
  for (std::uint8_t byte : digest) {
    hex.push_back(kHex[byte >> 4]);
    hex.push_back(kHex[byte & 0x0Fu]);
  }
  return hex;
}

bool SameFileContent(const std::filesystem::path& left, const std::filesystem::path& right) {
  const std::string left_hash = Sha256OfFile(left);
  const std::string right_hash = Sha256OfFile(right);
  if (left_hash.empty() || right_hash.empty()) {
    return false;
  }
  if (left_hash != right_hash) {
    std::fprintf(stderr, "sha mismatch: %s=%s %s=%s\n", left.u8string().c_str(),
                 left_hash.c_str(), right.u8string().c_str(), right_hash.c_str());
    return false;
  }
  return true;
}

bool WaitForSession(NycdeskInstance* instance, uint32_t timeout_ms) {
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  while (::GetTickCount64() < deadline) {
    if (nycdesk_session_established(instance) == 1 && nycdesk_transfer_available(instance) != 0) {
      return true;
    }
    if (nycdesk_last_error_code(instance) != 0) {
      return false;
    }
    ::Sleep(20);
  }
  return false;
}

bool WaitForHostLine(HostProc* host, const char* needle, uint32_t timeout_ms) {
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  while (::GetTickCount64() < deadline) {
    nycdesk_ffi_test::DrainHost(host);
    if (host->output.find(needle) != std::string::npos) {
      return true;
    }
    ::Sleep(20);
  }
  return false;
}

}  // namespace

int main() {
  SweepStaleSessionContainers();

  const std::string host_exe = SiblingExePath("nycdesk_host.exe");
  HostSandboxDirectory sandbox("nycd416-ffi-");
  const std::filesystem::path root = std::filesystem::u8path(sandbox.path());
  const std::filesystem::path browse = root / "browse";
  const std::filesystem::path recv = root / "recv";
  const std::filesystem::path local_send = root / "local_send";
  const std::filesystem::path local_recv = root / "local_recv";
  std::error_code ec;
  std::filesystem::create_directories(browse / "sub", ec);
  std::filesystem::create_directories(recv, ec);
  std::filesystem::create_directories(local_send, ec);
  std::filesystem::create_directories(local_recv, ec);

  const std::vector<std::uint8_t> small_bytes = nycdesk_test::BytePattern(1024, 0x34);
  const std::vector<std::uint8_t> big_bytes =
      nycdesk_test::BytePattern(10u * 1024u * 1024u, 0x37);
  const std::filesystem::path local_small = local_send / "small.bin";
  const std::filesystem::path local_big = local_send / "big.bin";
  const std::filesystem::path remote_small = browse / "remote_small.bin";
  const std::filesystem::path remote_big = browse / "remote_big.bin";
  nycdesk_test::WriteBytes(local_small, small_bytes);
  nycdesk_test::WriteBytes(local_big, big_bytes);
  nycdesk_test::WriteBytes(remote_small, small_bytes);
  nycdesk_test::WriteBytes(remote_big, big_bytes);
  Check(std::filesystem::exists(local_small) && std::filesystem::exists(local_big) &&
            std::filesystem::exists(remote_small) && std::filesystem::exists(remote_big),
        "写四份源文件");

  HostProc host;
  bool env_missing = false;
  bool ready = false;
  if (!host_exe.empty()) {
    const std::vector<std::string> extra = {
        "--echo-only",
        "--file-port 0",
        "--allow-file-transfer",
        "--browse-root \"" + browse.u8string() + "\"",
        "--file-recv-dir \"" + recv.u8string() + "\"",
    };
    ready = StartHost(host_exe, "123456", 0, &host, &env_missing, extra, /*echo_input=*/false,
                      sandbox.path());
  } else {
    env_missing = true;
  }
  if (env_missing) {
    std::printf("SKIP: ffi_cross_copy（同目录没有 nycdesk_host.exe：本机未构建 host）\n");
    return Finish("ffi_cross_copy");
  }
  if (!ready) {
    ReportHostStartFailure(host, host_exe);
    StopHost(&host);
  }
  Check(ready, "host 启动并打印 port/spki_pin");
  if (!ready) {
    return Finish("ffi_cross_copy");
  }

  NycdeskInstance* instance = nycdesk_create();
  Check(instance != nullptr, "创建实例");
  if (instance == nullptr) {
    StopHost(&host);
    return Finish("ffi_cross_copy");
  }
  EventLog log;
  log.instance = instance;
  Check(nycdesk_set_event_callback(instance, OnEvent, &log) == NYCDESK_OK, "注册事件回调");

  const int32_t connect_rc = nycdesk_connect_persistent_tls(
      instance, "127.0.0.1", host.port, "123456", host.pin.c_str(), 8000);
  Check(connect_rc == NYCDESK_OK, "connect_persistent_tls 入队");
  const bool session_ok = WaitForSession(instance, 10000);
  if (!session_ok) {
    std::fprintf(stderr, "session failed: code=%d message=%s\n", nycdesk_last_error_code(instance),
                 nycdesk_last_error(instance));
  }
  Check(session_ok, "会话建立且文件通道可用");
  Check(WaitForHostLine(&host, "file_channel=ready", 5000), "被控端独立文件通道就绪");

  if (session_ok) {
    // 1) 本机 → 被控端指定目录（1 KB，改名落到 browse/sub/renamed.bin）。
    {
      uint32_t out_id = 0;
      const int32_t rc = nycdesk_transfer_send_to(instance, local_small.u8string().c_str(), "sub",
                                                  "renamed.bin", &out_id);
      Check(rc == NYCDESK_OK && out_id != 0, "transfer_send_to 1KB 入队");
      TransferEvent result;
      const bool got = WaitForEvent(
          &log,
          [out_id](const TransferEvent& event) {
            return event.kind == NYCDESK_EVENT_FILE_RESULT && event.id == out_id;
          },
          15000, &result);
      Check(got, "1KB 上传收到 FILE_RESULT");
      Check(result.outcome == NYCDESK_TRANSFER_SENT, "1KB 上传结局 SENT");
      Check(std::filesystem::exists(browse / "sub" / "renamed.bin"), "1KB 落到 target_dir=sub");
      Check(SameFileContent(local_small, browse / "sub" / "renamed.bin"), "1KB 上传 sha 相等");
    }

    // 2) 本机 → 被控端根目录（10 MB）。
    {
      uint32_t out_id = 0;
      const int32_t rc = nycdesk_transfer_send_to(instance, local_big.u8string().c_str(), ".",
                                                  "", &out_id);
      Check(rc == NYCDESK_OK && out_id != 0, "transfer_send_to 10MB 入队");
      TransferEvent result;
      const bool got = WaitForEvent(
          &log,
          [out_id](const TransferEvent& event) {
            return event.kind == NYCDESK_EVENT_FILE_RESULT && event.id == out_id;
          },
          60000, &result);
      Check(got, "10MB 上传收到 FILE_RESULT");
      if (got && result.outcome != NYCDESK_TRANSFER_SENT) {
        std::fprintf(stderr, "10MB upload failed: outcome=%d detail=%s\n", result.outcome,
                     result.detail.c_str());
      }
      Check(result.outcome == NYCDESK_TRANSFER_SENT, "10MB 上传结局 SENT");
      Check(std::filesystem::exists(browse / "big.bin"), "10MB 落到 browse 根");
      Check(SameFileContent(local_big, browse / "big.bin"), "10MB 上传 sha 相等");
    }

    // 3) 被控端 → 本机（1 KB）：file_get → FILE_INCOMING → accept → FILE_RESULT。
    {
      const int32_t rc = nycdesk_file_get(instance, "remote_small.bin", 0);
      Check(rc == NYCDESK_OK, "file_get 1KB 入队");
      TransferEvent offer;
      const bool got_offer = WaitForEvent(
          &log,
          [](const TransferEvent& event) {
            return event.kind == NYCDESK_EVENT_FILE_INCOMING && event.name == "remote_small.bin";
          },
          15000, &offer);
      Check(got_offer, "1KB 下载收到 FILE_INCOMING");
      if (got_offer) {
        Check(nycdesk_transfer_accept(instance, offer.id, local_recv.u8string().c_str()) ==
                  NYCDESK_OK,
              "1KB 下载 accept");
        TransferEvent result;
        const bool got = WaitForEvent(
            &log,
            [&offer](const TransferEvent& event) {
              return event.kind == NYCDESK_EVENT_FILE_RESULT && event.id == offer.id;
            },
            15000, &result);
        Check(got, "1KB 下载收到 FILE_RESULT");
        Check(result.outcome == NYCDESK_TRANSFER_RECEIVED, "1KB 下载结局 RECEIVED");
        Check(SameFileContent(remote_small, local_recv / "remote_small.bin"),
              "1KB 下载 sha 相等");
      }
    }

    // 4) 被控端 → 本机（10 MB）。
    {
      const int32_t rc = nycdesk_file_get(instance, "remote_big.bin", 0);
      Check(rc == NYCDESK_OK, "file_get 10MB 入队");
      TransferEvent offer;
      const bool got_offer = WaitForEvent(
          &log,
          [](const TransferEvent& event) {
            return event.kind == NYCDESK_EVENT_FILE_INCOMING && event.name == "remote_big.bin";
          },
          15000, &offer);
      Check(got_offer, "10MB 下载收到 FILE_INCOMING");
      if (got_offer) {
        Check(nycdesk_transfer_accept(instance, offer.id, local_recv.u8string().c_str()) ==
                  NYCDESK_OK,
              "10MB 下载 accept");
        TransferEvent result;
        const bool got = WaitForEvent(
            &log,
            [&offer](const TransferEvent& event) {
              return event.kind == NYCDESK_EVENT_FILE_RESULT && event.id == offer.id;
            },
            60000, &result);
        Check(got, "10MB 下载收到 FILE_RESULT");
        Check(result.outcome == NYCDESK_TRANSFER_RECEIVED, "10MB 下载结局 RECEIVED");
        Check(SameFileContent(remote_big, local_recv / "remote_big.bin"),
              "10MB 下载 sha 相等");
      }
    }
  }

  nycdesk_disconnect(instance);
  nycdesk_destroy(instance);
  StopHost(&host);
  if (nycdesk::test_support::Failures() != 0) {
    std::fprintf(stderr, "---- host output ----\n%s\n---- end host output ----\n",
                 host.output.c_str());
  }
  return Finish("ffi_cross_copy");
}
