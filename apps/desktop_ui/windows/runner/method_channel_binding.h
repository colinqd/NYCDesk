#ifndef RUNNER_METHOD_CHANNEL_BINDING_H_
#define RUNNER_METHOD_CHANNEL_BINDING_H_

// Binds a Flutter MethodChannel to a bridge object's OnMethodCall.
//
// Why this exists: the runner has two bridges (cursor_clip / native_texture) whose
// channel setup was byte-identical -- the same StandardMethodCodec, the same lambda
// forwarding the result object to the member, the same detach on teardown. Once that
// boilerplate is copied a second time, the drift that actually happens is "one side
// swapped the codec, the other forgot", and it only shows up when Dart decodes the
// arguments -- which reads like a Dart problem.
//
// Detach is idempotent: bridges that must detach in a specific order call it from
// their destructor body; otherwise the destructor of this member covers it, so the
// channel never points at a half-destroyed owner.

#include <flutter/binary_messenger.h>
#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>

#include <functional>
#include <memory>

class MethodChannelBinding {
 public:
  using Handler = std::function<void(
      const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result)>;

  MethodChannelBinding(flutter::BinaryMessenger* messenger,
                       const char* channel_name,
                       Handler handler);
  ~MethodChannelBinding();

  MethodChannelBinding(const MethodChannelBinding&) = delete;
  MethodChannelBinding& operator=(const MethodChannelBinding&) = delete;

  // Detach the handler (idempotent). Calls arriving afterwards are reported to the
  // engine as not implemented.
  void Detach();

 private:
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;
};

#endif  // RUNNER_METHOD_CHANNEL_BINDING_H_
