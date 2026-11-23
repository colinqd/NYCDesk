// 给探针/集成测试用的钩子与诊断读数 —— 不是产品接口。
//
// 这里的东西之所以必须存在，是因为冻结契约（nycdesk/media/interfaces.hpp）**没有**给探针留口子：
// 契约里的 CaptureBackend 只有 level/Init/Acquire/Release/EnumerateDisplays/Shutdown，
// 拿不到「为什么这次 Init 失败了」的原始 HRESULT，也拿不到 WGC 会话的边框/光标状态。
// 而 G0 的失败原因恰恰必须写具体错误码（docs 的 HIL README：不允许只写「失败了」）。
//
// 两条纪律：
//   1. 产品路径**不许**依赖本文件：Session 只用 nycdesk::media 契约；
//   2. 这里的每个读数都必须是「平台层自己的状态」，不许在这里做判断/翻译成结论 ——
//      翻译在探针里（例如「0x80070005 = 拒绝访问 = 锁定会话/安全桌面」）。
//
// 契约缺口（另见 reports/stage-c-gcad0-local.md「契约缺口」一节）：
//   * CaptureRequest 没有窗口句柄 → WGC 窗口级捕获无法通过公共接口指定目标（本文件补了注入点）；
//   * CaptureBackend 没有 last_error() → 失败原因只能靠这个旁路读出来；
//   * 建议 v2 契约加 `CaptureRequest.target_window` 与 `CaptureBackend::last_status_detail()`。

#ifndef NYCDESK_WIN_MEDIA_WIN_PROBE_HOOKS_HPP_
#define NYCDESK_WIN_MEDIA_WIN_PROBE_HOOKS_HPP_

#include <windows.h>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {
namespace win {

// ---------------------------------------------------------------------------
// WGC 窗口捕获目标
// ---------------------------------------------------------------------------
// 直接指定窗口句柄。下一次 WgcCapture(window_mode=true)::Init 会用它。
// 句柄归调用方所有，本层只读不释放；窗口在抓帧过程中被销毁 → Acquire 返回 IoError。
Status SetWgcWindowTarget(HWND window) noexcept;

// 按标题查窗口（先精确匹配，再忽略大小写的子串匹配；只看可见、无 owner 的顶层窗口）。
Status SetWgcWindowTargetByTitle(const wchar_t* title) noexcept;

void ClearWgcWindowTarget() noexcept;

// 当前目标（未设置返回 nullptr）。
HWND GetWgcWindowTarget() noexcept;

// ---------------------------------------------------------------------------
// 会话状态读数
// ---------------------------------------------------------------------------
// 上一次 WGC 会话是否仍然带着系统绘制的黄色边框。
// Win11 22H2 起 `IsBorderRequired=false` 需要 GraphicsCaptureAccess 授权；没有授权时调用
// 会失败但不会弹窗 —— 画面里就多一圈黄框。有这个读数才能如实写「边框已关 / 授权缺失」，
// 而不是写一句无法复核的「我们尝试关掉了」。
bool LastWgcSessionBorderRequired() noexcept;

// ---------------------------------------------------------------------------
// 最近一次失败：阶段 + HRESULT
// ---------------------------------------------------------------------------
// stage 是发生失败的**具体调用**（"CreateForMonitor" / "DuplicateOutput" /
// "AcquireNextFrame" / "StartCapture" …），hr 是原始 HRESULT（0 表示还没有失败）。
// 用途：把「NotSupported」这一层抽象还原成 0x887A0004（DXGI_ERROR_UNSUPPORTED，跨适配器）
// 与 0x80070005（E_ACCESSDENIED，锁定会话/安全桌面）这类可判断的证据。
const wchar_t* LastCaptureStage() noexcept;
long LastCaptureHresult() noexcept;

}  // namespace win
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_WIN_PROBE_HOOKS_HPP_
