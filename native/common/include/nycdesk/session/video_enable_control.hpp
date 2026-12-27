// 画面开关的请求通道（schema_rev 36，NYCD-433 任务 B）。
//
// 与 camera/audio 的 Control 同一条形态：UI 线程登记「最新意图」，会话线程每拍
// TakePending 送出去；发不出去（通道忙）MarkPending 挂回去，下一拍重发**最新值**。
// 只有一个 bool：画面没有「等待回包」的中间态（video_enable 没有应答消息，
// 开关本身就是幂等的事实），所以这里不存状态机 —— 那是界面的事。
//
// 为什么不做成 camera_control 那样的完整 Control：摄像头有 start/stop 两态 + 会换
// 设备；画面开关只有 on/off 一位，多一层抽象只会多一份要同步的真相。

#ifndef NYCDESK_SESSION_VIDEO_ENABLE_CONTROL_HPP_
#define NYCDESK_SESSION_VIDEO_ENABLE_CONTROL_HPP_

#include <mutex>
#include <string>

namespace nycdesk {
namespace session {

class VideoEnableControl {
 public:
  // UI 线程：登记最新意图（覆盖前一个没发出去的值——只有最新值有意义）。
  // detail 是给宿主日志的来源标记（"session lane off" / "cli --video-off-at"）：
  // 排障时「谁关的画面」只有这一处能说清（443 ⑨）。
  void Set(bool enabled, std::string_view detail = {}) {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
    pending_enabled_ = enabled;
    pending_detail_.assign(detail);
  }

  // 会话线程：取走待发请求；false = 没有待发的。
  bool TakePending(bool* out, std::string* detail_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_) {
      return false;
    }
    pending_ = false;
    *out = pending_enabled_;
    if (detail_out != nullptr) {
      *detail_out = pending_detail_;
    }
    return true;
  }

  // 会话线程：发送失败，挂回去下一拍重试（值可能已被 Set 覆盖为更新意图）。
  void MarkPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
  }

 private:
  std::mutex mutex_;
  bool pending_{false};
  bool pending_enabled_{true};
  std::string pending_detail_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_VIDEO_ENABLE_CONTROL_HPP_
