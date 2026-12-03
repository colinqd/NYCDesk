#include "native_texture_bridge.h"

#include <flutter/standard_method_codec.h>

#include <variant>
#include <utility>

namespace {

const flutter::EncodableValue* FindArg(const flutter::EncodableMap& args,
                                       const char* key) {
  const auto it = args.find(flutter::EncodableValue(std::string(key)));
  return (it == args.end()) ? nullptr : &it->second;
}

bool TryGetInt64(const flutter::EncodableValue& value, int64_t* out) {
  if (const auto* p = std::get_if<int64_t>(&value)) {
    *out = *p;
    return true;
  }
  if (const auto* p = std::get_if<int32_t>(&value)) {
    *out = *p;
    return true;
  }
  if (const auto* p = std::get_if<double>(&value)) {
    *out = static_cast<int64_t>(*p);
    return true;
  }
  return false;
}

// Called on the raster thread; only reads the descriptor from user_data.
const FlutterDesktopGpuSurfaceDescriptor* ObtainDescriptor(size_t width,
                                                           size_t height,
                                                           void* user_data) {
  auto* entry = static_cast<NativeTextureBridge::Registration*>(user_data);
  if (entry == nullptr || entry->expired.load()) {
    return nullptr;
  }
  entry->descriptor.visible_width = width;
  entry->descriptor.visible_height = height;
  return &entry->descriptor;
}

// Context for the engine's async unregister callback.
struct UnregisterContext {
  std::shared_ptr<NativeTextureBridge::Registration> registration;
};

void OnTextureUnregistered(void* user_data) {
  auto* context = static_cast<UnregisterContext*>(user_data);
  if (context == nullptr) {
    return;
  }
  context->registration->expired.store(true);
  delete context;
}

}  // namespace

NativeTextureBridge::NativeTextureBridge(
    flutter::BinaryMessenger* messenger,
    FlutterDesktopTextureRegistrarRef texture_registrar)
    : texture_registrar_(texture_registrar),
      channel_(messenger, "nycdesk/native_texture",
               [this](const auto& call, auto result) {
                 OnMethodCall(call, std::move(result));
               }) {}

NativeTextureBridge::~NativeTextureBridge() {
  // Detach first: OnMethodCall touches registrations_, and the teardown below
  // releases every registration.
  channel_.Detach();
  std::map<int64_t, std::shared_ptr<Registration>> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending.swap(registrations_);
  }
  for (auto& item : pending) {
    Unregister(item.first, item.second);
  }
}

void NativeTextureBridge::Unregister(
    int64_t engine_id, const std::shared_ptr<Registration>& registration_ptr) {
  // Mark expired BEFORE asking the engine to unregister: unregistration is
  // asynchronous (OnTextureUnregistered runs later on the raster thread), and
  // every frame in between still reaches ObtainDescriptor. If expired were
  // still false there, the raster thread would serve a shared texture that is
  // about to be released along with the DLL. The requester must set the flag;
  // waiting for the completion callback leaves that window open.
  registration_ptr->expired.store(true);
  if (texture_registrar_ == nullptr) {
    return;
  }
  auto* context = new UnregisterContext{registration_ptr};
  FlutterDesktopTextureRegistrarUnregisterExternalTexture(
      texture_registrar_, engine_id, OnTextureUnregistered, context);
}

void NativeTextureBridge::OnMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  flutter::EncodableMap args;
  if (const auto* map = std::get_if<flutter::EncodableMap>(call.arguments())) {
    args = *map;
  }
  if (call.method_name() == "register") {
    HandleRegister(args, std::move(result));
  } else if (call.method_name() == "markFrame") {
    HandleMarkFrame(args, std::move(result));
  } else if (call.method_name() == "unregister") {
    HandleUnregister(args, std::move(result));
  } else {
    result->NotImplemented();
  }
}

void NativeTextureBridge::HandleRegister(
    const flutter::EncodableMap& args,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  int64_t token = 0;
  int64_t handle_value = 0;
  int64_t tex_width = 0;
  int64_t tex_height = 0;
  const flutter::EncodableValue* token_arg = FindArg(args, "token");
  const flutter::EncodableValue* handle_arg = FindArg(args, "sharedHandle");
  const flutter::EncodableValue* width_arg = FindArg(args, "width");
  const flutter::EncodableValue* height_arg = FindArg(args, "height");
  if (token_arg == nullptr || handle_arg == nullptr || width_arg == nullptr ||
      height_arg == nullptr || !TryGetInt64(*token_arg, &token) ||
      !TryGetInt64(*handle_arg, &handle_value) ||
      !TryGetInt64(*width_arg, &tex_width) ||
      !TryGetInt64(*height_arg, &tex_height) || token <= 0 ||
      handle_value == 0 || tex_width <= 0 || tex_height <= 0 ||
      tex_width > 8192 || tex_height > 8192) {
    result->Error("BAD_ARGUMENT", "register needs token/handle/positive size");
    return;
  }
  if (texture_registrar_ == nullptr) {
    result->Error("NO_TEXTURE_REGISTRAR", "engine has no texture registrar");
    return;
  }

  const std::shared_ptr<Registration> reg = std::make_shared<Registration>();
  reg->token = token;
  reg->shared_handle = static_cast<uint64_t>(handle_value);
  reg->width = static_cast<int32_t>(tex_width);
  reg->height = static_cast<int32_t>(tex_height);

  // Create a D3D11 device and open the FFI legacy DXGI shared handle. The
  // renderer creates the texture with D3D11_RESOURCE_MISC_SHARED (legacy), so
  // both this bridge and ANGLE open it with ID3D11Device::OpenSharedResource.
  D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      nullptr, 0, D3D11_SDK_VERSION, reg->device.GetAddressOf(), &feature_level,
      reg->context.GetAddressOf());
  if (FAILED(hr)) {
    result->Error("D3D11_DEVICE_FAILED", "cannot create D3D11 device");
    return;
  }
  reg->legacy_handle =
      reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg->shared_handle));
  hr = reg->device->OpenSharedResource(
      reg->legacy_handle, __uuidof(ID3D11Texture2D),
      reinterpret_cast<void**>(reg->texture.GetAddressOf()));
  if (FAILED(hr) || reg->texture == nullptr) {
    result->Error("OPEN_SHARED_RESOURCE_FAILED", "OpenSharedResource failed");
    return;
  }

  FlutterDesktopTextureInfo info = {};
  info.type = kFlutterDesktopGpuSurfaceTexture;
  info.gpu_surface_config.struct_size =
      sizeof(FlutterDesktopGpuSurfaceTextureConfig);
  // The FFI renderer owns its own D3D11 device. A raw ID3D11Texture2D from a
  // different device cannot be bound by ANGLE (EGL_D3D_TEXTURE_ANGLE requires
  // the texture to belong to ANGLE's device), which makes the engine log
  // "Binding D3D surface failed" and show a black rectangle even though
  // registration returned a valid engine id. The correct cross-device path is
  // the NT shared handle: ANGLE opens it with its own device via
  // EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE. Prefer that path; keep the direct
  // D3D11Texture2D entry point only as a fallback for engines that support it.
  info.gpu_surface_config.type = kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle;
  info.gpu_surface_config.user_data = reg.get();
  info.gpu_surface_config.callback = ObtainDescriptor;

  reg->descriptor.struct_size = sizeof(FlutterDesktopGpuSurfaceDescriptor);
  // Hand ANGLE the legacy handle it can actually open with OpenSharedResource.
  reg->descriptor.handle = static_cast<void*>(reg->legacy_handle);
  reg->descriptor.width = static_cast<size_t>(tex_width);
  reg->descriptor.height = static_cast<size_t>(tex_height);
  reg->descriptor.visible_width = static_cast<size_t>(tex_width);
  reg->descriptor.visible_height = static_cast<size_t>(tex_height);
  reg->descriptor.format = kFlutterDesktopPixelFormatBGRA8888;
  reg->descriptor.release_callback = nullptr;
  reg->descriptor.release_context = nullptr;

  int64_t engine_id = FlutterDesktopTextureRegistrarRegisterExternalTexture(
      texture_registrar_, &info);
  if (engine_id <= 0) {
    // Fallback: some engine builds only accept a direct D3D11 texture pointer.
    info.gpu_surface_config.type = kFlutterDesktopGpuSurfaceTypeD3d11Texture2D;
    reg->descriptor.handle = static_cast<void*>(reg->texture.Get());
    engine_id = FlutterDesktopTextureRegistrarRegisterExternalTexture(
        texture_registrar_, &info);
  }
  if (engine_id <= 0) {
    result->Error("REGISTER_TEXTURE_FAILED", "engine rejected external texture");
    return;
  }

  reg->engine_id = engine_id;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    registrations_[engine_id] = reg;
  }
  FlutterDesktopTextureRegistrarMarkExternalTextureFrameAvailable(
      texture_registrar_, engine_id);
  result->Success(flutter::EncodableValue(engine_id));
}

void NativeTextureBridge::HandleMarkFrame(
    const flutter::EncodableMap& args,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  int64_t engine_id = 0;
  const flutter::EncodableValue* id_arg = FindArg(args, "engineTextureId");
  if (id_arg == nullptr || !TryGetInt64(*id_arg, &engine_id) || engine_id <= 0) {
    result->Error("BAD_ARGUMENT", "markFrame needs a valid engine texture id");
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (registrations_.find(engine_id) == registrations_.end() ||
        texture_registrar_ == nullptr) {
      result->Success(flutter::EncodableValue(false));
      return;
    }
  }
  // FFI frame-ready notification ends here: ask the engine to redraw the texture.
  FlutterDesktopTextureRegistrarMarkExternalTextureFrameAvailable(
      texture_registrar_, engine_id);
  result->Success(flutter::EncodableValue(true));
}

void NativeTextureBridge::HandleUnregister(
    const flutter::EncodableMap& args,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  int64_t engine_id = 0;
  const flutter::EncodableValue* id_arg = FindArg(args, "engineTextureId");
  if (id_arg == nullptr || !TryGetInt64(*id_arg, &engine_id) || engine_id <= 0) {
    result->Error("BAD_ARGUMENT", "unregister needs a valid engine texture id");
    return;
  }

  std::shared_ptr<Registration> reg;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = registrations_.find(engine_id);
    if (it == registrations_.end()) {
      result->Success(flutter::EncodableValue(false));
      return;
    }
    reg = it->second;
    registrations_.erase(it);
  }
  Unregister(engine_id, reg);
  result->Success(flutter::EncodableValue(true));
}
