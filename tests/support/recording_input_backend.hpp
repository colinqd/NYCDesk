// 记录型 InputBackend：把「到达平台边界」的每一次注入请求写进一个文件，**不碰任何 OS 输入**。
//
// 为什么要它（而不是看 input_stats）：`input_stats applied/rejected` 只说明策略层收下了事件，
// 不说明事件走到了平台边界——NYCD-21 的现场就是 `applied=20 rejected=0` 一切正常、目标窗口
// 零 keydown。父进程消失时的收工路径要断言的是**后一跳**：哪个扫描码被抬起、这次抬起是不是
// `ReleaseAll` 这条通道做的。
//
// 为什么记账方式必须照抄 WinInput（held 集合 + ReleaseAll 倒序抬）：本后端在验收里**代表**
// 平台层。如果它比真实后端宽容（例如把 ReleaseAll 记成一条笼统计数、或不记具体扫描码），
// 验收就又退化成"看起来没报错"——那正是这条缺口存在了这么久的原因。
//
// 为什么写文件而不是留在内存里：被验的宿主是**另一个进程**，它退出时内存记录一起没了；
// 而验收必须在"宿主已经退出之后"才敢断言。文件是唯一能跨进程、跨进程退出存活的证据。
// 每行都 flush，所以"宿主还活着时"也能被另一个进程轮询（用例据此确认按键真的按下去了，
// 再杀父进程——否则断言的是"没按下也没抬起"，同样能绿）。

#ifndef NYCDESK_TESTS_RECORDING_INPUT_BACKEND_HPP_
#define NYCDESK_TESTS_RECORDING_INPUT_BACKEND_HPP_

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/scancode.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace test {

class RecordingInputBackend final : public media::InputBackend {
 public:
  // 用 Win32 句柄而不是 std::fopen：MSVC 的 /W4 把 fopen 判成 C4996（"不安全"），
  // 而这条通道是跨进程读取的——必须显式给出共享标志（FILE_SHARE_READ），否则
  // 另一个进程在宿主还活着时读不到进展，用例就退化成"只能等它退出再看"。
  explicit RecordingInputBackend(const std::string& path) {
    file_ = ::CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
      file_ = nullptr;
    }
  }
  ~RecordingInputBackend() override {
    if (file_ != nullptr) {
      ::CloseHandle(file_);
    }
  }

  RecordingInputBackend(const RecordingInputBackend&) = delete;
  RecordingInputBackend& operator=(const RecordingInputBackend&) = delete;

  // 文件打不开就是硬失败：调用方必须据此判红，**不能**让"什么都没记"冒充"什么都没发生"。
  bool ok() const { return file_ != nullptr; }

  Status MouseAbsolute(NormPoint point, std::uint32_t display_id) override {
    Emit("mouse_abs u=%.4f v=%.4f display=%u", static_cast<double>(point.u),
         static_cast<double>(point.v), static_cast<unsigned>(display_id));
    return Status::Ok;
  }

  Status MouseRelative(RelDelta delta) override {
    Emit("mouse_rel dx=%d dy=%d", static_cast<int>(delta.dx), static_cast<int>(delta.dy));
    return Status::Ok;
  }

  Status MouseButton(protocol::MouseButton button, bool down) override {
    if (down) {
      if (std::find(buttons_.begin(), buttons_.end(), button) == buttons_.end()) {
        buttons_.push_back(button);
      }
    } else {
      buttons_.erase(std::remove(buttons_.begin(), buttons_.end(), button), buttons_.end());
    }
    Emit("mouse_button %s %s", ButtonName(button), down ? "down" : "up");
    return Status::Ok;
  }

  Status MouseWheel(std::int16_t delta) override {
    Emit("mouse_wheel delta=%d", static_cast<int>(delta));
    return Status::Ok;
  }

  Status Key(ScanCode code, bool down, Modifiers modifiers) override {
    // 与 WinInput::Key 同一条校验：拒收 0xE04B 这类"E0 前缀当高字节"的编码，
    // 否则验收会替一条我们自己都不会注入的路径背书。
    if (!IsValidScanCode(code)) {
      Emit("key_rejected scan=0x%04X", static_cast<unsigned>(code));
      return Status::InvalidArgument;
    }
    if (down) {
      if (std::find(keys_.begin(), keys_.end(), code) == keys_.end()) {
        keys_.push_back(code);
      }
    } else {
      keys_.erase(std::remove(keys_.begin(), keys_.end(), code), keys_.end());
    }
    Emit("key %s scan=0x%04X mods=0x%02X", down ? "down" : "up", static_cast<unsigned>(code),
         static_cast<unsigned>(ModsBits(modifiers)));
    return Status::Ok;
  }

  Status ReleaseAll() override {
    // 与 WinInput::ReleaseAll 同一条口径：倒序抬（后按的先松），只抬本实例按下过的。
    // 记录里先落 `release_all` 再逐键落 `key up`，验收据此区分"收工路径放的键"与
    // "管道自己的卡键看门狗补抬的键"（后者没有 release_all 前缀）。
    Emit("release_all keys=%zu buttons=%zu", keys_.size(), buttons_.size());
    for (auto it = keys_.rbegin(); it != keys_.rend(); ++it) {
      Emit("key up scan=0x%04X mods=0x00", static_cast<unsigned>(*it));
    }
    keys_.clear();
    for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
      Emit("mouse_button %s up", ButtonName(*it));
    }
    buttons_.clear();
    return Status::Ok;
  }

 private:
  static unsigned ModsBits(const Modifiers& modifiers) {
    unsigned bits = 0;
    if (modifiers.ctrl) {
      bits |= 0x01u;
    }
    if (modifiers.shift) {
      bits |= 0x02u;
    }
    if (modifiers.alt) {
      bits |= 0x04u;
    }
    if (modifiers.meta) {
      bits |= 0x08u;
    }
    return bits;
  }

  static const char* ButtonName(protocol::MouseButton button) {
    switch (button) {
      case protocol::MouseButton::Left:
        return "left";
      case protocol::MouseButton::Right:
        return "right";
      case protocol::MouseButton::Middle:
        return "middle";
      case protocol::MouseButton::X1:
        return "x1";
      case protocol::MouseButton::X2:
        return "x2";
      case protocol::MouseButton::None:
        break;
    }
    return "unknown";
  }

  void Emit(const char* format, ...) {
    if (file_ == nullptr) {
      return;
    }
    char line[256];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length <= 0) {
      return;
    }
    std::size_t size = static_cast<std::size_t>(length);
    if (size >= sizeof(line)) {
      size = sizeof(line) - 1;
    }
    line[size++] = '\n';
    DWORD written = 0;
    ::WriteFile(file_, line, static_cast<DWORD>(size), &written, nullptr);
    // 每行立即落盘：宿主还活着时另一个进程要能读到"键已经按下去了"再杀父进程，
    // 否则断言的是"没按下也没抬起"，同样能绿。
    ::FlushFileBuffers(file_);
  }

  HANDLE file_{nullptr};
  std::vector<ScanCode> keys_;
  std::vector<protocol::MouseButton> buttons_;
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_RECORDING_INPUT_BACKEND_HPP_
