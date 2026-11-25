#ifndef RUNNER_NATIVE_TEXTURE_BRIDGE_H_
#define RUNNER_NATIVE_TEXTURE_BRIDGE_H_

// Registers the FFI legacy DXGI shared handle as a Flutter external texture
// (docs/desktop-ffi-v1.md section 8). Dart sends token/handle/size through the
// nycdesk/native_texture MethodChannel; this bridge returns the engine texture
// id used by Texture(textureId:). Uses the public C API directly to avoid
// depending on private client_wrapper header paths.

#include <flutter/binary_messenger.h>
#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <flutter_texture_registrar.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <d3d11.h>
#include <wrl/client.h>

class NativeTextureBridge {
 public:
  NativeTextureBridge(flutter::BinaryMessenger* messenger,
                      FlutterDesktopTextureRegistrarRef texture_registrar);
  ~NativeTextureBridge();

  NativeTextureBridge(const NativeTextureBridge&) = delete;
  NativeTextureBridge& operator=(const NativeTextureBridge&) = delete;

  // Holds the D3D11 resource plus the descriptor. shared_ptr keeps the
  // registration alive until the engine's async unregister callback returns;
  // expired makes the raster thread stop serving the descriptor.
  // Public so the static C callback (user_data) can access it safely.
  struct Registration {
    int64_t token = 0;
    int64_t engine_id = -1;
    uint64_t shared_handle = 0;
    // Legacy DXGI shared handle from the FFI renderer; this is what ANGLE
    // opens with ID3D11Device::OpenSharedResource for a DxgiSharedHandle
    // GPU-surface texture, and what this bridge opens to keep the resource.
    HANDLE legacy_handle = nullptr;
    int32_t width = 0;
    int32_t height = 0;
    std::atomic<bool> expired{false};
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    FlutterDesktopGpuSurfaceDescriptor descriptor{};
  };

 private:
  void OnMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void HandleRegister(
      const flutter::EncodableMap& args,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void HandleUnregister(
      const flutter::EncodableMap& args,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void HandleMarkFrame(
      const flutter::EncodableMap& args,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void Unregister(int64_t engine_id,
                  const std::shared_ptr<Registration>& registration_ptr);

  FlutterDesktopTextureRegistrarRef texture_registrar_;  // Owned by engine.
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;
  std::mutex mutex_;
  std::map<int64_t, std::shared_ptr<Registration>> registrations_;
};

#endif  // RUNNER_NATIVE_TEXTURE_BRIDGE_H_
