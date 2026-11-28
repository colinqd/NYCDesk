// FFI（Linux）冒烟：C ABI 的导出面与「没有帧时」的语义。
//
// 为什么要有这一条：Dart 侧是按符号名**可选**绑定的（老 DLL 少一个符号就降级），
// 所以「符号没导出来」在 UI 上表现为「这个功能静默不可用」，很难发现。
// 这里在链接期就要求这些符号存在（直接链 .so，而不是 dlopen），
// 并在运行期断言它们的返回值语义。
//
// 端到端（真连一台宿主、真收帧）不在 ctest 里：它需要一条活的会话与 pin，
// 属于联调脚本的职责（见 docs/linux-desktop.md 的手工步骤）。

#include "nycdesk_ffi.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "  FAIL %s\n", what);
    ++g_failures;
  }
}

}  // namespace

int main() {
  // 1) 版本与 ABI：Dart 侧按 >= 判断能力，这里钉住当前值，防止误降。
  const int32_t abi = nycdesk_abi_version();
  std::printf("  abi=0x%08x version=%s\n", static_cast<unsigned>(abi), nycdesk_version());
  Check(abi == NYCDESK_FFI_ABI, "abi_version 与头文件一致");

  // 2) 生命周期：create/destroy 必须可重复，不崩。
  NycdeskInstance* instance = nycdesk_create();
  Check(instance != nullptr, "nycdesk_create");
  if (instance == nullptr) {
    return 1;
  }

  // 3) 没有渲染器时的帧拷贝：NOT_FOUND（「还没有帧」），不是崩溃也不是 OK。
  NycdeskFrameView view;
  std::memset(&view, 0, sizeof(view));
  view.struct_size = sizeof(view);
  const int32_t no_renderer = nycdesk_frame_copy(instance, nullptr, 0, &view);
  std::printf("  frame_copy(no renderer) = %d\n", no_renderer);
  Check(no_renderer == NYCDESK_ERR_NOT_FOUND, "没有渲染器时 frame_copy 返回 NOT_FOUND");

  // 4) 旧布局（struct_size 太小）必须被拒，而不是越界写。
  NycdeskFrameView stale;
  std::memset(&stale, 0, sizeof(stale));
  stale.struct_size = 4;
  Check(nycdesk_frame_copy(instance, nullptr, 0, &stale) == NYCDESK_ERR_INVALID_ARGUMENT,
        "struct_size 过小时 frame_copy 返回 INVALID_ARGUMENT");

  // 5) 建渲染器（Linux 上就是 CPU 渲染器），仍然没有帧 → NOT_FOUND。
  NycdeskRenderer renderer = nycdesk_renderer_create_for_texture(1);
  Check(renderer != nullptr, "renderer_create_for_texture");
  if (renderer != nullptr) {
    Check(nycdesk_renderer_init(renderer, 320, 240) == NYCDESK_OK, "renderer_init");
    NycdeskFrameView after;
    std::memset(&after, 0, sizeof(after));
    after.struct_size = sizeof(after);
    const int32_t empty = nycdesk_frame_copy(instance, nullptr, 0, &after);
    std::printf("  frame_copy(no frame yet) = %d size=%ux%u seq=%llu\n", empty, after.width,
                after.height, static_cast<unsigned long long>(after.sequence));
    Check(empty == NYCDESK_ERR_NOT_FOUND, "还没有帧时 frame_copy 返回 NOT_FOUND");
    // Linux 没有共享纹理：句柄恒为 0（上层据此走帧拷贝路径）。
    Check(nycdesk_texture_shared_handle(instance) == 0, "Linux 没有共享纹理句柄");
    nycdesk_renderer_destroy_for_texture(renderer);
  }

  // 6) 帧状态快照：没有会话时是零值，不是垃圾。
  NycdeskFrameStatus status;
  std::memset(&status, 0, sizeof(status));
  status.struct_size = sizeof(status);
  Check(nycdesk_frame_status(instance, &status) == NYCDESK_OK, "frame_status");
  Check(status.frame_width == 0 && status.frame_height == 0, "没有会话时帧尺寸为 0");

  nycdesk_destroy(instance);
  // destroy 之后重复 destroy 不许崩（幂等）。
  nycdesk_destroy(nullptr);

  if (g_failures != 0) {
    std::fprintf(stderr, "ffi_linux_smoke: %d 处断言失败\n", g_failures);
    return 1;
  }
  std::printf("ffi_linux_smoke: OK\n");
  return 0;
}
