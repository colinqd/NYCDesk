// 滚轮两轴的符号换算（win_media 平台层，MSVC ctest 用例）。
//
// 为什么这条必须存在：`SendInput` 本身在 ctest 里断言不了（它真的往系统里注入），
// 能断言的是**喂给 mouseData 的那个数**。而「横向要不要取反」正是 2026-11-28 主控端报的
// 「双指左右方向反了」在宿主侧的镜像——协议定的是「正值 = 内容跟手（下/右）」，
// Win32 定的却是「正值 = 滚轮上/右转 = 内容下/左移」，纵向两条约定恰好对齐、横向相反。
// 这条用例把两边都钉住，同时钉住「mouseData 是有符号 LONG」这件事（负值不能被当成 +65280）。
//
// 换算的唯一实现是 `wheel_axis.hpp` 里的四个 constexpr；`input_win.cpp`（注入）与
// `local_input_win.cpp`（采集）都只能从这里取，不许各自再写一份取反。

#include "../wheel_axis.hpp"

#include <windows.h>  // LONG：mouseData 的语义类型，只为了验符号扩展

#include <cstdint>
#include <cstdio>

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using nycdesk::media::win::HWheelMouseDataFromWire;
using nycdesk::media::win::HWheelWireFromRaw;
using nycdesk::media::win::WheelMouseDataFromWire;
using nycdesk::media::win::WheelWireFromRaw;

}  // namespace

int main() {
  // 纵向：协议与 Win32 同向，恒等。翻转它会让「双指下滑」变成向上滚。
  Check(WheelMouseDataFromWire(120) == 120, "wheel +120 应原样进 mouseData");
  Check(WheelMouseDataFromWire(-120) == -120, "wheel -120 应保持负号（鼠标向上滚）");
  Check(WheelMouseDataFromWire(0) == 0, "wheel 0 应原样");

  // 横向：协议「正 = 内容右移」→ Win32「正 = 向右转 = 内容左移」，必须取反。
  // 不取反的表现就是「双指往右拖，远端画面往左跑」。
  Check(HWheelMouseDataFromWire(120) == -120, "hwheel +120（内容右移）→ mouseData -120（向左滚）");
  Check(HWheelMouseDataFromWire(-240) == 240, "hwheel -240（内容左移）→ mouseData +240（向右滚）");
  Check(HWheelMouseDataFromWire(0) == 0, "hwheel 0 应原样");

  // mouseData 是 DWORD 装的**有符号** LONG：按 LONG 扩符号再转 DWORD 才不会变成 +65280。
  Check(static_cast<std::int32_t>(static_cast<std::uint32_t>(
            static_cast<LONG>(HWheelMouseDataFromWire(120)))) == -120,
        "负 mouseData 经 LONG→DWORD→int32 往返仍是 -120（符号扩展正确）");

  // 采集方向（被控端反向控制主控端）：Raw Input 的 usButtonData 正 = 向右转，
  // 换算回协议要取反，否则反控时横向又是反的。
  Check(HWheelWireFromRaw(120) == -120, "raw hwheel +120 → 协议 -120（内容左移）");
  Check(HWheelWireFromRaw(-120) == 120, "raw hwheel -120 → 协议 +120（内容右移）");
  Check(WheelWireFromRaw(120) == 120, "raw wheel +120 → 协议 +120（纵向同向）");
  Check(WheelWireFromRaw(-120) == -120, "raw wheel -120 → 协议 -120");

  if (g_failures != 0) {
    std::fprintf(stderr, "FAIL: wheel_axis %d 项\n", g_failures);
    return 1;
  }
  std::printf("PASS: wheel_axis\n");
  return 0;
}
