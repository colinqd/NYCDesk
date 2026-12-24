// 音频链路上与操作系统无关的两段纯逻辑（schema_rev 24，NYCD-154）：
// PCM 环形缓冲（采集线程 push / 主循环 take）与 AAC 攒帧 + ASC 解析。
//
// 为什么钉它们：这两段改前藏在 native/win_media 里，只能靠"插个真麦克风听一下"验证；
// 搬到 common 之后可以用确定的时间轴/字节流钉死 ——
//   * 环形缓冲丢的是**最旧的**（丢新的等于让声音停在过去某刻，用户听到"越说越远"）；
//   * 攒帧必须按样本数算（毫秒整数累加一分钟就快/慢一秒，见 audio_timing_test.cpp）；
//   * ASC 取错字节不会报错，只会让主控端静默解不出声 —— 那是最难查的一类。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/audio_pcm_ring.hpp"

namespace {

using nycdesk::media::AacPcmFramer;
using nycdesk::media::AudioPcmRing;
using nycdesk::media::BuildAacLcUserData;
using nycdesk::media::kAacFrameSamples;
using nycdesk::media::ParseAacLcAsc;

std::vector<std::int16_t> Ramp(std::size_t count, std::int16_t from) {
  std::vector<std::int16_t> out(count);
  for (std::size_t index = 0; index < count; ++index) {
    out[index] = static_cast<std::int16_t>(from + static_cast<std::int16_t>(index));
  }
  return out;
}

TEST(audio_codec_ring_take_requires_a_full_block) {
  AudioPcmRing ring(4800);
  const std::vector<std::int16_t> samples = Ramp(479, 1);
  ring.Push(samples.data(), samples.size());
  std::vector<std::int16_t> out;
  CHECK(!ring.Take(480, &out));  // 差一个样本就不是一整块
  ring.Push(samples.data(), 1);
  CHECK(ring.Take(480, &out));
  CHECK(out.size() == 480);
  CHECK(out[0] == 1 && out[478] == 479 && out[479] == 1);
  CHECK(ring.size() == 0);
}

TEST(audio_codec_ring_drops_oldest_and_counts_them) {
  AudioPcmRing ring(100);
  const std::vector<std::int16_t> samples = Ramp(150, 0);
  ring.Push(samples.data(), samples.size());
  CHECK(ring.size() == 100);
  CHECK(ring.dropped_frames() == 50);
  std::vector<std::int16_t> out;
  CHECK(ring.Take(100, &out));
  // 留下来的是**后** 100 个（50..149）：丢旧的等于追延迟，丢新的等于永远滞后。
  CHECK(out.front() == 50 && out.back() == 149);
  CHECK(ring.dropped_frames() == 50);
}

TEST(audio_codec_ring_reset_and_zero_capacity_discard) {
  AudioPcmRing ring(100);
  const std::vector<std::int16_t> samples = Ramp(64, 7);
  ring.Push(samples.data(), samples.size());
  ring.Reset(0);
  CHECK(ring.size() == 0);
  ring.Push(samples.data(), samples.size());
  // 容量 0 = 还没人要这一路：数据丢掉，但**不算过载**（dropped 计数不该涨）。
  CHECK(ring.size() == 0);
  CHECK(ring.dropped_frames() == 0);
  std::vector<std::int16_t> out;
  CHECK(!ring.Take(1, &out));
}

TEST(audio_codec_framer_emits_one_frame_per_1024_samples_with_monotonic_pts) {
  AacPcmFramer framer;
  const std::vector<std::int16_t> block = Ramp(480, 0);  // 会话层按 10 ms 一块喂
  std::vector<std::int16_t> frame;
  std::uint64_t pts_us = 0;
  framer.Push(block.data(), 480, 0, 48000);
  CHECK(!framer.TakeFrame(&frame, &pts_us));  // 480 < 1024：还不该出帧
  CHECK(framer.pending() == 480);
  framer.Push(block.data(), 480, 10000, 48000);
  CHECK(!framer.TakeFrame(&frame, &pts_us));  // 960，仍差 64
  framer.Push(block.data(), 480, 20000, 48000);
  framer.Push(block.data(), 480, 30000, 48000);
  framer.Push(block.data(), 480, 40000, 48000);  // 2400 个样本 = 两帧 + 352
  CHECK(framer.TakeFrame(&frame, &pts_us));
  CHECK(frame.size() == kAacFrameSamples);
  CHECK(pts_us == 0);
  // 第二帧的起点 = 第一帧起点 + 1024 样本 = 21333us（不是 10ms 块的 20000us）。
  CHECK(framer.TakeFrame(&frame, &pts_us));
  CHECK(pts_us == 21333);
  CHECK(framer.pending() == 2400 - 2 * kAacFrameSamples);
}

TEST(audio_codec_framer_reset_drops_partial_frame) {
  AacPcmFramer framer;
  const std::vector<std::int16_t> block = Ramp(480, 0);
  framer.Push(block.data(), 480, 0, 48000);
  framer.Reset();
  CHECK(framer.pending() == 0);
  framer.Push(block.data(), 480, 500000, 48000);
  framer.Push(block.data(), 480, 510000, 48000);
  framer.Push(block.data(), 480, 520000, 48000);
  std::vector<std::int16_t> frame;
  std::uint64_t pts_us = 0;
  CHECK(framer.TakeFrame(&frame, &pts_us));
  // 重置后第一个样本的时间是新的基准，不沿用上一路的时间轴（否则对端缓冲会看到巨大的空洞）。
  CHECK(pts_us == 500000);
}

TEST(audio_codec_asc_takes_last_two_bytes_and_rejects_non_lc) {
  std::vector<std::uint8_t> asc;
  // MF 的 MF_MT_USER_DATA：12 字节 WAVEFORMATEX 尾部 + 2 字节 ASC（0x11 0x88 = LC/48k/单声道）。
  const std::vector<std::uint8_t> blob = {0x10, 0x00, 0x80, 0x00, 0x00, 0xAA,
                                          0x00, 0x38, 0x9B, 0x71, 0x11, 0x88};
  CHECK(ParseAacLcAsc(blob.data(), blob.size(), &asc));
  CHECK(asc.size() == 2 && asc[0] == 0x11 && asc[1] == 0x88);

  // object type 不是 2（0x11 的高 5 位 = 2；把首字节改成 0x2B 区间以外的高位就不算 LC）。
  const std::vector<std::uint8_t> not_lc = {0x00, 0x00, 0x2B, 0x88};
  CHECK(!ParseAacLcAsc(not_lc.data(), not_lc.size(), &asc));

  const std::vector<std::uint8_t> too_short = {0x11};
  CHECK(!ParseAacLcAsc(too_short.data(), too_short.size(), &asc));
  CHECK(!ParseAacLcAsc(nullptr, 0, &asc));
}

TEST(audio_codec_build_user_data_round_trips_with_parse) {
  const std::vector<std::uint8_t> asc = {0x11, 0x90};  // AAC-LC / 48 kHz / 立体声
  const std::vector<std::uint8_t> blob = BuildAacLcUserData(asc);
  CHECK(blob.size() == 14);
  CHECK(blob[0] == 0 && blob[1] == 0 && blob[2] == 0x29 && blob[3] == 0);
  std::vector<std::uint8_t> parsed;
  CHECK(ParseAacLcAsc(blob.data(), blob.size(), &parsed));
  CHECK(parsed == asc);
}

}  // namespace
