// 安全桌面取画面路径的纯逻辑用例。
//
// 红证：2026-12-21 窗口 4 的真机数据 `首帧 luma=0.0 frame=1920x1080 dc=1920x1080
// screen=1920x1080 visible_windows=1` —— dc/screen 尺寸一致（排除取错桌面）、
// visible_windows=1（排除显示器休眠），采出来却是纯黑，说明 GDI BitBlt 拿不到 DWM 的
// 合成内容。下面第一条断言就是「安全桌面上有整屏窗口时必须走 PrintWindow」，
// 旧实现（只有 BitBlt）在这条上必红。
#include "mini_test.hpp"
#include "nycdesk/unlock/secure_capture.hpp"

#include <cstdint>
#include <vector>

namespace {

using nycdesk::unlock::AcceptCompositedFrame;
using nycdesk::unlock::ChooseSecureCapturePath;
using nycdesk::unlock::FrameUsableAsBaseline;
using nycdesk::unlock::MeasureFrameLuma;
using nycdesk::unlock::MeasureFrameSpread;
using nycdesk::unlock::SecureCapturePath;
using nycdesk::unlock::SecureCapturePathName;

}  // namespace

// 安全桌面上必须换路径：BitBlt 拿不到合成内容（DWM 不合成安全桌面）。
// 权威结论：DXGI Desktop Duplication **能**采安全桌面，前提是从 SYSTEM 账户启动 ——
// 我们正是 SYSTEM 助手，所以它是首选；PrintWindow 是它没就绪时的退路。
TEST(unlock_secure_capture_prefers_desktop_dup_on_secure_desktop) {
  // 现场那一拍：安全桌面 + DDA 就绪 → 必须走 DDA（唯一直接拿合成帧的路径）。
  CHECK(ChooseSecureCapturePath(true, true, true) == SecureCapturePath::kDesktopDup);
  // DDA 没就绪但有整屏窗口：退 PrintWindow。
  CHECK(ChooseSecureCapturePath(true, false, true) == SecureCapturePath::kPrintWindow);
  // DDA 没就绪、也没有整屏窗口：退回 BitBlt（不比现在差）。
  CHECK(ChooseSecureCapturePath(true, false, false) == SecureCapturePath::kBitBlt);
  // 普通桌面：BitBlt 一直是好的，不换路径（换过去只会多一次失败重试）。
  CHECK(ChooseSecureCapturePath(false, true, true) == SecureCapturePath::kBitBlt);
  CHECK(ChooseSecureCapturePath(false, false, false) == SecureCapturePath::kBitBlt);

  CHECK_EQ(std::string(SecureCapturePathName(SecureCapturePath::kDesktopDup)),
           std::string("desktop_dup"));
  CHECK_EQ(std::string(SecureCapturePathName(SecureCapturePath::kPrintWindow)),
           std::string("printwindow"));
  CHECK_EQ(std::string(SecureCapturePathName(SecureCapturePath::kBitBlt)), std::string("bitblt"));
}

// PrintWindow 返回 TRUE 不等于画出了东西：黑帧必须退回 BitBlt，不能把黑图当成功。
TEST(unlock_secure_capture_rejects_black_composited_frame) {
  constexpr double kMinLuma = 8.0;
  // 窗口 4 实测的解锁界面亮度（35.3）远高于阈值：可用。
  CHECK(AcceptCompositedFrame(true, 35.3, kMinLuma));
  // 纯黑：PrintWindow 说成功也不算。
  CHECK(!AcceptCompositedFrame(true, 0.0, kMinLuma));
  // 刚好等于阈值不算（阈值是「黑」的上界，不是「可用」的下界）。
  CHECK(!AcceptCompositedFrame(true, kMinLuma, kMinLuma));
  // 调用本身失败：亮度再高也不算。
  CHECK(!AcceptCompositedFrame(false, 35.3, kMinLuma));
}

// 亮度抽样：全黑 0、全白 255、半亮 128，且抽样步长不影响结论。
TEST(unlock_secure_capture_measures_luma) {
  std::vector<std::uint32_t> black(64 * 64, 0xFF000000u);
  CHECK(MeasureFrameLuma(black.data(), 64, 64, 4096) < 0.001);

  std::vector<std::uint32_t> white(64 * 64, 0xFFFFFFFFu);
  CHECK(MeasureFrameLuma(white.data(), 64, 64, 4096) > 254.9);

  std::vector<std::uint32_t> grey(64 * 64, 0xFF808080u);
  const double luma = MeasureFrameLuma(grey.data(), 64, 64, 4096);
  CHECK(luma > 127.9 && luma < 128.1);

  // 抽样上限小于像素数时也要给出同一个结论（这里只判「不是黑的」）。
  CHECK(MeasureFrameLuma(white.data(), 64, 64, 16) > 254.9);
  // 空输入不崩，返回 0。
  CHECK(MeasureFrameLuma(nullptr, 0, 0, 4096) < 0.001);
}

// 纯黑帧不能当「前后两帧比像素」的基线。
//
// 红证（2026-12-22 15:59 真机）：`口令注入 path=scancode landed=0 changed_px=0 probe=1`
// 看起来是「字符没进框」，而那一帧 `unlock_pre` 的 spread 只有 2.09 —— 两张黑图比出来
// 当然是 0。同一台机器 15:17 成功那次 spread=27.33、changed_px=413。
// 所以判据必须是「基线有内容」，否则 `landed=0` 是个假结论。
TEST(unlock_secure_capture_rejects_black_baseline) {
  // 纯黑：spread=0，不能当基线。
  std::vector<std::uint32_t> black(64 * 64, 0xFF000000u);
  CHECK(MeasureFrameSpread(black.data(), 64, 64, 4096) == 0.0);
  CHECK(!FrameUsableAsBaseline(black.data(), 64, 64, 3.0));

  // 有内容：左半黑右半白，spread 很大，能当基线。
  std::vector<std::uint32_t> split(64 * 64, 0xFF000000u);
  for (std::size_t y = 0; y < 64; ++y) {
    for (std::size_t x = 32; x < 64; ++x) {
      split[y * 64 + x] = 0xFFFFFFFFu;
    }
  }
  CHECK(MeasureFrameSpread(split.data(), 64, 64, 4096) > 100.0);
  CHECK(FrameUsableAsBaseline(split.data(), 64, 64, 3.0));

  // 空缓冲：一律不可用（不能因为「没数据」就当成「有内容」）。
  CHECK(!FrameUsableAsBaseline(nullptr, 0, 0, 3.0));
}
