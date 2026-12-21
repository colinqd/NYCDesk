// 安全桌面（Winlogon）上取画面的路径选择。
//
// 为什么需要这一层：2026-12-21 窗口 4 的真机判别数据是
//
//     首帧 luma=0.0 frame=1920x1080 dc=1920x1080 screen=1920x1080 visible_windows=1
//
// dc 与 screen 尺寸一致（排除取错桌面）、visible_windows=1（排除显示器休眠），但采出来
// 是纯黑 —— 结论是 **GDI 的 BitBlt 拿不到 DWM 的合成内容**：DWM 把合成结果放在显存
// surface 里，屏幕 DC 上没有。锁屏界面（LogonUI 的 XAML）正是由 DWM 合成的，所以
// BitBlt 只能拿到黑底。
//
// 修法是换一条能拿到合成内容的路径：`PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)`
// （Win8.1+）让窗口自己把内容画进 DC，XAML/UWP 窗口走的是 DWM 的重定向 surface，
// 因此能拿到合成结果。选它而不是 DXGI Desktop Duplication：后者要在安全桌面上建
// D3D11 设备 + 复制会话，代码量与失败面都大得多，而这里只需要「一帧能看清解锁界面」。
//
// 这一层只做**判断**，不碰 Win32：路径选择与「这一帧能不能用」都能在 MinGW 单测里钉住，
// 真正的 PrintWindow/BitBlt 调用留在平台层。

#ifndef NYCDESK_UNLOCK_SECURE_CAPTURE_HPP_
#define NYCDESK_UNLOCK_SECURE_CAPTURE_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace unlock {

// 取画面的三条路径。
enum class SecureCapturePath {
  kBitBlt = 0,       // 屏幕 DC 直接拷（普通桌面够用；安全桌面上拿不到合成内容）
  kPrintWindow = 1,  // 让窗口自己画进 DC（PW_RENDERFULLCONTENT，Win8.1+）
  kDesktopDup = 2,   // DXGI Desktop Duplication：直接拿合成帧（安全桌面的正解）
};

// 这一拍该先试哪条路径。
//
// 判据按「哪条 API 真的能拿到安全桌面的合成内容」排：
//   * 普通桌面：BitBlt 一直是好的，不换路径（换过去只会多一次失败重试）；
//   * 安全桌面 + Desktop Duplication 已就绪：走 DDA —— 这是唯一**直接**拿合成帧的路径，
//     权威结论是「DDA 能采安全桌面，前提是从 SYSTEM 账户启动」（我们正是 SYSTEM 助手）；
//   * DDA 没就绪（初始化失败 / 刚被 ACCESS_LOST 打回）：退 `PrintWindow(PW_RENDERFULLCONTENT)`，
//     它让窗口自己把 DWM 重定向 surface 画进 DC，Win8.1+ 可用；
//   * 连整屏窗口都没有：退回 BitBlt（至少不比现在差）。
SecureCapturePath ChooseSecureCapturePath(bool secure_desktop, bool desktop_dup_ready,
                                          bool fullscreen_window) noexcept;

// 合成路径（DDA / PrintWindow）出来的这一帧能不能用。
//
// 为什么还要判一次：调用返回成功只代表「API 说成功」，不代表画出了东西 —— 窗口可能还没
// 画完、复制会话可能刚重建。判据用亮度：低于阈值就当没拿到，退回下一条路径。
// `min_luma` 由调用方给（与宿主侧 `capture_black` 的阈值同一口径），不在这里写死。
bool AcceptCompositedFrame(bool capture_ok, double luma, double min_luma) noexcept;

// 一帧的平均亮度（0..255）。按步长抽样：整屏 1920x1080 逐像素读一遍要几毫秒，
// 而这里只用来判「是不是黑的」，抽样 4096 个点足够。
double MeasureFrameLuma(const std::uint32_t* pixels, std::size_t width, std::size_t height,
                        std::size_t max_samples) noexcept;

// 稳定机读名（写进日志，运维 grep 用）：bitblt / printwindow / desktop_dup。
const char* SecureCapturePathName(SecureCapturePath path) noexcept;

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_SECURE_CAPTURE_HPP_
