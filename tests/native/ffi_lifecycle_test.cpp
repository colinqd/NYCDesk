// FFI 生命周期 / 结构体前缀契约 / 文件入口会话守卫（NYCD-351 N-06/N-12/N-14/N-18，MSVC ctest）。
//
// 反向验证：
//   * 把 transfer_snapshot / clipboard_status 的 struct_size 判回 `!= sizeof`，传更大
//     struct_size 的断言变红；
//   * 把 FileManagerBridgeOf 的 session_running 守卫删掉，disconnect 后的 file_list 变红；
//   * 把 nycdesk_renderer_destroy 改回裸 delete 不影响行为（同一 CRT），但 create/destroy
//     冒烟仍钉住符号与析构路径。

#include "nycdesk_ffi.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "check.hpp"

namespace {

using nycdesk::test_support::Check;
using nycdesk::test_support::Finish;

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
  return Finish("ffi_lifecycle");
}
