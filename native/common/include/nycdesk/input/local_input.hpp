// 控制端本地输入契约（平台无关）。与 host 侧的 media::InputBackend 对称：
//   * host 侧把事件**注入**进系统（SendInput / XTest）；
//   * viewer 侧从系统**采集**事件（Raw Input / XInput），交给会话层发送。
//
// 纪律（冻结契约，改签名要同步 Dart FFI 与三端实现）：
//   1. 坐标一律归一化 0..10000，与 schema 的 x_norm/y_norm 同口径；平台层不做像素换算。
//   2. `Stop` 必须幂等：失焦、断线、再次失焦可能连续调用，不得崩、不得重复释放设备。
//   3. `ReleaseAll` 后必须回到「未捕获」状态（`capturing()==false`），并抬起本端按下的所有键。
//   4. 事件只在 media 命名空间内传递，**不得**流入 Dart/Flutter 的图像/事件管线。

#ifndef NYCDESK_INPUT_LOCAL_INPUT_HPP_
#define NYCDESK_INPUT_LOCAL_INPUT_HPP_

#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace media {

// 本地输入事件（平台无关）。kind 直接复用生成物，禁止再造一套枚举。
struct LocalInputEvent {
  protocol::InputKind kind{protocol::InputKind::MouseMove};
  std::uint16_t x_norm{0};  // 0..10000
  std::uint16_t y_norm{0};  // 0..10000
  std::int32_t dx{0};
  std::int32_t dy{0};
  protocol::MouseButton button{protocol::MouseButton::None};
  bool down{false};
  std::int16_t wheel{0};
  // schema_rev 11：横向滚轮，口径与协议 hwheel 一致（正 = 内容右移）。
  std::int16_t hwheel{0};
  std::uint16_t scan_code{0};
  std::uint16_t modifiers{0};
  std::uint64_t timestamp_us{0};
};

class LocalInputSource {
 public:
  using Sink = void (*)(void* ctx, const LocalInputEvent& event);
  virtual ~LocalInputSource() = default;

  // 开始采集并把事件回调给 sink。重复 Start → Busy（不得静默重建两套钩子）。
  virtual Status Start(Sink sink, void* ctx) = 0;
  // 停止采集。**必须幂等**：重复调用返回 Ok。
  virtual void Stop() = 0;
  // 断线/失焦时抬起本端按下的所有键，并回到未捕获状态。没有按下键时也返回 Ok。
  virtual Status ReleaseAll() = 0;
  virtual bool capturing() const = 0;
};

// 平台层导出符号（Windows/Linux/Android 各一份真实实现）。
Status CreateLocalInputSource(LocalInputSource** out);

// 参考实现入口（**不属于平台导出契约**）：从 NDJSON 脚本回放事件，
// 复用 `--input-script` 的格式（每行一条 protocol::Input JSON）。
// 用途：无真实输入设备的机器上跑双向会话/门禁。
Status CreateScriptLocalInputSource(const std::string& script_path, LocalInputSource** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_INPUT_LOCAL_INPUT_HPP_
