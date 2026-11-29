// 主控端本地输入采集（Linux）：**本版不提供平台采集**，如实返回 NotSupported。
//
// 为什么可以不做而仍然算「输入通路已通」：
//   主控端的输入有两条路 ——
//   (a) Flutter 控件事件 → FFI `nycdesk_send_input` → 会话上行 → 被控端注入。**这条是通的**，
//       而且它不依赖任何平台采集 API（键盘/鼠标事件本来就是 Flutter 给我们的）；
//   (b) 平台级采集（Windows 的 Raw Input）：用于「相对鼠标模式」把系统级移动变成 dx/dy。
//   Linux 上走 (a) 的 `nycdesk_input_forward_relative`（Flutter 的 PointerMoveEvent 的
//   delta），所以 (b) 在 v1 不是必须的。
//
// 为什么不留一个「假装采集成功」的实现：那会让 `nycdesk_input_enable` 返回 Ok，
// 界面显示「输入已开启」，而实际一个事件都不会发出去 —— 这正是本仓库反复踩过的假绿。
// Start 返回 NotSupported，UI 据此走 (a) 那条路，行为与结果都是真的。
//
// 将来要接 XInput2 原始相对移动时，替换本文件即可（接口不变）。

#include <new>

#include "nycdesk/common/status.hpp"
#include "nycdesk/input/local_input.hpp"

namespace nycdesk {
namespace media {
namespace {

class UnsupportedLocalInput final : public LocalInputSource {
 public:
  Status Start(Sink /*sink*/, void* /*ctx*/) override {
    // 明确的「没有这个能力」：调用方据此改用 FFI 事件通路，而不是以为钩子装上了。
    return Status::NotSupported;
  }
  void Stop() override {}  // 幂等：从未开始过，停也是停
  Status ReleaseAll() override { return Status::Ok; }
  bool capturing() const override { return false; }
};

}  // namespace

Status CreateLocalInputSource(LocalInputSource** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  UnsupportedLocalInput* source = new (std::nothrow) UnsupportedLocalInput();
  if (source == nullptr) {
    return Status::Internal;
  }
  *out = source;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
