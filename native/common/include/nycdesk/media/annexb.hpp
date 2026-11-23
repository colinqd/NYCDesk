#pragma once

// Annex-B 码流小工具（纯逻辑，平台无关）。
//
// 只做「起始码扫描 / NAL 类型统计」，不解析 SPS/PPS 内容、不做解码——
// 那是解码器与测试工具的职责。放在 common 是为了让编码器实现（平台层）
// 与离线探针共享同一份统计口径，避免两处各写一份、口径漂移。

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {

struct AnnexBNalStats {
  std::uint32_t start_codes{0};
  std::uint32_t vcl{0};   // type 1 (non-IDR slice) + type 5 (IDR slice)
  bool idr{false};
  bool sps{false};
  bool pps{false};

  bool has_sps_pps() const noexcept { return sps && pps; }
};

// 是否以合法起始码开头（3 字节 00 00 01 或 4 字节 00 00 00 01）。
inline bool StartsWithStartCode(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr) {
    return false;
  }
  if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) {
    return true;
  }
  return size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1;
}

// 统计起始码与 NAL 类型。4 字节起始码（00 00 00 01）只计一次：
// 在 i 处看到 00 00 00 不算，i+1 处的 00 00 01 才算，指针随之前进。
inline AnnexBNalStats ScanAnnexB(const std::uint8_t* data, std::size_t size) noexcept {
  AnnexBNalStats stats{};
  if (data == nullptr) {
    return stats;
  }
  std::size_t index = 0;
  while (index + 3 <= size) {
    if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) {
      ++stats.start_codes;
      const std::size_t header = index + 3;
      if (header < size) {
        const std::uint8_t type = static_cast<std::uint8_t>(data[header] & 0x1Fu);
        if (type == 7) {
          stats.sps = true;
        } else if (type == 8) {
          stats.pps = true;
        } else if (type == 1 || type == 5) {
          ++stats.vcl;
          if (type == 5) {
            stats.idr = true;
          }
        }
      }
      index += 3;
    } else {
      ++index;
    }
  }
  return stats;
}

}  // namespace media
}  // namespace nycdesk
