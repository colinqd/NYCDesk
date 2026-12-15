#ifndef RUNNER_RENDER_FALLBACK_PANEL_H_
#define RUNNER_RENDER_FALLBACK_PANEL_H_

#include <windows.h>

#include <string>

// 渲染兜底界面（NYCD-262）：整块客户区一块 GDI 面板 + 一个「重新检测渲染」按钮。
//
// 为什么最后一级必须是 GDI：Flutter 的内容经 ANGLE→D3D11 交给 DWM 合成，如果这条链在
// 某种显示拓扑下不呈现，**进程内没有任何办法把已经画好的帧取回来**（raster 结果只在
// 引擎的 GL 纹理里，客户端包装层不导出）。所以「保证用户看到东西」只剩一条路：用 GDI
// 自己画。它不是产品界面，但它把「一块无法解释的空白窗口」变成「一句能带走的诊断」。
//
// 为什么是面板而不是 MessageBox：MessageBox 会阻塞消息循环，用户点掉之前整个程序冻住；
// 而这块面板是普通子窗口，Flutter 侧照常收消息，重试按钮还能把渲染救回来。
class RenderFallbackPanel {
 public:
  enum class Command {
    kNone = 0,
    kRetry = 1,
  };

  RenderFallbackPanel() = default;
  ~RenderFallbackPanel();
  RenderFallbackPanel(const RenderFallbackPanel&) = delete;
  RenderFallbackPanel& operator=(const RenderFallbackPanel&) = delete;

  // 覆盖父窗口整块客户区，并压在 |cover| 之上（通常是 FlutterView）。
  void Show(HWND parent, HWND cover, const std::wstring& text);
  void Hide();
  bool visible() const { return panel_ != nullptr; }
  HWND handle() const { return panel_; }

  // 父窗口尺寸/DPI 变化后重新铺满客户区。
  void Reposition();
  // 父窗口收到 WM_COMMAND 时转进来；命中按钮返回 kRetry。
  Command OnCommand(WPARAM wparam);
  // 父窗口收到 WM_CTLCOLORSTATIC 时转进来；不是本面板就返回 nullptr。
  HBRUSH OnCtlColor(HDC dc, HWND control);

 private:
  void DestroyChildren();

  HWND parent_ = nullptr;
  HWND panel_ = nullptr;
  HWND retry_ = nullptr;
  HBRUSH background_ = nullptr;
  HFONT font_ = nullptr;
  HFONT retry_font_ = nullptr;
};

#endif  // RUNNER_RENDER_FALLBACK_PANEL_H_
