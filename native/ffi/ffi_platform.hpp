// FFI 层的**平台差异唯一入口**。
//
// 为什么需要这一层：FFI 是同一份 C ABI，但两端拿到的平台能力不同 ——
//   * Windows：D3D11 共享纹理（Flutter TextureRegistrar）、MF 解码、CNG 验签；
//   * Linux  ：没有共享纹理（Flutter 的 Linux embedder 不对外暴露外部纹理）、OpenH264 解码、
//              OpenSSL 验签。
// 把这些差异挤到一个头文件里，`nycdesk_ffi.cpp` 的主体（参数翻译、错误码、线程模型）
// 才能在两个平台上逐字节相同 —— 那正是「FFI 只做翻译」这条纪律的可执行形式。
//
// 三个函数在 Linux 上的语义要说清，而不是「暂时返回 0」：
//   * RendererLastFrameFailure：Linux 的 CPU 渲染器在 Present 里直接返回 Status，
//     调用方已经知道原因；这里返回 NONE（= 没有额外信息），不编一个原因。
//   * RendererSharedHandleForTest：Linux 没有共享纹理，句柄恒为 0。上层据此走帧拷贝路径。
//   * VerifyEcdsaP256Signature：Linux 侧尚未实现（manifest 验签）。返回 NotSupported，
//     UI 会显示「本平台不支持清单验签」而不是假装验过。

#ifndef NYCDESK_FFI_FFI_PLATFORM_HPP_
#define NYCDESK_FFI_FFI_PLATFORM_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/viewer.hpp"

#if defined(_WIN32)
#include "../win_media/ecdsa_verify.hpp"
#include "../win_media/win_internal.hpp"
#else
#include "render_cpu.hpp"
#endif

namespace nycdesk {
namespace ffi_platform {

#if defined(_WIN32)

// 落帧回调的函数指针类型与 win_internal 的 FrameReadyCallback 一致
// （void* ctx, int64 texture_id, uint16 width, uint16 height）。
using FrameReadyCallback = void (*)(void* ctx, std::int64_t texture_id, std::uint16_t width,
                                    std::uint16_t height);

inline std::int32_t RendererLastFrameFailure(void* renderer) noexcept {
  return media::win::RendererLastFrameFailure(renderer);
}

inline void SetRendererFrameReadyCallback(media::VideoRenderer* renderer, FrameReadyCallback callback,
                                         void* ctx) noexcept {
  media::win::SetRendererFrameReadyCallback(renderer, callback, ctx);
}

// 释放「按纹理创建」的渲染器。Windows 的 DestroyRendererForTexture 会先注销共享纹理；
// Linux 的渲染器就是普通对象，delete 即可。
inline void DestroyRendererForTexture(media::VideoRenderer* renderer) noexcept {
  ::DestroyRendererForTexture(renderer);
}

inline void DestroyRenderer(media::VideoRenderer* renderer) noexcept {
  media::DestroyVideoRenderer(renderer);
}

inline std::uint64_t RendererSharedHandleForTest(media::VideoRenderer* renderer) noexcept {
  return media::win::RendererSharedHandleForTest(renderer);
}

inline media::VideoRenderer* CreateRendererForTexture(std::int64_t token) noexcept {
  // 全局 extern "C" 那个入口返回 void*；必须写 `::` —— 不限定会解析到本函数自己（无限递归）。
  return static_cast<media::VideoRenderer*>(::CreateRendererForTexture(token));
}

// 最近一帧的 CPU 拷贝。Windows 走共享纹理，不需要这条；Linux 是唯一路径。
inline Status CopyLatestFrame(media::VideoRenderer* /*renderer*/, std::uint8_t* /*out*/,
                              std::size_t /*capacity*/, std::uint32_t* width, std::uint32_t* height,
                              std::uint32_t* stride,
                              std::uint64_t* sequence, std::uint64_t* timestamp_us) noexcept {
  if (width != nullptr) {
    *width = 0;
  }
  if (height != nullptr) {
    *height = 0;
  }
  if (stride != nullptr) {
    *stride = 0;
  }
  if (sequence != nullptr) {
    *sequence = 0;
  }
  if (timestamp_us != nullptr) {
    *timestamp_us = 0;
  }
  return Status::NotSupported;
}

inline Status VerifyEcdsaP256Signature(const std::uint8_t* signature, std::size_t signature_len,
                                       const std::uint8_t* digest32, const std::uint8_t* public_key_spki,
                                       std::size_t public_key_spki_len) noexcept {
  switch (platform::VerifyEcdsaP256Signature(signature, signature_len, digest32, public_key_spki,
                                             public_key_spki_len)) {
    case platform::EcdsaVerdict::kOk:
      return Status::Ok;
    case platform::EcdsaVerdict::kInvalid:
      return Status::PinMismatch;  // 签名不符 = 安全拒绝（与 Windows 侧同一映射）
    case platform::EcdsaVerdict::kBadParams:
      break;
  }
  return Status::InvalidArgument;
}

#else  // Linux

inline std::int32_t RendererLastFrameFailure(void* /*renderer*/) noexcept {
  // CPU 渲染器把失败原因以 Status 直接返回给调用方（Present 的返回值），
  // 没有「渲染器内部记了原因但调用方不知道」这种状态，所以这里没有可报的。
  return 0;  // NYCDESK_FRAME_REASON_NONE
}

using FrameReadyCallback = void (*)(void* ctx, std::int64_t texture_id, std::uint16_t width,
                                    std::uint16_t height);

inline void SetRendererFrameReadyCallback(media::VideoRenderer* /*renderer*/, FrameReadyCallback /*callback*/,
                                         void* /*ctx*/) noexcept {
  // Linux 的帧是**轮询**取走的（nycdesk_frame_copy）：没有共享纹理需要 markFrame，
  // 也就没有「落帧回调」这件事。留成空实现而不是删掉调用点，是为了让主文件与 Windows 同形。
}

inline void DestroyRendererForTexture(media::VideoRenderer* renderer) noexcept { delete renderer; }

inline void DestroyRenderer(media::VideoRenderer* renderer) noexcept {
  media::DestroyVideoRenderer(renderer);
}

inline std::uint64_t RendererSharedHandleForTest(media::VideoRenderer* /*renderer*/) noexcept {
  return 0;  // 没有共享纹理：0 是「本平台没有这个能力」的事实，不是失败码
}

inline media::VideoRenderer* CreateRendererForTexture(std::int64_t /*token*/) noexcept {
  // Linux 不区分「按纹理创建」与「普通创建」：token 只是归属标记，渲染器就是 CPU 渲染器。
  media::VideoRenderer* renderer = nullptr;
  if (!IsOk(media::CreateVideoRenderer(&renderer))) {
    return nullptr;
  }
  return renderer;
}

inline Status CopyLatestFrame(media::VideoRenderer* renderer, std::uint8_t* out, std::size_t capacity,
                              std::uint32_t* width, std::uint32_t* height, std::uint32_t* stride,
                              std::uint64_t* sequence, std::uint64_t* timestamp_us) noexcept {
  auto* cpu = dynamic_cast<linux_media::CpuVideoRenderer*>(renderer);
  if (cpu == nullptr) {
    return Status::NotSupported;
  }
  linux_media::CpuFrameInfo info;
  const Status status = cpu->CopyLatestFrame(out, capacity, &info);
  if (width != nullptr) {
    *width = info.width;
  }
  if (height != nullptr) {
    *height = info.height;
  }
  if (stride != nullptr) {
    *stride = info.stride;
  }
  if (sequence != nullptr) {
    *sequence = info.sequence;
  }
  if (timestamp_us != nullptr) {
    *timestamp_us = info.timestamp_us;
  }
  return status;
}

inline Status VerifyEcdsaP256Signature(const std::uint8_t* /*signature*/, std::size_t /*signature_len*/,
                                       const std::uint8_t* /*digest32*/, const std::uint8_t* /*public_key_spki*/,
                                       std::size_t /*public_key_spki_len*/) noexcept {
  return Status::NotSupported;
}

#endif

}  // namespace ffi_platform
}  // namespace nycdesk

#endif  // NYCDESK_FFI_FFI_PLATFORM_HPP_
