// FFI（Linux）冒烟：C ABI 的导出面与「没有帧时」的语义。
//
// 为什么要有这一条：Dart 侧是按符号名**可选**绑定的（老库少一个符号就降级），
// 所以「符号没导出来」在 UI 上表现为「这个功能静默不可用」，很难发现。
// 这里在链接期就要求这些符号存在（直接链 .so，而不是 dlopen），
// 并在运行期断言它们的返回值语义。
//
// 端到端（真连一台宿主、真收帧）不在 ctest 里：它需要一条活的会话与 pin，
// 属于联调脚本的职责（见 docs/linux-desktop.md 的手工步骤）。
//
// 用例骨架用 tests/native 的 mini_test：本文件原来自己抄了一份 g_failures + Check，
// 而 Windows 侧的每个测试文件都各抄一份 —— 那是同一段样板在四处出现，改一处口径就要改四处。

#include "mini_test.hpp"

#include "ffi_status.hpp"
#include "ffi_status_contract.hpp"
#include "nycdesk_ffi.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

// 每次用例自己 create/destroy：实例之间不共享状态，失败时也不会污染下一条。
class Instance {
 public:
  Instance() : handle_(nycdesk_create()) {}
  ~Instance() { nycdesk_destroy(handle_); }
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;

  NycdeskInstance* get() const { return handle_; }

 private:
  NycdeskInstance* handle_;
};

NycdeskFrameView EmptyView() {
  NycdeskFrameView view;
  std::memset(&view, 0, sizeof(view));
  view.struct_size = sizeof(view);
  return view;
}

}  // namespace

TEST(ffi_linux_abi_matches_header) {
  const int32_t abi = nycdesk_abi_version();
  std::printf("  abi=0x%08x version=%s\n", static_cast<unsigned>(abi), nycdesk_version());
  CHECK_EQ(abi, NYCDESK_FFI_ABI);
  // 版本串精确比对，与 MSVC 的 ffi_smoke 同口径：`abi == NYCDESK_FFI_ABI` 只证明
  // 实现与头文件一致，两边一起忘了升的时候它照样绿；而字面量是第二个独立的说法，
  // 升 ABI 漏改测试就在这里红。2026-11-29 那次（v1.13）正是漏在只有 MSVC 会编译的
  // 那份 smoke 里，Linux 侧没有第二处能发现它。
  CHECK(std::strcmp(nycdesk_version(), "1.37.0") == 0);
}

// v1.37 桌面端录像（NYCD-499）：符号必须导出，无会话边界语义与 Windows 侧一致。
TEST(ffi_linux_record_boundary_without_session) {
  Instance instance;
  CHECK(instance.get() != nullptr);
  CHECK_EQ(nycdesk_record_available(instance.get()), 0);
  CHECK_EQ(nycdesk_record_available(nullptr), 0);
  CHECK_EQ(nycdesk_record_start(instance.get(), NYCDESK_RECORD_KIND_SCREEN, "x"),
           NYCDESK_ERR_UNSUPPORTED);
  CHECK_EQ(nycdesk_record_start(instance.get(), 2, "x"), NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK_EQ(nycdesk_record_start(instance.get(), NYCDESK_RECORD_KIND_SCREEN, ""),
           NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK_EQ(nycdesk_record_start(instance.get(), NYCDESK_RECORD_KIND_SCREEN, nullptr),
           NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK_EQ(nycdesk_record_start(nullptr, NYCDESK_RECORD_KIND_SCREEN, "x"),
           NYCDESK_ERR_NO_INSTANCE);
  CHECK_EQ(nycdesk_record_stop(instance.get(), NYCDESK_RECORD_KIND_SCREEN),
           NYCDESK_ERR_UNSUPPORTED);
  CHECK_EQ(nycdesk_record_stop(instance.get(), -1), NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK_EQ(nycdesk_record_stop(nullptr, 0), NYCDESK_ERR_NO_INSTANCE);

  NycdeskRecordingStatus status{};
  status.struct_size = sizeof(status);
  status.state = 99;
  status.frames = 5;
  CHECK_EQ(nycdesk_record_status(instance.get(), NYCDESK_RECORD_KIND_SCREEN, &status),
           NYCDESK_OK);
  CHECK_EQ(status.state, NYCDESK_RECORD_STATE_IDLE);
  CHECK_EQ(status.frames, 0u);
  CHECK_EQ(status.bytes, 0u);
  CHECK_EQ(status.duration_ms, 0u);
  CHECK_EQ(nycdesk_record_status(instance.get(), 7, &status), NYCDESK_ERR_INVALID_ARGUMENT);
  CHECK_EQ(nycdesk_record_status(instance.get(), NYCDESK_RECORD_KIND_SCREEN, nullptr),
           NYCDESK_ERR_INVALID_ARGUMENT);
  NycdeskRecordingStatus stale{};
  stale.struct_size = 4;
  CHECK_EQ(nycdesk_record_status(instance.get(), NYCDESK_RECORD_KIND_SCREEN, &stale),
           NYCDESK_ERR_INVALID_ARGUMENT);
  const char* message = nycdesk_record_message(instance.get(), NYCDESK_RECORD_KIND_SCREEN);
  const char* path = nycdesk_record_path(instance.get(), NYCDESK_RECORD_KIND_CAMERA);
  CHECK(message != nullptr && message[0] == '\0');
  CHECK(path != nullptr && path[0] == '\0');
}

// NYCD-87：Status → FFI 错误码必须全覆盖，且新加的两种失败各占一个独立码。
//
// 为什么这条用例非有不可：覆盖性原本只靠编译器的 -Wswitch，而 MSVC /W4 默认不打开
// 对应告警 —— 于是「Status 加了值、ToFfi 没跟上」只在 Linux 构建红。这里遍历
// ffi_status.hpp 的同一张表（不另写一份清单），GCC/Clang/MSVC 三处都会跑它。
TEST(ffi_linux_status_map_covers_every_status) {
  nycdesk::test_support::CheckFfiStatusContract();
}

TEST(ffi_linux_frame_copy_without_frame_is_not_found) {
  Instance instance;
  CHECK(instance.get() != nullptr);
  // 没有渲染器时的帧拷贝：NOT_FOUND（「还没有帧」），不是崩溃也不是 OK。
  NycdeskFrameView view = EmptyView();
  const int32_t no_renderer = nycdesk_frame_copy(instance.get(), nullptr, 0, &view);
  std::printf("  frame_copy(no renderer) = %d\n", no_renderer);
  CHECK_EQ(no_renderer, NYCDESK_ERR_NOT_FOUND);

  // 旧布局（struct_size 太小）必须被拒，而不是越界写。
  NycdeskFrameView stale = EmptyView();
  stale.struct_size = 4;
  CHECK_EQ(nycdesk_frame_copy(instance.get(), nullptr, 0, &stale), NYCDESK_ERR_INVALID_ARGUMENT);
}

TEST(ffi_linux_frame_copy_after_renderer_reports_size) {
  Instance instance;
  CHECK(instance.get() != nullptr);
  NycdeskRenderer renderer = nycdesk_renderer_create_for_texture(1);
  CHECK(renderer != nullptr);
  if (renderer == nullptr) {
    return;
  }
  CHECK_EQ(nycdesk_renderer_init(renderer, 320, 240), NYCDESK_OK);
  NycdeskFrameView after = EmptyView();
  const int32_t empty = nycdesk_frame_copy(instance.get(), nullptr, 0, &after);
  std::printf("  frame_copy(no frame yet) = %d size=%ux%u seq=%llu\n", empty, after.width,
              after.height, static_cast<unsigned long long>(after.sequence));
  CHECK_EQ(empty, NYCDESK_ERR_NOT_FOUND);
  // Linux 没有共享纹理：句柄恒为 0（上层据此走帧拷贝路径）。
  CHECK_EQ(nycdesk_texture_shared_handle(instance.get()), 0u);
  nycdesk_renderer_destroy_for_texture(renderer);
}

TEST(ffi_linux_frame_status_without_session_is_zeroed) {
  Instance instance;
  CHECK(instance.get() != nullptr);
  NycdeskFrameStatus status;
  std::memset(&status, 0, sizeof(status));
  status.struct_size = sizeof(status);
  CHECK_EQ(nycdesk_frame_status(instance.get(), &status), NYCDESK_OK);
  CHECK_EQ(status.frame_width, 0);
  CHECK_EQ(status.frame_height, 0);
}

TEST(ffi_linux_destroy_is_idempotent) {
  NycdeskInstance* instance = nycdesk_create();
  CHECK(instance != nullptr);
  nycdesk_destroy(instance);
  // destroy 之后重复 destroy 不许崩（幂等）。
  nycdesk_destroy(nullptr);
}

int main(int argc, char** argv) {
  std::string filter;
  for (int index = 1; index < argc; ++index) {
    const char* argument = argv[index];
    if (std::strncmp(argument, "--filter=", 9) == 0) {
      filter = argument + 9;
    }
  }
  return nycdesk::test::RunAll(filter);
}
