// FFI 生命周期 / 结构体前缀契约 / 文件入口会话守卫（NYCD-351 N-06/N-12/N-14/N-18，MSVC ctest）。
//
// 反向验证：
//   * 把 transfer_snapshot / clipboard_status 的 struct_size 判回 `!= sizeof`，传更大
//     struct_size 的断言变红；
//   * 把 FileManagerBridgeOf 的 session_running 守卫删掉，disconnect 后的 file_list 变红；
//   * 把 nycdesk_renderer_destroy 改回裸 delete 不影响行为（同一 CRT），但 create/destroy
//     冒烟仍钉住符号与析构路径。

#include "nycdesk_ffi.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"

namespace {

using nycdesk::test_support::Check;
using nycdesk::test_support::Finish;

// 取一个本机空闲端口（进程内监听与客户端在同一个测试进程里配对用）。
std::uint16_t PickFreePort() {
  WSADATA wsa{};
  const bool started = ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  std::uint16_t port = 0;
  SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (sock != INVALID_SOCKET) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      sockaddr_in bound{};
      int length = sizeof(bound);
      if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &length) == 0) {
        port = ::ntohs(bound.sin_port);
      }
    }
    ::closesocket(sock);
  }
  if (started) {
    ::WSACleanup();
  }
  return port;
}

// 事件 21 的取证：在回调里立刻拷走 12 字节 payload（异步派发后指针失效）。
struct UnlockEventLog {
  std::mutex mutex;
  int count{0};
  std::uint32_t payload_len{0};
  std::int32_t ok{-1};
  std::int32_t error_code{-1};
  std::uint32_t seq{0};
};

void OnUnlockEvent(void* ctx, int32_t kind, const std::uint8_t* payload, std::uint32_t len) {
  if (kind != NYCDESK_EVENT_UNLOCK_STATE || ctx == nullptr) {
    return;
  }
  auto* log = static_cast<UnlockEventLog*>(ctx);
  std::lock_guard<std::mutex> lock(log->mutex);
  ++log->count;
  log->payload_len = len;
  if (payload != nullptr && len == 12) {
    std::memcpy(&log->ok, payload, sizeof(log->ok));
    std::memcpy(&log->error_code, payload + 4, sizeof(log->error_code));
    std::memcpy(&log->seq, payload + 8, sizeof(log->seq));
  }
}

// 清掉建链时 FFI 发的全零重置事件 21，后续只数真正的 ack 事件。
void ResetUnlockEventLog(UnlockEventLog* log) {
  std::lock_guard<std::mutex> lock(log->mutex);
  log->count = 0;
  log->payload_len = 0;
  log->ok = -1;
  log->error_code = -1;
  log->seq = 0;
}

}  // namespace

int main() {
  NycdeskInstance* instance = nycdesk_create();
  Check(instance != nullptr, "创建实例");
  if (instance == nullptr) {
    return Finish("ffi_lifecycle");
  }

  // N-12：结构体只在末尾追加字段，struct_size 按 offsetof 前缀阈值判，旧/新调用方都能用。
  {
    NycdeskAudioStatus audio{};
    audio.struct_size = sizeof(NycdeskAudioStatus) + 8;
    Check(nycdesk_audio_status(instance, &audio) == NYCDESK_OK, "audio_status 接受更大 struct_size");
    audio.struct_size = static_cast<uint32_t>(offsetof(NycdeskAudioStatus, error_code) +
                                              sizeof(int32_t));
    Check(nycdesk_audio_status(instance, &audio) == NYCDESK_OK, "audio_status 接受最小前缀");
    audio.struct_size = 4;
    Check(nycdesk_audio_status(instance, &audio) == NYCDESK_ERR_INVALID_ARGUMENT,
          "audio_status 拒绝过小 struct_size");

    NycdeskHostAudioStatus host_audio{};
    host_audio.struct_size = sizeof(NycdeskHostAudioStatus) + 8;
    Check(nycdesk_host_audio_status(instance, &host_audio) == NYCDESK_OK,
          "host_audio_status 接受更大 struct_size");
    host_audio.struct_size = static_cast<uint32_t>(offsetof(NycdeskHostAudioStatus, error_code) +
                                                   sizeof(int32_t));
    Check(nycdesk_host_audio_status(instance, &host_audio) == NYCDESK_OK,
          "host_audio_status 接受最小前缀");
    host_audio.struct_size = 4;
    Check(nycdesk_host_audio_status(instance, &host_audio) == NYCDESK_ERR_INVALID_ARGUMENT,
          "host_audio_status 拒绝过小 struct_size");

    NycdeskTransferInfo transfer{};
    transfer.struct_size = static_cast<uint32_t>(offsetof(NycdeskTransferInfo, rate_bps));
    transfer.rate_bps = 777;
    transfer.paused = 7;
    Check(nycdesk_transfer_snapshot(instance, &transfer) == NYCDESK_OK,
          "transfer_snapshot 接受旧布局前缀");
    Check(transfer.rate_bps == 777 && transfer.paused == 7,
          "transfer_snapshot 不写旧调用方没有的尾部字段");
    transfer.struct_size = sizeof(NycdeskTransferInfo) + 8;
    Check(nycdesk_transfer_snapshot(instance, &transfer) == NYCDESK_OK,
          "transfer_snapshot 接受更大 struct_size");
    Check(transfer.rate_bps == 0 && transfer.paused == 0, "transfer_snapshot 写尾部字段");
    transfer.struct_size = 4;
    Check(nycdesk_transfer_snapshot(instance, &transfer) == NYCDESK_ERR_INVALID_ARGUMENT,
          "transfer_snapshot 拒绝过小 struct_size");

    NycdeskClipboardStatus clipboard{};
    clipboard.struct_size = sizeof(NycdeskClipboardStatus) + 8;
    Check(nycdesk_clipboard_status(instance, &clipboard) == NYCDESK_OK,
          "clipboard_status 接受更大 struct_size");
    clipboard.struct_size = 4;
    Check(nycdesk_clipboard_status(instance, &clipboard) == NYCDESK_ERR_INVALID_ARGUMENT,
          "clipboard_status 拒绝过小 struct_size");

    NycdeskPrivacyScreenStatus privacy{};
    privacy.struct_size = sizeof(NycdeskPrivacyScreenStatus) + 8;
    Check(nycdesk_privacy_screen_status(instance, &privacy) == NYCDESK_OK,
          "privacy_screen_status 接受更大 struct_size");
    privacy.struct_size = static_cast<uint32_t>(offsetof(NycdeskPrivacyScreenStatus, error_code) +
                                                sizeof(int32_t));
    Check(nycdesk_privacy_screen_status(instance, &privacy) == NYCDESK_OK,
          "privacy_screen_status 接受最小前缀");
    // v1.33：旧布局（到 pending 为止）不写 input_blocked；完整布局才写。
    privacy.input_blocked = 7;
    privacy.struct_size = static_cast<uint32_t>(offsetof(NycdeskPrivacyScreenStatus, pending) +
                                                sizeof(int32_t));
    Check(nycdesk_privacy_screen_status(instance, &privacy) == NYCDESK_OK,
          "privacy_screen_status 接受 v1.32 布局");
    Check(privacy.input_blocked == 7, "privacy_screen_status 不写旧调用方没有的 input_blocked");
    privacy.struct_size = sizeof(NycdeskPrivacyScreenStatus);
    Check(nycdesk_privacy_screen_status(instance, &privacy) == NYCDESK_OK,
          "privacy_screen_status 完整布局");
    Check(privacy.input_blocked == 0, "privacy_screen_status 写 input_blocked");
    privacy.struct_size = 4;
    Check(nycdesk_privacy_screen_status(instance, &privacy) == NYCDESK_ERR_INVALID_ARGUMENT,
          "privacy_screen_status 拒绝过小 struct_size");

    NycdeskLockState lock{};
    lock.struct_size = sizeof(NycdeskLockState) + 8;
    Check(nycdesk_lock_screen_status(instance, &lock) == NYCDESK_OK,
          "lock_screen_status 接受更大 struct_size");
    lock.struct_size = static_cast<uint32_t>(offsetof(NycdeskLockState, error_code) +
                                             sizeof(int32_t));
    Check(nycdesk_lock_screen_status(instance, &lock) == NYCDESK_OK,
          "lock_screen_status 接受最小前缀");
    // 只写到 error_code 为止：尾部字段（seq/pending/...）不能被碰。
    lock.seq = 77;
    lock.pending = 7;
    lock.lock_share_seq = 55;
    lock.struct_size = static_cast<uint32_t>(offsetof(NycdeskLockState, error_code) +
                                             sizeof(int32_t));
    Check(nycdesk_lock_screen_status(instance, &lock) == NYCDESK_OK,
          "lock_screen_status 最小前缀可重复调用");
    Check(lock.seq == 77 && lock.pending == 7 && lock.lock_share_seq == 55,
          "lock_screen_status 不写最小前缀之外的尾部字段");
    lock.struct_size = sizeof(NycdeskLockState);
    Check(nycdesk_lock_screen_status(instance, &lock) == NYCDESK_OK,
          "lock_screen_status 完整布局");
    Check(lock.have_state == 0 && lock.locked == 0 && lock.seq == 0 && lock.pending == 0 &&
              lock.have_lock_state == 0 && lock.lock_state_seq == 0 &&
              lock.lock_share_state == NYCDESK_LOCK_SHARE_STOPPED &&
              lock.lock_share_reason == NYCDESK_LOCK_SHARE_REASON_OK && lock.lock_share_seq == 0,
          "lock_screen_status 无会话时全零");
    lock.struct_size = 4;
    Check(nycdesk_lock_screen_status(instance, &lock) == NYCDESK_ERR_INVALID_ARGUMENT,
          "lock_screen_status 拒绝过小 struct_size");

    NycdeskUnlockServiceStatus unlock{};
    unlock.struct_size = sizeof(NycdeskUnlockServiceStatus) + 8;
    Check(nycdesk_unlock_service_status(instance, &unlock) == NYCDESK_OK,
          "unlock_service_status 接受更大 struct_size");
    // 最小前缀只到 error_code：尾部字段（seq/pending）不能被碰。
    unlock.seq = 88;
    unlock.pending = 9;
    unlock.struct_size = static_cast<uint32_t>(offsetof(NycdeskUnlockServiceStatus, error_code) +
                                               sizeof(int32_t));
    Check(nycdesk_unlock_service_status(instance, &unlock) == NYCDESK_OK,
          "unlock_service_status 接受最小前缀");
    Check(unlock.seq == 88 && unlock.pending == 9,
          "unlock_service_status 不写最小前缀之外的尾部字段");
    unlock.struct_size = sizeof(NycdeskUnlockServiceStatus);
    Check(nycdesk_unlock_service_status(instance, &unlock) == NYCDESK_OK,
          "unlock_service_status 完整布局");
    Check(unlock.have_state == 0 && unlock.running == 0 && unlock.available == 0 &&
              unlock.error_code == NYCDESK_UNLOCK_SERVICE_ERR_NONE && unlock.seq == 0 &&
              unlock.pending == 0,
          "unlock_service_status 无会话时全零");
    unlock.struct_size = 4;
    Check(nycdesk_unlock_service_status(instance, &unlock) == NYCDESK_ERR_INVALID_ARGUMENT,
          "unlock_service_status 拒绝过小 struct_size");

    NycdeskUnlockState unlock_state{};
    unlock_state.struct_size = sizeof(NycdeskUnlockState) + 8;
    Check(nycdesk_unlock_status(instance, &unlock_state) == NYCDESK_OK,
          "unlock_status 接受更大 struct_size");
    unlock_state.seq = 88;
    unlock_state.pending = 9;
    unlock_state.struct_size = static_cast<uint32_t>(offsetof(NycdeskUnlockState, error_code) +
                                                     sizeof(int32_t));
    Check(nycdesk_unlock_status(instance, &unlock_state) == NYCDESK_OK,
          "unlock_status 接受最小前缀");
    Check(unlock_state.seq == 88 && unlock_state.pending == 9,
          "unlock_status 不写最小前缀之外的尾部字段");
    unlock_state.struct_size = sizeof(NycdeskUnlockState);
    Check(nycdesk_unlock_status(instance, &unlock_state) == NYCDESK_OK,
          "unlock_status 完整布局");
    Check(unlock_state.have_state == 0 && unlock_state.ok == 0 &&
              unlock_state.error_code == NYCDESK_UNLOCK_ERR_NONE && unlock_state.seq == 0 &&
              unlock_state.pending == 0,
          "unlock_status 无会话时全零");
    unlock_state.struct_size = 4;
    Check(nycdesk_unlock_status(instance, &unlock_state) == NYCDESK_ERR_INVALID_ARGUMENT,
          "unlock_status 拒绝过小 struct_size");
    Check(nycdesk_unlock_status(instance, nullptr) == NYCDESK_ERR_INVALID_ARGUMENT,
          "unlock_status 拒绝空 out");
  }

  // N-14：渲染器 create/destroy 走平台 C 入口，成对释放不崩。
  {
    NycdeskRenderer renderer = nycdesk_renderer_create();
    Check(renderer != nullptr, "renderer_create");
    nycdesk_renderer_destroy(renderer);
    nycdesk_renderer_destroy(nullptr);
  }

  // N-18：没有运行会话时文件管理入口必须拒绝（桥在会话结束后仍挂着，不能入队装成功）。
  {
    Check(nycdesk_privacy_screen_available(instance) == 0, "无会话 privacy_screen_available=0");
    Check(nycdesk_privacy_screen_set(instance, 1) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 privacy_screen_set 拒绝");
    Check(nycdesk_privacy_screen_set_ex(instance, 1, 1) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 privacy_screen_set_ex 拒绝");
    Check(nycdesk_lock_screen_available(instance) == 0, "无会话 lock_screen_available=0");
    Check(nycdesk_lock_screen_set(instance) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 lock_screen_set 拒绝");
    Check(nycdesk_unlock_service_available(instance) == 0,
          "无会话 unlock_service_available=0");
    Check(nycdesk_unlock_service_get(instance) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 unlock_service_get 拒绝");
    Check(nycdesk_unlock_service_set(instance, 1) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 unlock_service_set 拒绝");
    Check(nycdesk_unlock_available(instance) == 0, "无会话 unlock_available=0");
    uint32_t unlock_seq = 0;
    const uint8_t unlock_bytes[] = {'p', 'w'};
    Check(nycdesk_unlock_send(instance, unlock_bytes, 2, &unlock_seq) == NYCDESK_ERR_UNSUPPORTED,
          "无会话 unlock_send 拒绝");
    Check(unlock_seq == 0, "无会话 unlock_send 不写 seq");
    const char* unlock_message = nycdesk_unlock_message(instance);
    Check(unlock_message != nullptr && std::strlen(unlock_message) == 0,
          "无会话 unlock_message 为空");
    Check(nycdesk_unlock_available(nullptr) == 0, "null unlock_available=0");
    Check(nycdesk_unlock_send(nullptr, unlock_bytes, 2, &unlock_seq) == NYCDESK_ERR_NO_INSTANCE,
          "null unlock_send=NO_INSTANCE");
    NycdeskUnlockState null_state{};
    null_state.struct_size = sizeof(null_state);
    Check(nycdesk_unlock_status(nullptr, &null_state) == NYCDESK_ERR_NO_INSTANCE,
          "null unlock_status=NO_INSTANCE");
    Check(nycdesk_file_available(instance) == 0, "无会话 file_available=0");
    Check(nycdesk_file_list(instance, "/", nullptr) == NYCDESK_ERR_NOT_FOUND,
          "无会话 file_list 拒绝");
    Check(nycdesk_file_mkdir(instance, "/tmp", 0) == NYCDESK_ERR_NOT_FOUND,
          "无会话 file_mkdir 拒绝");

    NycdeskInstance* host = nycdesk_create();
    Check(host != nullptr, "创建被控端实例");
    if (host != nullptr) {
      Check(nycdesk_listen_auth(host, "127.0.0.1", 0, 0, "123456", 0) == NYCDESK_OK,
            "listen_auth 启动");
      Check(nycdesk_session_running(host) == 1, "listen 后 session_running=1");
      nycdesk_disconnect(host);
      Check(nycdesk_session_running(host) == 0, "disconnect 后 session_running=0");
      Check(nycdesk_file_available(host) == 0, "会话结束后 file_available=0");
      Check(nycdesk_lock_screen_available(host) == 0, "会话结束后 lock_screen_available=0");
      Check(nycdesk_lock_screen_set(host) == NYCDESK_ERR_UNSUPPORTED,
            "会话结束后 lock_screen_set 拒绝");
      Check(nycdesk_unlock_service_available(host) == 0,
            "会话结束后 unlock_service_available=0");
      Check(nycdesk_unlock_service_get(host) == NYCDESK_ERR_UNSUPPORTED,
            "会话结束后 unlock_service_get 拒绝");
      Check(nycdesk_unlock_service_set(host, 0) == NYCDESK_ERR_UNSUPPORTED,
            "会话结束后 unlock_service_set 拒绝");
      Check(nycdesk_file_list(host, "/", nullptr) == NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_list 拒绝");
      Check(nycdesk_file_delete(host, "/tmp/x", 0) == NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_delete 拒绝");
      Check(nycdesk_file_move(host, "/a", "/b") == NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_move 拒绝");
      Check(nycdesk_file_rename(host, "/a", "b") == NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_rename 拒绝");
      const char* paths[] = {"/a"};
      Check(nycdesk_file_stat(host, paths, 1) == NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_stat 拒绝");
      Check(nycdesk_file_copy(host, "copy-1", paths, 1, "/dest", 0, NYCDESK_FILE_CONFLICT_FAIL) ==
                NYCDESK_ERR_NOT_FOUND,
            "会话结束后 file_copy 拒绝");
      nycdesk_destroy(host);
    }
  }

  // N-06：并发 enable(0)/release_all/forward_relative 不得悬垂调用；双 enable 返回 BUSY。
  {
    Check(nycdesk_input_enable(instance, 1) == NYCDESK_OK, "input_enable(1)");
    Check(nycdesk_input_enable(instance, 1) == NYCDESK_ERR_BUSY, "重复 input_enable 返回 BUSY");
    Check(nycdesk_input_capturing(instance) == 1, "enable 后 capturing=1");
    Check(nycdesk_input_enable(instance, 0) == NYCDESK_OK, "input_enable(0)");
    Check(nycdesk_input_capturing(instance) == 0, "disable 后 capturing=0");
    nycdesk_input_release_all(instance);

    std::atomic<bool> stop{false};
    std::thread toggler([&]() {
      for (int i = 0; i < 40 && !stop.load(); ++i) {
        (void)nycdesk_input_enable(instance, 1);
        nycdesk_input_release_all(instance);
        (void)nycdesk_input_enable(instance, 0);
      }
    });
    std::thread releaser([&]() {
      for (int i = 0; i < 80 && !stop.load(); ++i) {
        nycdesk_input_release_all(instance);
        (void)nycdesk_input_forward_relative(instance, 1);
        (void)nycdesk_input_forward_relative(instance, 0);
      }
    });
    toggler.join();
    releaser.join();
    stop.store(true);
    (void)nycdesk_input_enable(instance, 0);
    (void)nycdesk_input_forward_relative(instance, 0);
    Check(nycdesk_input_capturing(instance) == 0, "并发收尾后 capturing=0");
  }

  nycdesk_destroy(instance);

  // v1.36 远程解锁：明文会话 fail-closed。即使开发闸门 NYCDESK_ALLOW_PLAINTEXT=1 开着，
  // 明文会话里 unlock 也必须不可用、拒绝发送，且不消耗/不置 pending。
  {
    WSADATA wsa{};
    const bool wsa_ok = ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    SOCKET silent = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Check(wsa_ok && silent != INVALID_SOCKET, "plaintext: socket 创建");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    const bool bound =
        silent != INVALID_SOCKET &&
        ::bind(silent, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
        ::listen(silent, 1) == 0;
    Check(bound, "plaintext: bind/listen");
    int addr_len = sizeof(addr);
    const bool named =
        bound && ::getsockname(silent, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0;
    Check(named, "plaintext: getsockname");
    const std::uint16_t listen_port = named ? ::ntohs(addr.sin_port) : 0;

    char old_value[16] = {0};
    const DWORD old_len =
        ::GetEnvironmentVariableA("NYCDESK_ALLOW_PLAINTEXT", old_value, sizeof(old_value));
    const bool had_old = old_len > 0 && old_len < sizeof(old_value);
    ::SetEnvironmentVariableA("NYCDESK_ALLOW_PLAINTEXT", "1");

    NycdeskInstance* plain = nycdesk_create();
    Check(plain != nullptr, "plaintext: create");
    if (plain != nullptr && listen_port != 0) {
      const int32_t rc =
          nycdesk_connect_persistent(plain, "127.0.0.1", listen_port, "123456", 500);
      Check(rc == NYCDESK_OK, "plaintext: connect_persistent 入队");
      Check(nycdesk_session_running(plain) == 1, "plaintext: 会话在跑");
      Check(nycdesk_unlock_available(plain) == 0, "明文会话 unlock_available=0");
      uint32_t seq = 0;
      const uint8_t bytes[] = {'p', 'w', '-', 'p'};
      Check(nycdesk_unlock_send(plain, bytes, 4, &seq) == NYCDESK_ERR_UNSUPPORTED,
            "明文会话 unlock_send 拒绝");
      Check(seq == 0, "明文会话 unlock_send 不写 seq");
      const char* message = nycdesk_last_error(plain);
      Check(message != nullptr && std::strstr(message, "明文") != nullptr,
            "明文会话拒绝文案指向 TLS");
      NycdeskUnlockState state{};
      state.struct_size = sizeof(state);
      Check(nycdesk_unlock_status(plain, &state) == NYCDESK_OK &&
                state.have_state == 0 && state.pending == 0 && state.seq == 0,
            "明文会话 unlock 状态保持零");
      nycdesk_disconnect(plain);
      nycdesk_destroy(plain);
    }
    if (had_old) {
      ::SetEnvironmentVariableA("NYCDESK_ALLOW_PLAINTEXT", old_value);
    } else {
      ::SetEnvironmentVariableA("NYCDESK_ALLOW_PLAINTEXT", nullptr);
    }
    if (silent != INVALID_SOCKET) {
      ::closesocket(silent);
    }
    if (wsa_ok) {
      ::WSACleanup();
    }
  }

  // v1.36 远程解锁：真 DLL + 进程内 TLS 常驻会话（echo_only 测试台，无 session_control
  // 后端 → 收到 unlock 只回 CAPABILITY_UNSUPPORTED，不碰真实桌面、不注入）。
  {
    NycdeskInstance* host = nycdesk_create();
    Check(host != nullptr, "unlock tls: host create");
    const std::uint16_t listen_port = PickFreePort();
    char host_pin[65] = {0};
    const int32_t listen_rc =
        host != nullptr ? nycdesk_listen_tls_auth(host, "127.0.0.1", listen_port, 0, nullptr,
                                                  nullptr, nullptr, host_pin, sizeof(host_pin),
                                                  "123456", 0)
                        : NYCDESK_ERR_NO_INSTANCE;
    Check(listen_rc == NYCDESK_OK && std::strlen(host_pin) == 64, "unlock tls: host listen");
    if (host != nullptr && listen_rc == NYCDESK_OK) {
      NycdeskInstance* client = nycdesk_create();
      Check(client != nullptr, "unlock tls: client create");
      if (client != nullptr) {
        UnlockEventLog log;
        Check(nycdesk_set_event_callback(client, OnUnlockEvent, &log) == NYCDESK_OK,
              "unlock tls: 事件回调");
        const int32_t connect_rc = nycdesk_connect_persistent_tls(
            client, "127.0.0.1", listen_port, "123456", host_pin, 5000);
        Check(connect_rc == NYCDESK_OK, "unlock tls: connect_persistent_tls");
        bool established = false;
        for (int i = 0; i < 500 && !established; ++i) {
          if (nycdesk_session_established(client) == 1) {
            established = true;
            break;
          }
          if (nycdesk_last_error_code(client) != 0) {
            break;
          }
          ::Sleep(20);
        }
        Check(established, "unlock tls: 会话建立");
        if (established) {
          ResetUnlockEventLog(&log);
          Check(nycdesk_unlock_available(client) == 1, "unlock tls: available=1");
          NycdeskUnlockState state{};
          state.struct_size = sizeof(state);
          Check(nycdesk_unlock_status(client, &state) == NYCDESK_OK && state.have_state == 0 &&
                    state.ok == 0 && state.error_code == NYCDESK_UNLOCK_ERR_NONE &&
                    state.seq == 0 && state.pending == 0,
                "unlock tls: 初始状态全零");

          uint32_t seq = 0;
          const uint8_t fake_bytes[] = "wrong-pw-471";
          const uint32_t fake_len = static_cast<uint32_t>(sizeof(fake_bytes) - 1);
          const uint8_t nul_bytes[] = {'a', 0, 'b'};
          const uint8_t bad_utf8[] = {0xFF, 0xFE};
          const std::vector<uint8_t> too_long(257, 'a');
          Check(nycdesk_unlock_send(client, nullptr, fake_len, &seq) ==
                    NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝空字节指针");
          Check(nycdesk_unlock_send(client, fake_bytes, fake_len, nullptr) ==
                    NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝空 out_seq");
          Check(nycdesk_unlock_send(client, fake_bytes, 0, &seq) == NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝空口令");
          Check(nycdesk_unlock_send(client, too_long.data(),
                                    static_cast<uint32_t>(too_long.size()), &seq) ==
                    NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝超过 256 字节");
          Check(nycdesk_unlock_send(client, nul_bytes, sizeof(nul_bytes), &seq) ==
                    NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝内嵌 NUL");
          Check(nycdesk_unlock_send(client, bad_utf8, sizeof(bad_utf8), &seq) ==
                    NYCDESK_ERR_INVALID_ARGUMENT,
                "unlock_send 拒绝非法 UTF-8");
          Check(seq == 0, "unlock_send 参数拒绝不写 seq");
          state.struct_size = sizeof(state);
          Check(nycdesk_unlock_status(client, &state) == NYCDESK_OK && state.pending == 0 &&
                    state.have_state == 0,
                "unlock_send 参数拒绝不置 pending");
          {
            std::lock_guard<std::mutex> lock(log.mutex);
            Check(log.count == 0, "unlock_send 参数拒绝不发事件");
          }

          const int32_t send_rc = nycdesk_unlock_send(client, fake_bytes, fake_len, &seq);
          Check(send_rc == NYCDESK_OK && seq >= 1, "unlock_send 合法请求入队");
          const uint32_t first_seq = seq;
          uint32_t second_seq = 0;
          Check(nycdesk_unlock_send(client, fake_bytes, fake_len, &second_seq) ==
                    NYCDESK_ERR_BUSY,
                "unlock_send 在途返回 BUSY");
          Check(second_seq == 0, "unlock_send BUSY 不写 seq");
          state.struct_size = sizeof(state);
          Check(nycdesk_unlock_status(client, &state) == NYCDESK_OK && state.pending == 1 &&
                    state.seq == 0,
                "unlock_send 入队后 pending=1");

          bool got_event = false;
          for (int i = 0; i < 400 && !got_event; ++i) {
            {
              std::lock_guard<std::mutex> lock(log.mutex);
              got_event = log.count > 0;
            }
            if (!got_event) {
              ::Sleep(20);
            }
          }
          Check(got_event, "unlock ack 触发事件 21");
          state.struct_size = sizeof(state);
          Check(nycdesk_unlock_status(client, &state) == NYCDESK_OK, "unlock ack 后 status");
          Check(state.have_state == 1 && state.ok == 0 &&
                    state.error_code == NYCDESK_UNLOCK_ERR_UNSUPPORTED &&
                    state.seq == first_seq && state.pending == 0,
                "unlock ack 映射 UNSUPPORTED（测试台无后端）");
          {
            std::lock_guard<std::mutex> lock(log.mutex);
            Check(log.payload_len == 12, "unlock 事件 payload 12 字节");
            Check(log.ok == 0 && log.error_code == NYCDESK_UNLOCK_ERR_UNSUPPORTED &&
                      log.seq == first_seq,
                  "unlock 事件 payload 字段与快照一致");
          }
          const char* message = nycdesk_unlock_message(client);
          Check(message != nullptr && std::strlen(message) > 0, "unlock_message 有说明");
          Check(message == nullptr || std::strstr(message, "wrong-pw-471") == nullptr,
                "unlock_message 不含口令");

          nycdesk_disconnect(client);
          Check(nycdesk_unlock_available(client) == 0, "unlock 断开后 available=0");
          state.struct_size = sizeof(state);
          Check(nycdesk_unlock_status(client, &state) == NYCDESK_OK &&
                    state.have_state == 0 && state.ok == 0 && state.seq == 0 &&
                    state.pending == 0,
                "unlock 断开后状态全零");
        }
        nycdesk_destroy(client);
      }
    }
    if (host != nullptr) {
      nycdesk_disconnect(host);
      nycdesk_destroy(host);
    }
  }

  return Finish("ffi_lifecycle");
}
