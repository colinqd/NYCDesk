#include "method_channel_binding.h"

#include <flutter/standard_method_codec.h>

#include <utility>

MethodChannelBinding::MethodChannelBinding(flutter::BinaryMessenger* messenger,
                                           const char* channel_name,
                                           Handler handler) {
  channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      messenger, channel_name, &flutter::StandardMethodCodec::GetInstance());
  channel_->SetMethodCallHandler(std::move(handler));
}

MethodChannelBinding::~MethodChannelBinding() { Detach(); }

void MethodChannelBinding::Detach() {
  if (channel_) {
    channel_->SetMethodCallHandler(nullptr);
  }
}
