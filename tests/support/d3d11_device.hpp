// 测试用的 D3D11 设备夹具（需要真 GPU 的 win_media 用例共用）。
//
// 为什么放在 tests/support：win_media 是平台层，LOC 有硬上限（rules.toml 的 platform_max_loc），
// 而这段是夹具不是产品逻辑，与同目录的 check.hpp 同一定位。
//
// 为什么只挑硬件适配器：CI 的 windows runner 只有 WARP，`D3D11CreateDevice` 会成功、
// 但 VideoProcessor 不可用（2026-12-10 实测：第一帧 Scale 返回 NotSupported）。拿 WARP 往下跑
// 只会得到一条与代码无关的红，所以这里把「有没有硬件 GPU」一次判清楚，调用方据此 SKIP。

#ifndef NYCDESK_TESTS_SUPPORT_D3D11_DEVICE_HPP_
#define NYCDESK_TESTS_SUPPORT_D3D11_DEVICE_HPP_

#ifdef _WIN32

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdio>

namespace nycdesk {
namespace test_support {

struct D3d11Device {
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  // 选中了谁（名字 + vendor + software 标记），调用方在 SKIP 原因里带上它。
  char adapter[200] = {};

  bool Create() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> hardware;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
      for (UINT index = 0; hardware == nullptr; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> candidate;
        if (factory->EnumAdapters1(index, candidate.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
          break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(candidate->GetDesc1(&desc))) {
          continue;
        }
        const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == 0x1414;
        std::fprintf(stderr, "adapter index=%u vendor=0x%04x software=%d name=%ls\n", index, desc.VendorId,
                     software ? 1 : 0, desc.Description);
        if (!software) {
          hardware = candidate;
          std::snprintf(adapter, sizeof(adapter), "%.120ls vendor=0x%04x software=0", desc.Description,
                        desc.VendorId);
        }
      }
    }
    if (hardware == nullptr) {
      std::fprintf(stderr, "adapter none: 没有硬件适配器（只有 WARP/软件渲染）\n");
      return false;
    }
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(hardware.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        device.ReleaseAndGetAddressOf(), &level,
                                        context.ReleaseAndGetAddressOf());
    if (FAILED(hr) || device == nullptr) {
      std::fprintf(stderr, "adapter %s: D3D11CreateDevice 失败 hr=0x%08lx\n", adapter,
                   static_cast<unsigned long>(hr));
      return false;
    }
    std::fprintf(stderr, "adapter %s\n", adapter);
    return true;
  }
};

}  // namespace test_support
}  // namespace nycdesk

#endif  // _WIN32

#endif  // NYCDESK_TESTS_SUPPORT_D3D11_DEVICE_HPP_
