// XTest 输入注入后端（被控端）：把会话收到的键鼠事件真正打进 X server。
//
// 为什么是 XTest 而不是 uinput / libinput：uinput 造的是**内核设备**，注入的事件会和
// 用户真实设备一样走一遍 X 的输入管线，但它需要 /dev/uinput 写权限（root 或 udev 规则），
// 而「被控端以普通用户身份长期驻留」是这个交付的硬前提。XTest 是 X 扩展，权限边界就是
// 「能不能连上这个 X server」，与用户身份一致 —— 也正是远程桌面该有的授权粒度。
//
// 坐标口径（与 Windows 端逐条对齐，数学全在 common 的 DisplayMap，本层只调用）：
//   * 归一坐标 → 物理像素：按**目标屏**算，两步（屏内归一 → 整块虚拟桌面归一）里的第一步；
//   * X11 的根坐标恒从 (0,0) 起，而 wire 的 Display 以「主屏原点」为 (0,0)（contracts §4），
//     所以注入前要把 DisplayMap 给的物理坐标平移回根坐标（加上主屏的根原点）；
//   * 相对位移不做归一化：它是「移动了多少」而不是「移到哪里」。
//
// 键盘：wire 是 PC/AT set-1 扫描码，X 的 keycode 由 XKB 的 evdev 驱动固定映射为
// `evdev 键码 + 8`。先经 keymap_evdev 把扫描码翻成 evdev 键码（那张表是唯一权威），
// 再加偏移；**不**用 XStringToKeysym 反查 —— 那受当前布局影响，远端看到的字符会随
// 被控端的键盘布局变化。
//
// 文本注入（session.text）：X11 **没有** Unicode 注入原语（XTest 只能按 keycode 注入
// 物理键），所以走「借一个没有映射的空闲 keycode → 临时把它映射成目标 keysym →
// XTest 按下抬起 → 全部打完后还原成 NoSymbol」这条路，这是 xdotool type 用的同一套办法。
//
// 为什么必须还原：被控端的键盘布局属于用户，注入完还留着一个映射到「中」的 keycode，
// 等于悄悄改了别人的键盘。还原前要留一个短暂的 settle 窗口，否则接收端处理事件时
// 映射已经变回 NoSymbol，用户看到的就是丢字（xdotool 的 --delay 就是这件事）。
//
// 布局里没有对应 keysym 的字符、以及找不到空闲 keycode 的情况，如实返回 NotSupported，
// 由上层计数并告知对端；绝不「报告成功但一个字都没打出去」。
//
// 线程模型与 X11CaptureBackend 一致：一个实例一条 X 连接，只在创建它的线程里用。

#ifndef NYCDESK_LINUX_MEDIA_INPUT_XTEST_HPP_
#define NYCDESK_LINUX_MEDIA_INPUT_XTEST_HPP_

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace linux_media {

// UTF-8 → 码点（RFC 3629 严格解码：拒绝代理区、超长编码、0x110000 以上）。
// 单独暴露成自由函数是为了能在没有 X server 的机器上钉住解码边界。
bool DecodeUtf8(std::string_view text, std::vector<std::uint32_t>* out);

// 码点 → X keysym。Latin-1 段（< 0x100）的 keysym 值就等于码点，其余走
// Unicode keysym 段 0x01000000 | 码点（X11 的 keysymdef.h 定义）。返回 0 = 不可注入。
std::uint32_t KeysymForCodepoint(std::uint32_t codepoint);

class XTestInputBackend final : public media::InputBackend {
 public:
  XTestInputBackend();
  ~XTestInputBackend() override;

  XTestInputBackend(const XTestInputBackend&) = delete;
  XTestInputBackend& operator=(const XTestInputBackend&) = delete;

  // 显式建连并检查 XTest 扩展。失败时后续每个注入调用都返回同一个错误，
  // **不会**悄悄退化成「报告成功但什么也没做」。
  // 为什么要显式这一步：宿主启动时就要在日志里说清「本机能不能注入」，
  // 而不是等第一条输入到了才发现（那时用户已经在点屏幕了）。
  Status Init();

  Status MouseAbsolute(NormPoint point, std::uint32_t display_id = 0) override;
  Status MouseRelative(RelDelta delta) override;
  Status MouseButton(protocol::MouseButton button, bool down) override;
  Status MouseWheel(std::int16_t delta) override;
  Status MouseWheelX(std::int16_t delta) override;
  Status Key(ScanCode code, bool down, Modifiers modifiers) override;
  // 文本注入。整段要么全打出去、要么在**第一个失败的字符**上返回错误（已打出去的不回滚：
  // 回滚只能靠退格，那会把焦点窗口里的内容改第二次）。
  Status Text(std::string_view utf8) override;
  Status ReleaseAll() override;

  // 已建连且 XTest 可用。未 Init 时为 false（不会隐式建连：见 Init 的理由）。
  bool ready() const noexcept;

  // 最近一次建连/注入失败的可读原因（诊断用）。
  const char* detail() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_INPUT_XTEST_HPP_
