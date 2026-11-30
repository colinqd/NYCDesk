#include "ime_bridge.h"

#include <flutter/standard_method_codec.h>
#include <msctf.h>

#include <utility>

namespace {

// TSF 的线程管理器。拿不到（老系统、TSF 不可用）就让这条能力如实失败，
// 不假装做成了。
ITfThreadMgr* CreateThreadManager() {
  ITfThreadMgr* manager = nullptr;
  const HRESULT hr = CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_ITfThreadMgr, reinterpret_cast<void**>(&manager));
  if (FAILED(hr) || manager == nullptr) {
    return nullptr;
  }
  return manager;
}

}  // namespace

ImeBridge::ImeBridge(flutter::BinaryMessenger* messenger) {
  if (messenger == nullptr) {
    return;
  }
  binding_ = std::make_unique<MethodChannelBinding>(
      messenger, "nycdesk/ime",
      [this](const flutter::MethodCall<flutter::EncodableValue>& call,
             std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
        HandleMethodCall(call, std::move(result));
      });
}

ImeBridge::~ImeBridge() {
  // 退出前恢复输入法：进程活着时把它关掉影响的是整个系统的输入体验，
  // 不只是本应用。恢复失败也没别的办法，只能不再动它。
  if (!local_ime_enabled_) {
    ApplyLocalImeEnabled(true);
  }
  if (binding_ != nullptr) {
    binding_->Detach();
  }
}

bool ImeBridge::ApplyLocalImeEnabled(bool enabled) {
  ITfThreadMgr* manager = CreateThreadManager();
  if (manager == nullptr) {
    return false;
  }
  // ITfThreadMgr::Activate 需要回填客户端 id；Deactivate 不需要参数。
  TfClientId client_id = 0;
  const HRESULT hr = enabled ? manager->Activate(&client_id) : manager->Deactivate();
  manager->Release();
  if (FAILED(hr)) {
    return false;
  }
  local_ime_enabled_ = enabled;
  return true;
}

void ImeBridge::HandleMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  if (call.method_name() != "setLocalImeEnabled") {
    result->NotImplemented();
    return;
  }
  bool enabled = true;
  const auto* arguments = std::get_if<flutter::EncodableMap>(call.arguments());
  if (arguments != nullptr) {
    const auto it = arguments->find(flutter::EncodableValue("enabled"));
    if (it != arguments->end()) {
      const auto* value = std::get_if<bool>(&it->second);
      if (value != nullptr) {
        enabled = *value;
      }
    }
  }
  if (!ApplyLocalImeEnabled(enabled)) {
    result->Error("ime_unavailable", "本机没有可用的 TSF 线程管理器，无法切换输入法");
    return;
  }
  result->Success(flutter::EncodableValue(enabled));
}
