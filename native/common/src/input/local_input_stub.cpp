// LocalInputSource 的**脚本回放**参考实现（W1.5）。
//
// 复用 `--input-script` 的现成格式：每行一条 protocol::Input JSON（空行与 # 注释跳过）。
// 用途：没有真实键鼠钩子的机器（CI / 无头服务器 / Windows 服务会话）上也能跑
// 「viewer 采集 → 会话上行 → host 注入」链路的契约测试。
//
// 行为约定：
//   * Start 时一次性解析整个脚本；任何一行非法 → 返回错误且**不**进入捕获状态（不留半截状态）。
//   * 事件在 Start 内按文件顺序同步投递，因此顺序断言是确定性的（不依赖时钟）。
//   * Stop 幂等；ReleaseAll 发送一条 kind=ReleaseAll 的事件并回到未捕获状态。

#include <cctype>
#include <fstream>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/input/local_input.hpp"
#include "nycdesk/protocol_codec_gen.hpp"

namespace nycdesk {
namespace media {
namespace {

std::string TrimLine(const std::string& line) {
  std::size_t begin = 0;
  while (begin < line.size() && std::isspace(static_cast<unsigned char>(line[begin])) != 0) {
    ++begin;
  }
  std::size_t end = line.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(line[end - 1])) != 0) {
    --end;
  }
  return line.substr(begin, end - begin);
}

LocalInputEvent ToLocalEvent(const protocol::Input& input) {
  LocalInputEvent event;
  event.kind = input.kind;
  event.x_norm = input.x_norm;
  event.y_norm = input.y_norm;
  event.dx = input.dx;
  event.dy = input.dy;
  event.button = input.button;
  event.down = input.down;
  event.wheel = input.wheel;
  event.hwheel = input.hwheel;
  event.scan_code = input.scan_code;
  event.modifiers = input.modifiers;
  // 脚本没有时间戳（wire 里也没有）；0 = "回放时刻"，不许伪造顺序之外的时间。
  event.timestamp_us = 0;
  return event;
}

class ScriptLocalInputSource final : public LocalInputSource {
 public:
  explicit ScriptLocalInputSource(std::string script_path) : script_path_(std::move(script_path)) {}

  Status Start(Sink sink, void* ctx) override {
    if (capturing_) {
      return Status::Busy;  // 不得静默重建第二套采集
    }
    if (sink == nullptr) {
      return Status::InvalidArgument;
    }

    std::vector<LocalInputEvent> events;
    const Status loaded = Load(script_path_, &events);
    if (!IsOk(loaded)) {
      return loaded;
    }

    sink_ = sink;
    ctx_ = ctx;
    capturing_ = true;
    for (const LocalInputEvent& event : events) {
      sink_(ctx_, event);
    }
    return Status::Ok;
  }

  void Stop() override {
    // 幂等：失焦/断线/析构可能连着调。
    capturing_ = false;
  }

  Status ReleaseAll() override {
    if (capturing_) {
      LocalInputEvent release;
      release.kind = protocol::InputKind::ReleaseAll;
      if (sink_ != nullptr) {
        sink_(ctx_, release);
      }
      capturing_ = false;
    }
    return Status::Ok;
  }

  bool capturing() const override { return capturing_; }

 private:
  static Status Load(const std::string& path, std::vector<LocalInputEvent>* events) {
    std::ifstream file(path);
    if (!file) {
      return Status::NotFound;
    }
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(file, line)) {
      ++line_number;
      const std::string trimmed = TrimLine(line);
      if (trimmed.empty() || trimmed[0] == '#') {
        continue;
      }
      protocol::Input input;
      const Status status = protocol::DecodeInputEx(trimmed, &input);
      if (!IsOk(status)) {
        (void)line_number;  // 具体行号由会话层日志补充；这里只保证整体拒绝
        return status;
      }
      events->push_back(ToLocalEvent(input));
    }
    return Status::Ok;
  }

  std::string script_path_;
  Sink sink_{nullptr};
  void* ctx_{nullptr};
  bool capturing_{false};
};

}  // namespace

// 与 CreateVideoRenderer 同理：**不定义** CreateLocalInputSource（平台导出符号），
// common 只提供参考实现。
Status CreateScriptLocalInputSource(const std::string& script_path, LocalInputSource** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (script_path.empty()) {
    return Status::InvalidArgument;
  }
  auto* source = new (std::nothrow) ScriptLocalInputSource(script_path);
  if (source == nullptr) {
    return Status::Internal;
  }
  *out = source;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
