// 采集侧的 PCM 环形缓冲（schema_rev 24，NYCD-154）。
//
// 为什么放在 common 而不是平台层：这段算术（攒够一块给别人取、超容量丢最旧、丢了多少要能说）
// 与操作系统无关，WASAPI 和任何别的采集源都要一模一样的语义。留在平台层会让每个平台的实现
// 各自演化出一份「容量/丢弃」口径不同的代码，而且平台目录有 LOC 上限、只该装 OS API 调用。
//
// 线程语义：**一个采集线程 push、另一个线程 take**（WASAPI 的回调线程与宿主主循环），
// 所以内部有锁；两边的临界区都只有一次 vector 操作，不构成瓶颈。
//
// 为什么丢了要计数：主控端听到的是「越来越滞后」还是「偶尔一顿」，取决于这里丢没丢、
// 丢了多少。没有计数就只能猜，而猜错的处置方向正好相反。

#ifndef NYCDESK_MEDIA_AUDIO_PCM_RING_HPP_
#define NYCDESK_MEDIA_AUDIO_PCM_RING_HPP_

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace nycdesk {
namespace media {

class AudioPcmRing {
 public:
  // capacity_frames = 能攒多少**帧**（单声道，一帧一个 int16）。0 表示暂时不收。
  explicit AudioPcmRing(std::size_t capacity_frames = 0);

  // 重新设定容量并清空（换设备/重开会话）。已经攒的数据属于上一路，不带走。
  void Reset(std::size_t capacity_frames);

  // 采集线程：追加样本。超过容量时丢**最旧**的 —— 丢旧的等于追延迟，丢新的等于让声音
  // 永远停在过去某一刻（用户会听到「越说越远」）。
  void Push(const std::int16_t* samples, std::size_t count);

  // 取走恰好 frames 个样本。不够返回 false（「这一拍还没攒够」不是错误）。
  bool Take(std::size_t frames, std::vector<std::int16_t>* out);

  std::size_t size() const;
  // 累计被丢掉的样本数（不是次数）。
  std::uint64_t dropped_frames() const;

 private:
  mutable std::mutex mutex_;
  std::vector<std::int16_t> ring_;
  std::size_t capacity_ = 0;
  std::uint64_t dropped_frames_ = 0;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_PCM_RING_HPP_
