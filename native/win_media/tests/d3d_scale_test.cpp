// GPU 缩放快路的**所有权**契约（NYCD-136）。
//
// 现场：真机上拖/缩一分钟左右，宿主以 0xc0000005 死掉，事件日志写「故障模块 unknown /
// 故障偏移 0x2」—— CPU 跳到地址 2 去取指，典型的「拿一个已释放的 COM 对象去调虚函数」。
// 转储里那条线程压着 d3d11.dll 与 nvwgf2umx.dll（NVIDIA UMD）的帧，日志里
// `capture_diag ... stage=gpu_scale status=ready` 说明这条快路在跑。
//
// 断言的是 d3d_scale.hpp:36 那句契约：「结果纹理交给 *out（**本对象持有**，下一次 Scale
// 前有效）」。调用方（capture_wgc.cpp 的 `ComPtr<ID3D11Texture2D> scaled` + GetAddressOf）
// 把它当成"我拿到的所有权"，于是每帧析构时把别人持有的纹理 Release 一次 —— 引用计数被
// 逐帧吃掉，纹理与输出视图在用着的时候被销毁，下一次 Blt 就是对已释放对象的调用。
//
// 这条用例只碰 D3D11（不碰 WGC、不碰桌面），所以在锁屏/无人值守的机器上也能跑：
// 这正是它要能做到的事 —— 现场那种"跑一分钟才炸"的两帧窗口，靠真机碰运气是抓不住的。
//
// 红/绿口径（两条都要成立才算这条路径是好的）：
//   * 连续 N 帧 Scale 全部返回 Ok（坏东西不存在）；
//   * 第一帧的输出尺寸、像素值正确（好东西确实存在 —— 否则"Blt 没跑"也能让上一条绿）。

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>

#include "../d3d_scale.hpp"
#include "check.hpp"
#include "d3d11_device.hpp"

using Microsoft::WRL::ComPtr;
using nycdesk::Status;
using nycdesk::IsOk;
using nycdesk::test_support::Check;
using nycdesk::media::win::D3dFrameDownscaler;

namespace {

constexpr std::uint32_t kSrcWidth = 1920;
constexpr std::uint32_t kSrcHeight = 1080;
// 与现场一致的两组输出尺寸（日志里来回切的就是这两个）。
constexpr std::uint32_t kOutAWidth = 1080;
constexpr std::uint32_t kOutAHeight = 1072;
constexpr std::uint32_t kOutBWidth = 1080;
constexpr std::uint32_t kOutBHeight = 1014;

struct Scene {
  nycdesk::test_support::D3d11Device gpu;
  ComPtr<ID3D11Texture2D> source;
  RECT region{0, 0, static_cast<LONG>(kSrcWidth), static_cast<LONG>(kSrcHeight)};
};

// 场景结论。NoHardwareGpu / NoVideoProcessor 都是**环境**结论（跳过），Broken 才是代码问题。
enum class SceneStatus { kOk, kNoHardwareGpu, kBroken };

// 只用**硬件**适配器（选择逻辑在 tests/support/d3d11_device.hpp）：这条用例钉的是 GPU 缩放
// 快路的所有权契约，WARP 上 VideoProcessor 不可用，拿它往下跑只会得到一条与代码无关的红。
SceneStatus BuildScene(Scene* scene) {
  if (!scene->gpu.Create()) {
    return SceneStatus::kNoHardwareGpu;
  }

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = kSrcWidth;
  desc.Height = kSrcHeight;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(scene->gpu.device->CreateTexture2D(&desc, nullptr, scene->source.ReleaseAndGetAddressOf()))) {
    std::fprintf(stderr, "adapter %s: 源纹理建不起来\n", scene->gpu.adapter);
    return SceneStatus::kBroken;
  }

  // 填一个确定的颜色：Blt 之后读回来要能认出"确实缩过这张图"，
  // 否则一条"什么都不做也返回 Ok"的实现同样能让后面的断言全绿。
  D3D11_RENDER_TARGET_VIEW_DESC view_desc{};
  view_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  view_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  ComPtr<ID3D11RenderTargetView> view;
  if (FAILED(scene->gpu.device->CreateRenderTargetView(scene->source.Get(), &view_desc,
                                                   view.ReleaseAndGetAddressOf()))) {
    std::fprintf(stderr, "adapter %s: 源纹理的 RTV 建不起来\n", scene->gpu.adapter);
    return SceneStatus::kBroken;
  }
  const FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  scene->gpu.context->ClearRenderTargetView(view.Get(), color);
  scene->gpu.context->Flush();
  return SceneStatus::kOk;
}

// 读一次引用计数（AddRef 再 Release 不改语义，只是把它读出来）。
ULONG RefCount(IUnknown* object) {
  if (object == nullptr) {
    return 0;
  }
  object->AddRef();
  return object->Release();
}

bool ReadPixel(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture,
               std::uint32_t x, std::uint32_t y, std::uint8_t out_bgra[4]) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.ReleaseAndGetAddressOf()))) {
    return false;
  }
  context->CopyResource(staging.Get(), texture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
    return false;
  }
  const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch +
                    static_cast<std::size_t>(x) * 4u;
  std::memcpy(out_bgra, row, 4);
  context->Unmap(staging.Get(), 0);
  return true;
}

}  // namespace

int main() {
  Scene scene;
  const SceneStatus built = BuildScene(&scene);
  if (built != SceneStatus::kOk) {
    // 判定只用真实探测结果（枚举到的适配器 + D3D11CreateDevice 的返回），不靠环境变量开闸：
    // CI 的 windows runner 只有 WARP，那时这条用例是**没跑**，不是失败。reason 用固定词并带
    // 适配器信息，日志与 annotation 里能一眼搜到「在哪块卡上、为什么跳过」。
    if (built == SceneStatus::kNoHardwareGpu) {
      std::fprintf(stderr, "SKIP reason=no-hardware-gpu adapter=%s\n", scene.gpu.adapter);
      return 77;  // ctest 的 skip 口径（CMakeLists 里登记了 SKIP_RETURN_CODE）
    }
    // 硬件适配器在、但源纹理或 RTV 建不起来：这不是「环境缺 GPU」，是契约问题，必须红。
    Check(false, "硬件适配器拿到了，但场景（源纹理/RTV）建不起来");
    return nycdesk::test_support::Finish("d3d_scale");
  }
  D3dFrameDownscaler scaler;

  // ---- 第 1 帧：与 capture_wgc.cpp 的调用点逐字同形（ComPtr + GetAddressOf）----
  //
  // 这里**故意**照着现场那份代码写：用例要钉的正是「这样写会不会把别人的对象释放掉」。
  {
    ComPtr<ID3D11Texture2D> scaled;
    const Status status = scaler.Scale(scene.gpu.device.Get(), scene.gpu.context.Get(), scene.source.Get(),
                                       scene.region, kOutAWidth, kOutAHeight,
                                       scaled.GetAddressOf());
    if (status == Status::NotSupported) {
      // 硬件适配器在，但驱动不给 VideoProcessor（部分虚拟 GPU / 精简驱动）。这是环境结论，
      // 与「代码把缩放写坏了」不是一回事；只有第一帧就报 NotSupported 才按环境处理，
      // 之后的帧再报就照常判红 —— 那属于本次改动引入的回归。
      std::fprintf(stderr, "SKIP reason=no-video-processor adapter=%s\n", scene.gpu.adapter);
      return 77;
    }
    Check(IsOk(status), "第一次 Scale 必须成功（GPU 缩放快路可用）");
    Check(scaled != nullptr, "第一次 Scale 必须交出输出纹理");
    if (scaled != nullptr) {
      D3D11_TEXTURE2D_DESC desc{};
      scaled->GetDesc(&desc);
      Check(desc.Width == kOutAWidth && desc.Height == kOutAHeight,
            "输出尺寸必须等于请求的目标尺寸（不是整帧）");
      std::uint8_t pixel[4] = {0, 0, 0, 0};
      Check(ReadPixel(scene.gpu.device.Get(), scene.gpu.context.Get(), scaled.Get(),
                      kOutAWidth / 2, kOutAHeight / 2, pixel),
            "输出纹理必须可读回");
      // ClearRenderTargetView 的 (0.25,0.5,0.75) → BGRA (191,128,64)。
      // 允许 ±8：视频处理器的 RGB 往返有量化，但整屏发灰那类"范围/矩阵"错误远大于这个窗口。
      Check(pixel[0] > 183 && pixel[0] < 200, "缩过的像素 B 通道必须与源一致（±8）");
      Check(pixel[1] > 120 && pixel[1] < 136, "缩过的像素 G 通道必须与源一致（±8）");
      Check(pixel[2] > 56 && pixel[2] < 72, "缩过的像素 R 通道必须与源一致（±8）");
    }
    // 到这里 `scaled` 析构 —— 现场那份代码就是在这一行把别人的纹理 Release 掉的。
  }

  // ---- 第 2..N 帧：交替两组尺寸（现场就是这样来回切的）----
  //
  // 判据只看**每一帧都还得成**：引用计数被逐帧吃掉之后，输出纹理在第 3 帧左右被销毁，
  // 之后 Blt 拿着一个已释放的输出视图，要么返回失败、要么在驱动里炸。
  std::uint64_t ok_frames = 0;
  // 每一帧拿到的一定是同一块内部纹理，所以「调用方持着它时」的引用计数必须**逐帧不变**。
  // 少 1 = 有人替别人 Release 了（现场那份代码的病）；多 1 = 谁忘了 Release。
  // 单看 Blt 是否报错不够：有些驱动对失效的输出视图不报错，只是画面从此是旧的。
  ULONG refcount_first = 0;
  ULONG refcount_last = 0;
  for (int frame = 2; frame <= 12; ++frame) {
    const bool use_a = (frame % 2) == 0;
    ComPtr<ID3D11Texture2D> scaled;
    const Status status =
        scaler.Scale(scene.gpu.device.Get(), scene.gpu.context.Get(), scene.source.Get(), scene.region,
                     use_a ? kOutAWidth : kOutBWidth, use_a ? kOutAHeight : kOutBHeight,
                     scaled.GetAddressOf());
    // 逐帧打进度是刻意的：这一条的红是**崩溃**而不是返回失败，进程死了就没有后文，
    // 只有「死在第几帧」能留给下一个人。
    std::fprintf(stderr, "scale frame=%d %s out=%ux%u refcount=%lu\n", frame,
                 nycdesk::StatusName(status), use_a ? kOutAWidth : kOutBWidth,
                 use_a ? kOutAHeight : kOutBHeight, RefCount(scaled.Get()));
    std::fflush(stderr);
    if (!IsOk(status)) {
      break;
    }
    if (scaled != nullptr) {
      const ULONG now = RefCount(scaled.Get());
      if (refcount_first == 0) {
        refcount_first = now;
      }
      refcount_last = now;
    }
    ++ok_frames;
  }
  Check(ok_frames == 11, "连续 12 帧（两组尺寸交替）必须每帧都成功 —— 输出视图不能在帧间被释放掉");
  Check(refcount_first != 0 && refcount_first == refcount_last,
        "调用方持着输出纹理时，引用计数必须逐帧不变（少 1 = 有人替别人 Release 了）");

  return nycdesk::test_support::Finish("d3d_scale");
}
