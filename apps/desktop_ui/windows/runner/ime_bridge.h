// 会话页的「本机输入法」开关：默认关掉，物理按键才能原样下发到被控端。
//
// 为什么需要原生这一层：Windows 的中文输入法在消息循环里就把 a/b/c 组成拼音串，
// Flutter 拿到的是「上屏结果」（实测 a、b、c 被组成「按不出」），于是壳只能把汉字
// 当 session.text 发出去——远端收到的键由**主控端**的输入法决定，方向是反的。
// Flutter 侧拦不住：IMM32 的 ImmAssociateContext 对 TSF 输入法无效（实测返回 0，
// 组合照旧），只能在本线程把 TSF 停用，让键盘原样进 Flutter。

#ifndef RUNNER_IME_BRIDGE_H_
#define RUNNER_IME_BRIDGE_H_

#include <flutter/binary_messenger.h>
#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <windows.h>

#include <memory>

#include "method_channel_binding.h"

// 通道：nycdesk/ime
//   方法 setLocalImeEnabled({enabled: bool}) -> bool
//     false = 停用本线程 TSF（默认；物理按键原样下发，远端用自己的输入法）
//     true  = 恢复本机输入法（主控端用输入法打中文，上屏结果走文本通道）
class ImeBridge {
 public:
  explicit ImeBridge(flutter::BinaryMessenger* messenger);
  ~ImeBridge();

  ImeBridge(const ImeBridge&) = delete;
  ImeBridge& operator=(const ImeBridge&) = delete;

 private:
  void HandleMethodCall(const flutter::MethodCall<flutter::EncodableValue>& call,
                        std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);

  // 停用/恢复本线程的 TSF。返回 false = 这台机器做不到（Dart 侧据此明说，
  // 而不是让用户以为「已经是原始按键」而实际还在被本地输入法改写）。
  bool ApplyLocalImeEnabled(bool enabled);

  std::unique_ptr<MethodChannelBinding> binding_;
  bool local_ime_enabled_ = true;
};

#endif  // RUNNER_IME_BRIDGE_H_
