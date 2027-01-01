// MP4 / H.264 录像测试夹具：真实 x264 参数集、Annex-B 造帧、独立的小盒子解析器。
//
// 为什么放 tests/support：mp4_muxer_test / h264_recorder_test / client_recording_test 都要同一组
// SPS/PPS、回读盒子链的解析器与标准帧组；各贴一份会吃 dup 额度，也会让几处口径慢慢漂移。

#ifndef NYCDESK_TESTS_SUPPORT_MP4_FIXTURE_HPP_
#define NYCDESK_TESTS_SUPPORT_MP4_FIXTURE_HPP_

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "nycdesk/common/endian.hpp"
#include "nycdesk/media/h264_recorder.hpp"
#include "poll_until.hpp"

namespace nycdesk_test {
namespace mp4 {

using nycdesk::ReadBe32;
using nycdesk::ReadBe64;

// 真实 x264 baseline 参数集（ffmpeg 8.1.1 生成）：320x240、640x480、1920x1080（带裁剪）。
inline constexpr char kSps320Hex[] = "6742c00dd90141fb0110000003001000000303c0f142a480";
inline constexpr char kSps640Hex[] = "6742c01ed900a03db0110000030001000003003c0f162e48";
inline constexpr char kSps1080Hex[] = "6742c028d900780227e5c044000003000400000300f03c60c920";
inline constexpr char kPpsHex[] = "68cb83cb20";

inline std::vector<std::uint8_t> HexBytes(const char* hex) {
  std::vector<std::uint8_t> out;
  auto nibble = [](char value) -> int {
    if (value >= '0' && value <= '9') {
      return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
      return value - 'a' + 10;
    }
    return value - 'A' + 10;
  };
  for (std::size_t index = 0; hex[index] != '\0' && hex[index + 1] != '\0'; index += 2) {
    out.push_back(static_cast<std::uint8_t>((nibble(hex[index]) << 4) | nibble(hex[index + 1])));
  }
  return out;
}

inline std::vector<std::uint8_t> Sps320() { return HexBytes(kSps320Hex); }
inline std::vector<std::uint8_t> Sps640() { return HexBytes(kSps640Hex); }
inline std::vector<std::uint8_t> Sps1080() { return HexBytes(kSps1080Hex); }
inline std::vector<std::uint8_t> Pps() { return HexBytes(kPpsHex); }

inline void AppendNal(std::vector<std::uint8_t>* out, const std::vector<std::uint8_t>& nal,
                      bool three_byte_start_code = false) {
  if (!three_byte_start_code) {
    out->push_back(0);
  }
  out->push_back(0);
  out->push_back(0);
  out->push_back(1);
  out->insert(out->end(), nal.begin(), nal.end());
}

inline std::vector<std::uint8_t> IdrNal(std::uint8_t seed) {
  return {0x65, 0x88, seed, 0x9a, 0x40, 0x01, static_cast<std::uint8_t>(seed ^ 0x5A)};
}

inline std::vector<std::uint8_t> DeltaNal(std::uint8_t seed) {
  return {0x41, 0x9a, seed, 0x2f, 0x80, static_cast<std::uint8_t>(seed ^ 0x35)};
}

inline std::vector<std::uint8_t> MakeKeyframeAu(const std::vector<std::uint8_t>& sps,
                                                const std::vector<std::uint8_t>& pps,
                                                std::uint8_t seed,
                                                bool three_byte_start_code = false) {
  std::vector<std::uint8_t> au;
  AppendNal(&au, sps, three_byte_start_code);
  AppendNal(&au, pps, three_byte_start_code);
  AppendNal(&au, IdrNal(seed), three_byte_start_code);
  return au;
}

inline std::vector<std::uint8_t> MakeDeltaAu(std::uint8_t seed,
                                             bool three_byte_start_code = false) {
  std::vector<std::uint8_t> au;
  AppendNal(&au, DeltaNal(seed), three_byte_start_code);
  return au;
}

// 320x240 的 IDR 访问单元（带 SPS/PPS）；只验关键帧的用例不必再各自声明 sps/pps。
inline std::vector<std::uint8_t> Keyframe320(std::uint8_t seed,
                                             bool three_byte_start_code = false) {
  return MakeKeyframeAu(Sps320(), Pps(), seed, three_byte_start_code);
}

// 标准三段录像帧组：IDR + 两帧 P 片。
struct RecordingFrames {
  std::vector<std::uint8_t> key;
  std::vector<std::uint8_t> delta1;
  std::vector<std::uint8_t> delta2;
};

inline RecordingFrames MakeRecordingFrames(std::uint8_t key_seed, std::uint8_t delta1_seed,
                                           std::uint8_t delta2_seed) {
  RecordingFrames frames;
  frames.key = Keyframe320(key_seed);
  frames.delta1 = MakeDeltaAu(delta1_seed);
  frames.delta2 = MakeDeltaAu(delta2_seed);
  return frames;
}

// 等录像器状态到位（h264_recorder_test / client_recording_test 共用的轮询口径）。
inline bool WaitRecorderState(const nycdesk::media::H264Recorder& recorder,
                              nycdesk::media::RecordingState wanted,
                              std::uint32_t timeout_ms = 3000) {
  return nycdesk::test::WaitUntil(
      [&recorder, wanted]() { return recorder.Snapshot().state == wanted; }, timeout_ms);
}

struct Box {
  std::string type;
  std::size_t offset{0};
  std::size_t size{0};
  std::size_t header{0};
};

inline std::vector<Box> ReadBoxes(const std::vector<std::uint8_t>& data, std::size_t begin,
                                  std::size_t end) {
  std::vector<Box> boxes;
  std::size_t cursor = begin;
  while (cursor + 8 <= end) {
    std::uint64_t size = ReadBe32(data.data() + cursor);
    std::size_t header = 8;
    if (size == 1) {
      if (cursor + 16 > end) {
        break;
      }
      size = ReadBe64(data.data() + cursor + 8);
      header = 16;
    } else if (size == 0) {
      size = end - cursor;
    }
    if (size < header || cursor + size > end) {
      break;
    }
    Box box;
    box.type.assign(reinterpret_cast<const char*>(data.data() + cursor + 4), 4);
    box.offset = cursor;
    box.size = static_cast<std::size_t>(size);
    box.header = header;
    boxes.push_back(box);
    cursor += box.size;
  }
  return boxes;
}

inline const Box* FindBox(const std::vector<Box>& boxes, const char* type) {
  for (const Box& box : boxes) {
    if (box.type == type) {
      return &box;
    }
  }
  return nullptr;
}

inline std::vector<Box> ChildBoxes(const std::vector<std::uint8_t>& data, const Box& parent,
                                   std::size_t extra_skip = 0) {
  return ReadBoxes(data, parent.offset + parent.header + extra_skip, parent.offset + parent.size);
}

inline std::vector<std::uint8_t> ReadWhole(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>());
}

}  // namespace mp4
}  // namespace nycdesk_test

#endif  // NYCDESK_TESTS_SUPPORT_MP4_FIXTURE_HPP_
