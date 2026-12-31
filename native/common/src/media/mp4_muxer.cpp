// 单轨 H.264 MP4 封装器实现。盒子布局与字段顺序见头文件约定。

#include "nycdesk/media/mp4_muxer.hpp"

#include <cstring>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

#include "nycdesk/platform/file_ops.hpp"

namespace nycdesk {
namespace media {
namespace {

namespace fs = std::filesystem;

void PutU8(std::vector<std::uint8_t>* out, std::uint8_t value) { out->push_back(value); }

void PutU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out->push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void PutU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  out->push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
  out->push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out->push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void PutU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  PutU32(out, static_cast<std::uint32_t>((value >> 32) & 0xFFFFFFFFu));
  PutU32(out, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

void PutBytes(std::vector<std::uint8_t>* out, const std::uint8_t* data, std::size_t size) {
  if (data != nullptr && size > 0) {
    out->insert(out->end(), data, data + size);
  }
}

std::uint32_t ReadU32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) |
         (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

std::vector<std::uint8_t> Box(const char* type, const std::vector<std::uint8_t>& body) {
  std::vector<std::uint8_t> out;
  out.reserve(body.size() + 8);
  PutU32(&out, static_cast<std::uint32_t>(body.size() + 8));
  PutBytes(&out, reinterpret_cast<const std::uint8_t*>(type), 4);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

std::vector<std::uint8_t> FullBox(const char* type, std::uint8_t version, std::uint32_t flags,
                                  const std::vector<std::uint8_t>& body) {
  std::vector<std::uint8_t> payload;
  payload.reserve(body.size() + 4);
  PutU8(&payload, version);
  PutU8(&payload, static_cast<std::uint8_t>((flags >> 16) & 0xFFu));
  PutU8(&payload, static_cast<std::uint8_t>((flags >> 8) & 0xFFu));
  PutU8(&payload, static_cast<std::uint8_t>(flags & 0xFFu));
  payload.insert(payload.end(), body.begin(), body.end());
  return Box(type, payload);
}

void AppendBox(std::vector<std::uint8_t>* out, std::vector<std::uint8_t> box) {
  out->insert(out->end(), box.begin(), box.end());
}

void PutUnityMatrix(std::vector<std::uint8_t>* out) {
  PutU32(out, 0x00010000u);
  PutU32(out, 0);
  PutU32(out, 0);
  PutU32(out, 0);
  PutU32(out, 0x00010000u);
  PutU32(out, 0);
  PutU32(out, 0);
  PutU32(out, 0);
  PutU32(out, 0x40000000u);
}

// 逐个 NAL 回调 (payload 起点、长度、NAL 类型)；返回是否至少看到一个 NAL。
template <typename Fn>
bool ForEachNal(const std::uint8_t* data, std::size_t size, Fn&& fn) {
  if (data == nullptr || size < 3) {
    return false;
  }
  bool found = false;
  std::size_t index = 0;
  while (index + 3 <= size) {
    if (data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1) {
      const std::size_t start = index + 3;
      std::size_t next = start;
      while (next + 3 <= size &&
             !(data[next] == 0 && data[next + 1] == 0 && data[next + 2] == 1)) {
        ++next;
      }
      std::size_t end = (next + 3 <= size) ? next : size;
      // 4 字节起始码的前导 0 与 trailing_zero_8bits 都不属于 NAL 载荷。
      while (end > start && data[end - 1] == 0) {
        --end;
      }
      if (end > start) {
        fn(start, end - start, static_cast<std::uint8_t>(data[start] & 0x1Fu));
        found = true;
      }
      index = (next + 3 <= size) ? next : size;
    } else {
      ++index;
    }
  }
  return found;
}

bool IsHighProfile(std::uint8_t profile_idc) {
  switch (profile_idc) {
    case 100:
    case 110:
    case 122:
    case 244:
    case 44:
    case 83:
    case 86:
    case 118:
    case 128:
    case 138:
    case 139:
    case 134:
    case 135:
      return true;
    default:
      return false;
  }
}

class BitReader {
 public:
  BitReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

  bool ReadBits(int count, std::uint32_t* out) {
    if (count < 0 || count > 32 || out == nullptr) {
      return false;
    }
    std::uint64_t value = 0;
    for (int i = 0; i < count; ++i) {
      if (bit_pos_ >= size_ * 8u) {
        return false;
      }
      const std::size_t byte_index = bit_pos_ >> 3;
      const int bit_index = 7 - static_cast<int>(bit_pos_ & 7u);
      value = (value << 1) | ((data_[byte_index] >> bit_index) & 1u);
      ++bit_pos_;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
  }

  bool SkipBits(std::size_t count) {
    if (bit_pos_ + count > size_ * 8u) {
      return false;
    }
    bit_pos_ += count;
    return true;
  }

  bool ReadUE(std::uint32_t* out) {
    int zeros = 0;
    for (;;) {
      std::uint32_t bit = 0;
      if (!ReadBits(1, &bit)) {
        return false;
      }
      if (bit == 1) {
        break;
      }
      ++zeros;
      if (zeros > 31) {
        return false;
      }
    }
    std::uint32_t suffix = 0;
    if (zeros > 0 && !ReadBits(zeros, &suffix)) {
      return false;
    }
    const std::uint64_t value = ((std::uint64_t{1} << zeros) - 1u) + suffix;
    if (value > 0xFFFFFFFFull) {
      return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
  }

  bool ReadSE(std::int32_t* out) {
    std::uint32_t code = 0;
    if (!ReadUE(&code)) {
      return false;
    }
    const std::int64_t value = (code & 1u) != 0 ? static_cast<std::int64_t>((code + 1u) / 2u)
                                                : -static_cast<std::int64_t>(code / 2u);
    *out = static_cast<std::int32_t>(value);
    return true;
  }

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t bit_pos_{0};
};

bool SkipScalingList(BitReader* reader, int size) {
  int last = 8;
  int next = 8;
  for (int index = 0; index < size; ++index) {
    if (next != 0) {
      std::int32_t delta = 0;
      if (!reader->ReadSE(&delta)) {
        return false;
      }
      next = (last + delta + 256) % 256;
    }
    last = next == 0 ? last : next;
  }
  return true;
}

std::vector<std::uint8_t> BuildAvcC(const H264SpsInfo& info, const std::vector<std::uint8_t>& sps,
                                    const std::vector<std::uint8_t>& pps) {
  std::vector<std::uint8_t> out;
  PutU8(&out, 1);           // configurationVersion
  PutU8(&out, sps[1]);      // AVCProfileIndication
  PutU8(&out, sps[2]);      // profile_compatibility
  PutU8(&out, sps[3]);      // AVCLevelIndication
  PutU8(&out, 0xFFu);       // lengthSizeMinusOne = 3（4 字节长度前缀）
  PutU8(&out, 0xE1u);       // numOfSequenceParameterSets = 1
  PutU16(&out, static_cast<std::uint16_t>(sps.size()));
  PutBytes(&out, sps.data(), sps.size());
  PutU8(&out, 1);           // numOfPictureParameterSets = 1
  PutU16(&out, static_cast<std::uint16_t>(pps.size()));
  PutBytes(&out, pps.data(), pps.size());
  if (IsHighProfile(info.profile_idc)) {
    PutU8(&out, static_cast<std::uint8_t>(0xFCu | (info.chroma_format_idc & 0x03u)));
    PutU8(&out, static_cast<std::uint8_t>(0xF8u | (info.bit_depth_luma_minus8 & 0x07u)));
    PutU8(&out, static_cast<std::uint8_t>(0xF8u | (info.bit_depth_chroma_minus8 & 0x07u)));
    PutU8(&out, 0);  // numOfSequenceParameterSetExt
  }
  return out;
}

#if defined(_WIN32)
std::FILE* OpenExclusiveWrite(const std::string& path) {
  const std::wstring wide = fs::u8path(path).wstring();
  std::FILE* file = nullptr;
  if (::_wfopen_s(&file, wide.c_str(), L"wbx") != 0) {
    return nullptr;
  }
  return file;
}

std::FILE* OpenRead(const std::string& path) {
  const std::wstring wide = fs::u8path(path).wstring();
  std::FILE* file = nullptr;
  if (::_wfopen_s(&file, wide.c_str(), L"rb") != 0) {
    return nullptr;
  }
  return file;
}

std::int64_t FileTell(std::FILE* file) { return ::_ftelli64(file); }

int FileSeek(std::FILE* file, std::int64_t offset, int origin) {
  return ::_fseeki64(file, offset, origin);
}
#else
std::FILE* OpenExclusiveWrite(const std::string& path) {
  return std::fopen(path.c_str(), "wbx");
}

std::FILE* OpenRead(const std::string& path) { return std::fopen(path.c_str(), "rb"); }

std::int64_t FileTell(std::FILE* file) { return static_cast<std::int64_t>(::ftello(file)); }

int FileSeek(std::FILE* file, std::int64_t offset, int origin) {
  return ::fseeko(file, static_cast<off_t>(offset), origin);
}
#endif

std::string BaseStem(const std::string& path) {
  const fs::path p = fs::u8path(path);
  return p.stem().u8string();
}

std::string ParentDirectory(const std::string& path) {
  const fs::path p = fs::u8path(path);
  return p.parent_path().u8string();
}

std::string ExtensionOf(const std::string& path) {
  const fs::path p = fs::u8path(path);
  return p.extension().u8string();
}

}  // namespace

bool ScanH264AccessUnit(const std::uint8_t* data, std::size_t size, H264AccessUnitInfo* out) {
  if (out == nullptr) {
    return false;
  }
  *out = H264AccessUnitInfo{};
  return ForEachNal(data, size, [data, out](std::size_t offset, std::size_t length,
                                            std::uint8_t type) {
    if (type == 5) {
      out->has_idr = true;
    } else if (type == 7 && !out->has_sps) {
      out->has_sps = true;
      out->sps.assign(data + offset, data + offset + length);
    } else if (type == 8 && !out->has_pps) {
      out->has_pps = true;
      out->pps.assign(data + offset, data + offset + length);
    }
  });
}

bool ParseH264Sps(const std::uint8_t* nal, std::size_t size, H264SpsInfo* out) {
  if (nal == nullptr || out == nullptr || size < 4 || (nal[0] & 0x1Fu) != 7u) {
    return false;
  }
  // 去防竞争字节：00 00 03 -> 00 00。
  std::vector<std::uint8_t> rbsp;
  rbsp.reserve(size - 1);
  int zeros = 0;
  for (std::size_t index = 1; index < size; ++index) {
    const std::uint8_t byte = nal[index];
    if (zeros >= 2 && byte == 3) {
      zeros = 0;
      continue;
    }
    rbsp.push_back(byte);
    if (byte == 0) {
      ++zeros;
    } else {
      zeros = 0;
    }
  }
  BitReader reader(rbsp.data(), rbsp.size());
  H264SpsInfo info{};
  std::uint32_t value = 0;
  if (!reader.ReadBits(8, &value)) {
    return false;
  }
  info.profile_idc = static_cast<std::uint8_t>(value);
  if (!reader.ReadBits(8, &value)) {
    return false;
  }
  info.constraint_flags = static_cast<std::uint8_t>(value);
  if (!reader.ReadBits(8, &value)) {
    return false;
  }
  info.level_idc = static_cast<std::uint8_t>(value);
  std::uint32_t sps_id = 0;
  if (!reader.ReadUE(&sps_id)) {
    return false;
  }
  bool separate_colour_plane = false;
  if (IsHighProfile(info.profile_idc)) {
    std::uint32_t chroma_format = 0;
    if (!reader.ReadUE(&chroma_format) || chroma_format > 3) {
      return false;
    }
    info.chroma_format_idc = static_cast<std::uint8_t>(chroma_format);
    if (chroma_format == 3) {
      std::uint32_t flag = 0;
      if (!reader.ReadBits(1, &flag)) {
        return false;
      }
      separate_colour_plane = flag != 0;
    }
    std::uint32_t depth = 0;
    if (!reader.ReadUE(&depth) || depth > 6) {
      return false;
    }
    info.bit_depth_luma_minus8 = static_cast<std::uint8_t>(depth);
    if (!reader.ReadUE(&depth) || depth > 6) {
      return false;
    }
    info.bit_depth_chroma_minus8 = static_cast<std::uint8_t>(depth);
    if (!reader.SkipBits(1)) {  // qpprime_y_zero_transform_bypass_flag
      return false;
    }
    std::uint32_t scaling_present = 0;
    if (!reader.ReadBits(1, &scaling_present)) {
      return false;
    }
    if (scaling_present != 0) {
      const int lists = chroma_format != 3 ? 8 : 12;
      for (int index = 0; index < lists; ++index) {
        std::uint32_t flag = 0;
        if (!reader.ReadBits(1, &flag)) {
          return false;
        }
        if (flag != 0 && !SkipScalingList(&reader, index < 6 ? 16 : 64)) {
          return false;
        }
      }
    }
  }
  std::uint32_t log2_max_frame_num = 0;
  if (!reader.ReadUE(&log2_max_frame_num) || log2_max_frame_num > 12) {
    return false;
  }
  std::uint32_t poc_type = 0;
  if (!reader.ReadUE(&poc_type) || poc_type > 2) {
    return false;
  }
  if (poc_type == 0) {
    std::uint32_t log2_max_poc = 0;
    if (!reader.ReadUE(&log2_max_poc)) {
      return false;
    }
  } else if (poc_type == 1) {
    if (!reader.SkipBits(1)) {
      return false;
    }
    std::int32_t offset = 0;
    if (!reader.ReadSE(&offset) || !reader.ReadSE(&offset)) {
      return false;
    }
    std::uint32_t cycle = 0;
    if (!reader.ReadUE(&cycle)) {
      return false;
    }
    for (std::uint32_t index = 0; index < cycle; ++index) {
      if (!reader.ReadSE(&offset)) {
        return false;
      }
    }
  }
  std::uint32_t max_num_ref_frames = 0;
  if (!reader.ReadUE(&max_num_ref_frames)) {
    return false;
  }
  if (!reader.SkipBits(1)) {  // gaps_in_frame_num_value_allowed_flag
    return false;
  }
  std::uint32_t width_mbs_minus1 = 0;
  std::uint32_t height_map_minus1 = 0;
  if (!reader.ReadUE(&width_mbs_minus1) || !reader.ReadUE(&height_map_minus1)) {
    return false;
  }
  std::uint32_t frame_mbs_only = 0;
  if (!reader.ReadBits(1, &frame_mbs_only)) {
    return false;
  }
  if (frame_mbs_only == 0 && !reader.SkipBits(1)) {  // mb_adaptive_frame_field_flag
    return false;
  }
  if (!reader.SkipBits(1)) {  // direct_8x8_inference_flag
    return false;
  }
  std::uint32_t crop_flag = 0;
  if (!reader.ReadBits(1, &crop_flag)) {
    return false;
  }
  std::uint32_t crop_left = 0;
  std::uint32_t crop_right = 0;
  std::uint32_t crop_top = 0;
  std::uint32_t crop_bottom = 0;
  if (crop_flag != 0) {
    if (!reader.ReadUE(&crop_left) || !reader.ReadUE(&crop_right) || !reader.ReadUE(&crop_top) ||
        !reader.ReadUE(&crop_bottom)) {
      return false;
    }
  }
  std::uint64_t width =
      (static_cast<std::uint64_t>(width_mbs_minus1) + 1u) * 16u;
  std::uint64_t height = static_cast<std::uint64_t>(2u - frame_mbs_only) *
                         (static_cast<std::uint64_t>(height_map_minus1) + 1u) * 16u;
  std::uint32_t crop_unit_x = 1;
  std::uint32_t crop_unit_y = 2u - frame_mbs_only;
  if (info.chroma_format_idc != 0 && !separate_colour_plane) {
    const std::uint32_t sub_width = info.chroma_format_idc == 3 ? 1u : 2u;
    const std::uint32_t sub_height = info.chroma_format_idc == 1 ? 2u : 1u;
    crop_unit_x = sub_width;
    crop_unit_y = sub_height * (2u - frame_mbs_only);
  }
  const std::uint64_t crop_x =
      (static_cast<std::uint64_t>(crop_left) + crop_right) * crop_unit_x;
  const std::uint64_t crop_y =
      (static_cast<std::uint64_t>(crop_top) + crop_bottom) * crop_unit_y;
  if (crop_x >= width || crop_y >= height) {
    return false;
  }
  width -= crop_x;
  height -= crop_y;
  if (width == 0 || height == 0 || width > 16384 || height > 16384) {
    return false;
  }
  info.width = static_cast<std::uint32_t>(width);
  info.height = static_cast<std::uint32_t>(height);
  *out = info;
  return true;
}

Mp4Muxer::Mp4Muxer() = default;

Mp4Muxer::~Mp4Muxer() { Abort(); }

Status Mp4Muxer::Open(const std::string& final_path) {
  if (final_path.empty() || file_ != nullptr) {
    return Status::InvalidArgument;
  }
  const std::string part_path = final_path + ".part";
  platform::EntryInfo entry{};
  const Status probed = platform::QueryEntryInfo(part_path, &entry);
  if (!IsOk(probed)) {
    return probed;
  }
  if (entry.exists) {
    return Status::AlreadyExists;
  }
  std::FILE* file = OpenExclusiveWrite(part_path);
  if (file == nullptr) {
    return Status::IoError;
  }
  file_ = file;
  final_path_ = final_path;
  part_path_ = part_path;
  // ftyp：isom 主品牌 + iso2/avc1/mp41 兼容品牌（主流播放器/ffprobe 都认这一组）。
  std::vector<std::uint8_t> ftyp_body;
  PutU32(&ftyp_body, 0x00000200u);
  PutBytes(&ftyp_body, reinterpret_cast<const std::uint8_t*>("isom"), 4);
  PutBytes(&ftyp_body, reinterpret_cast<const std::uint8_t*>("iso2"), 4);
  PutBytes(&ftyp_body, reinterpret_cast<const std::uint8_t*>("avc1"), 4);
  PutBytes(&ftyp_body, reinterpret_cast<const std::uint8_t*>("mp41"), 4);
  const std::vector<std::uint8_t> ftyp = Box("ftyp", ftyp_body);
  if (!WriteBytes(ftyp.data(), ftyp.size())) {
    Abort();
    return Status::IoError;
  }
  mdat_start_ = static_cast<std::uint64_t>(FileTell(file_));
  // mdat 占位头：大小在 Finish 回填（8 字节头 + 载荷）。
  std::uint8_t mdat_header[8] = {0, 0, 0, 0, 'm', 'd', 'a', 't'};
  if (!WriteBytes(mdat_header, sizeof(mdat_header))) {
    Abort();
    return Status::IoError;
  }
  return Status::Ok;
}

Status Mp4Muxer::AddSample(const std::uint8_t* annexb, std::size_t size, std::uint64_t pts_us,
                           bool keyframe) {
  if (file_ == nullptr || annexb == nullptr || size == 0) {
    return Status::InvalidArgument;
  }
  H264AccessUnitInfo info{};
  if (!ScanH264AccessUnit(annexb, size, &info)) {
    return Status::InvalidArgument;
  }
  const bool first = samples_.empty();
  bool sync = false;
  if (first) {
    if (!keyframe || !info.has_idr || !info.has_sps || !info.has_pps) {
      return Status::InvalidArgument;
    }
    H264SpsInfo sps_info{};
    if (!ParseH264Sps(info.sps.data(), info.sps.size(), &sps_info)) {
      return Status::InvalidArgument;
    }
    sps_info_ = sps_info;
    sps_ = info.sps;
    pps_ = info.pps;
    width_ = sps_info.width;
    height_ = sps_info.height;
    first_pts_us_ = pts_us;
    sync = true;
  } else {
    sync = keyframe && info.has_idr;
  }
  std::vector<std::uint8_t> avcc;
  avcc.reserve(size);
  ForEachNal(annexb, size, [&avcc, annexb](std::size_t offset, std::size_t length,
                                           std::uint8_t type) {
    if (type == 7 || type == 8 || type == 9) {
      return;  // SPS/PPS 进 avcC；AUD 无意义
    }
    PutU32(&avcc, static_cast<std::uint32_t>(length));
    PutBytes(&avcc, annexb + offset, length);
  });
  if (avcc.empty()) {
    return Status::InvalidArgument;
  }
  if (payload_bytes_ + avcc.size() > 0xFFFFFFE0ull) {
    return Status::NotSupported;  // 单 mdat 超过 4 GiB：本版明确拒绝，不写坏盒子
  }
  std::uint32_t pts_ms = 0;
  if (first) {
    pts_ms = 0;
  } else {
    const std::uint64_t rel_us = pts_us > first_pts_us_ ? pts_us - first_pts_us_ : 0;
    pts_ms = static_cast<std::uint32_t>((rel_us + 500u) / 1000u);
    if (pts_ms <= last_pts_ms_) {
      pts_ms = last_pts_ms_ + 1u;
    }
  }
  const std::int64_t offset = FileTell(file_);
  if (offset < 0 || !WriteBytes(avcc.data(), avcc.size())) {
    return Status::IoError;
  }
  Sample sample{};
  sample.size = static_cast<std::uint32_t>(avcc.size());
  sample.offset = static_cast<std::uint64_t>(offset);
  sample.pts_ms = pts_ms;
  sample.sync = sync;
  samples_.push_back(sample);
  last_pts_ms_ = pts_ms;
  payload_bytes_ += avcc.size();
  return Status::Ok;
}

std::vector<std::uint8_t> Mp4Muxer::BuildMoov(std::uint32_t end_ms) const {
  const std::uint32_t sample_count = static_cast<std::uint32_t>(samples_.size());
  const std::vector<std::uint8_t> avcc = BuildAvcC(sps_info_, sps_, pps_);

  std::vector<std::uint8_t> avc1;
  const std::uint8_t reserved6[6] = {0, 0, 0, 0, 0, 0};
  PutBytes(&avc1, reserved6, sizeof(reserved6));
  PutU16(&avc1, 1);  // data_reference_index
  PutU16(&avc1, 0);  // pre_defined
  PutU16(&avc1, 0);  // reserved
  PutU32(&avc1, 0);  // pre_defined[3] 前 4 字节
  PutU32(&avc1, 0);
  PutU32(&avc1, 0);
  PutU16(&avc1, static_cast<std::uint16_t>(width_));
  PutU16(&avc1, static_cast<std::uint16_t>(height_));
  PutU32(&avc1, 0x00480000u);  // horizresolution 72 dpi
  PutU32(&avc1, 0x00480000u);  // vertresolution
  PutU32(&avc1, 0);            // reserved
  PutU16(&avc1, 1);            // frame_count
  std::uint8_t compressor[32] = {0};
  PutBytes(&avc1, compressor, sizeof(compressor));
  PutU16(&avc1, 0x0018u);  // depth
  PutU16(&avc1, 0xFFFFu);  // pre_defined = -1
  AppendBox(&avc1, Box("avcC", avcc));

  std::vector<std::uint8_t> stsd_body;
  PutU32(&stsd_body, 1);
  AppendBox(&stsd_body, Box("avc1", avc1));
  const std::vector<std::uint8_t> stsd = FullBox("stsd", 0, 0, stsd_body);

  std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;
  for (std::uint32_t index = 0; index < sample_count; ++index) {
    std::uint32_t delta = index + 1 < sample_count
                              ? samples_[index + 1].pts_ms - samples_[index].pts_ms
                              : end_ms - samples_[index].pts_ms;
    if (delta == 0) {
      delta = 1;
    }
    if (!runs.empty() && runs.back().second == delta) {
      ++runs.back().first;
    } else {
      runs.emplace_back(1, delta);
    }
  }
  std::vector<std::uint8_t> stts_body;
  PutU32(&stts_body, static_cast<std::uint32_t>(runs.size()));
  for (const auto& run : runs) {
    PutU32(&stts_body, run.first);
    PutU32(&stts_body, run.second);
  }
  const std::vector<std::uint8_t> stts = FullBox("stts", 0, 0, stts_body);

  std::vector<std::uint32_t> sync_indices;
  for (std::uint32_t index = 0; index < sample_count; ++index) {
    if (samples_[index].sync) {
      sync_indices.push_back(index + 1);
    }
  }
  std::vector<std::uint8_t> stss_body;
  PutU32(&stss_body, static_cast<std::uint32_t>(sync_indices.size()));
  for (const std::uint32_t index : sync_indices) {
    PutU32(&stss_body, index);
  }
  const std::vector<std::uint8_t> stss = FullBox("stss", 0, 0, stss_body);

  std::vector<std::uint8_t> stsc_body;
  PutU32(&stsc_body, 1);
  PutU32(&stsc_body, 1);
  PutU32(&stsc_body, sample_count);
  PutU32(&stsc_body, 1);
  const std::vector<std::uint8_t> stsc = FullBox("stsc", 0, 0, stsc_body);

  std::vector<std::uint8_t> stsz_body;
  PutU32(&stsz_body, 0);
  PutU32(&stsz_body, sample_count);
  for (const Sample& sample : samples_) {
    PutU32(&stsz_body, sample.size);
  }
  const std::vector<std::uint8_t> stsz = FullBox("stsz", 0, 0, stsz_body);

  std::vector<std::uint8_t> chunk_offset_body;
  PutU32(&chunk_offset_body, 1);
  std::vector<std::uint8_t> chunk_box;
  if (samples_[0].offset <= 0xFFFFFFFFull) {
    PutU32(&chunk_offset_body, static_cast<std::uint32_t>(samples_[0].offset));
    chunk_box = FullBox("stco", 0, 0, chunk_offset_body);
  } else {
    PutU64(&chunk_offset_body, samples_[0].offset);
    chunk_box = FullBox("co64", 0, 0, chunk_offset_body);
  }

  std::vector<std::uint8_t> stbl_body;
  AppendBox(&stbl_body, stsd);
  AppendBox(&stbl_body, stts);
  AppendBox(&stbl_body, stss);
  AppendBox(&stbl_body, stsc);
  AppendBox(&stbl_body, stsz);
  AppendBox(&stbl_body, chunk_box);
  const std::vector<std::uint8_t> stbl = Box("stbl", stbl_body);

  std::vector<std::uint8_t> vmhd_body(8, 0);
  const std::vector<std::uint8_t> vmhd = FullBox("vmhd", 0, 1, vmhd_body);

  std::vector<std::uint8_t> dref_body;
  PutU32(&dref_body, 1);
  AppendBox(&dref_body, Box("url ", {0, 0, 0, 1}));
  const std::vector<std::uint8_t> dinf = Box("dinf", FullBox("dref", 0, 0, dref_body));

  std::vector<std::uint8_t> minf_body;
  AppendBox(&minf_body, vmhd);
  AppendBox(&minf_body, dinf);
  AppendBox(&minf_body, stbl);
  const std::vector<std::uint8_t> minf = Box("minf", minf_body);

  std::vector<std::uint8_t> mdhd_body;
  PutU32(&mdhd_body, 0);  // creation_time
  PutU32(&mdhd_body, 0);  // modification_time
  PutU32(&mdhd_body, 1000);  // timescale（毫秒）
  PutU32(&mdhd_body, end_ms);  // duration
  PutU16(&mdhd_body, 0x55C4u);  // language = und
  PutU16(&mdhd_body, 0);        // pre_defined
  const std::vector<std::uint8_t> mdhd = FullBox("mdhd", 0, 0, mdhd_body);

  std::vector<std::uint8_t> hdlr_body;
  PutU32(&hdlr_body, 0);  // pre_defined
  PutBytes(&hdlr_body, reinterpret_cast<const std::uint8_t*>("vide"), 4);
  PutU32(&hdlr_body, 0);
  PutU32(&hdlr_body, 0);
  PutU32(&hdlr_body, 0);
  const char* handler_name = "VideoHandler";
  PutBytes(&hdlr_body, reinterpret_cast<const std::uint8_t*>(handler_name), 13);
  const std::vector<std::uint8_t> hdlr = FullBox("hdlr", 0, 0, hdlr_body);

  std::vector<std::uint8_t> mdia_body;
  AppendBox(&mdia_body, mdhd);
  AppendBox(&mdia_body, hdlr);
  AppendBox(&mdia_body, minf);
  const std::vector<std::uint8_t> mdia = Box("mdia", mdia_body);

  std::vector<std::uint8_t> tkhd_body;
  PutU32(&tkhd_body, 0);  // creation_time
  PutU32(&tkhd_body, 0);  // modification_time
  PutU32(&tkhd_body, 1);  // track_ID
  PutU32(&tkhd_body, 0);  // reserved
  PutU32(&tkhd_body, end_ms);
  PutU32(&tkhd_body, 0);
  PutU32(&tkhd_body, 0);
  PutU16(&tkhd_body, 0);  // layer
  PutU16(&tkhd_body, 0);  // alternate_group
  PutU16(&tkhd_body, 0);  // volume（视频恒 0）
  PutU16(&tkhd_body, 0);  // reserved
  PutUnityMatrix(&tkhd_body);
  PutU32(&tkhd_body, static_cast<std::uint32_t>(width_) << 16);
  PutU32(&tkhd_body, static_cast<std::uint32_t>(height_) << 16);
  const std::vector<std::uint8_t> tkhd = FullBox("tkhd", 0, 3, tkhd_body);

  std::vector<std::uint8_t> trak_body;
  AppendBox(&trak_body, tkhd);
  AppendBox(&trak_body, mdia);
  const std::vector<std::uint8_t> trak = Box("trak", trak_body);

  std::vector<std::uint8_t> mvhd_body;
  PutU32(&mvhd_body, 0);
  PutU32(&mvhd_body, 0);
  PutU32(&mvhd_body, 1000);
  PutU32(&mvhd_body, end_ms);
  PutU32(&mvhd_body, 0x00010000u);  // rate 1.0
  PutU16(&mvhd_body, 0x0100u);      // volume 1.0
  PutU16(&mvhd_body, 0);
  PutU32(&mvhd_body, 0);
  PutU32(&mvhd_body, 0);
  PutUnityMatrix(&mvhd_body);
  for (int index = 0; index < 6; ++index) {
    PutU32(&mvhd_body, 0);
  }
  PutU32(&mvhd_body, 2);  // next_track_ID
  const std::vector<std::uint8_t> mvhd = FullBox("mvhd", 0, 0, mvhd_body);

  std::vector<std::uint8_t> moov_body;
  AppendBox(&moov_body, mvhd);
  AppendBox(&moov_body, trak);
  return Box("moov", moov_body);
}

Status Mp4Muxer::Finish(std::uint64_t end_pts_us) {
  if (file_ == nullptr || samples_.empty()) {
    Abort();
    return Status::InvalidArgument;
  }
  const std::uint64_t rel_end_us = end_pts_us > first_pts_us_ ? end_pts_us - first_pts_us_ : 0;
  std::uint32_t end_ms = static_cast<std::uint32_t>((rel_end_us + 500u) / 1000u);
  if (end_ms <= last_pts_ms_) {
    end_ms = last_pts_ms_ + 33u;
  }
  const std::uint64_t mdat_size = payload_bytes_ + 8u;
  if (mdat_size > 0xFFFFFFFFull || mdat_start_ + mdat_size > 0xFFFFFFFFull) {
    Abort();
    return Status::NotSupported;
  }
  if (!WriteU32At(mdat_start_, static_cast<std::uint32_t>(mdat_size))) {
    Abort();
    return Status::IoError;
  }
  const std::vector<std::uint8_t> moov = BuildMoov(end_ms);
  if (!WriteBytes(moov.data(), moov.size())) {
    Abort();
    return Status::IoError;
  }
  const bool flushed = std::fflush(file_) == 0 && std::ferror(file_) == 0;
  std::fclose(file_);
  file_ = nullptr;
  if (!flushed) {
    Abort();
    return Status::IoError;
  }
  std::string detail;
  if (!VerifyFile(part_path_, &detail)) {
    Abort();
    return Status::IoError;
  }
  // 不覆盖改名：目标被占用就换后缀，绝不覆盖用户已有文件。
  const std::string parent = ParentDirectory(final_path_);
  const std::string stem = BaseStem(final_path_);
  const std::string extension = ExtensionOf(final_path_);
  Status moved = Status::AlreadyExists;
  std::string target = final_path_;
  for (int attempt = 0; attempt < 1000; ++attempt) {
    const std::string candidate =
        attempt == 0
            ? final_path_
            : (parent.empty() ? stem + "-" + std::to_string(attempt + 1) + extension
                              : parent + "/" + stem + "-" + std::to_string(attempt + 1) + extension);
    moved = platform::MoveFileNoReplace(part_path_, candidate);
    if (IsOk(moved)) {
      target = candidate;
      break;
    }
    if (moved != Status::AlreadyExists) {
      break;
    }
  }
  if (!IsOk(moved)) {
    Abort();
    return moved;
  }
  final_path_ = target;
  part_path_.clear();
  duration_ms_ = end_ms;
  return Status::Ok;
}

void Mp4Muxer::Abort() {
  if (file_ != nullptr) {
    std::fclose(file_);
    file_ = nullptr;
  }
  if (!part_path_.empty()) {
    std::error_code error;
    fs::remove(fs::u8path(part_path_), error);
    part_path_.clear();
  }
}

bool Mp4Muxer::WriteBytes(const void* data, std::size_t size) {
  if (file_ == nullptr) {
    return false;
  }
  return std::fwrite(data, 1, size, file_) == size;
}

bool Mp4Muxer::WriteU32At(std::uint64_t offset, std::uint32_t value) {
  if (file_ == nullptr || FileSeek(file_, static_cast<std::int64_t>(offset), SEEK_SET) != 0) {
    return false;
  }
  const std::uint8_t bytes[4] = {static_cast<std::uint8_t>((value >> 24) & 0xFFu),
                                 static_cast<std::uint8_t>((value >> 16) & 0xFFu),
                                 static_cast<std::uint8_t>((value >> 8) & 0xFFu),
                                 static_cast<std::uint8_t>(value & 0xFFu)};
  if (!WriteBytes(bytes, sizeof(bytes))) {
    return false;
  }
  return FileSeek(file_, 0, SEEK_END) == 0;
}

bool Mp4Muxer::VerifyFile(const std::string& path, std::string* detail) {
  std::FILE* file = OpenRead(path);
  if (file == nullptr) {
    if (detail != nullptr) {
      *detail = "无法打开文件";
    }
    return false;
  }
  bool ok = false;
  do {
    if (FileSeek(file, 0, SEEK_END) != 0) {
      break;
    }
    const std::int64_t file_size = FileTell(file);
    if (file_size <= 0 || FileSeek(file, 0, SEEK_SET) != 0) {
      break;
    }
    std::uint64_t position = 0;
    bool first = true;
    bool has_ftyp = false;
    bool has_mdat = false;
    bool has_moov = false;
    bool has_avcc = false;
    bool failed = false;
    while (position < static_cast<std::uint64_t>(file_size)) {
      std::uint8_t header[16] = {0};
      if (std::fread(header, 1, 8, file) != 8) {
        failed = true;
        break;
      }
      std::uint64_t box_size = ReadU32(header);
      std::uint64_t header_size = 8;
      if (box_size == 1) {
        if (std::fread(header + 8, 1, 8, file) != 8) {
          failed = true;
          break;
        }
        box_size = (static_cast<std::uint64_t>(ReadU32(header + 8)) << 32) | ReadU32(header + 12);
        header_size = 16;
      } else if (box_size == 0) {
        box_size = static_cast<std::uint64_t>(file_size) - position;
      }
      if (box_size < header_size || position + box_size > static_cast<std::uint64_t>(file_size)) {
        failed = true;
        break;
      }
      const bool is_ftyp = std::memcmp(header + 4, "ftyp", 4) == 0;
      const bool is_mdat = std::memcmp(header + 4, "mdat", 4) == 0;
      const bool is_moov = std::memcmp(header + 4, "moov", 4) == 0;
      if (first && !is_ftyp) {
        failed = true;
        break;
      }
      first = false;
      has_ftyp = has_ftyp || is_ftyp;
      has_mdat = has_mdat || is_mdat;
      if (is_moov) {
        has_moov = true;
        const std::uint64_t payload = box_size - header_size;
        if (payload > 16u * 1024u * 1024u) {
          failed = true;
          break;
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(payload));
        if (payload > 0 && std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) {
          failed = true;
          break;
        }
        for (std::size_t index = 0; index + 4 <= bytes.size(); ++index) {
          if (bytes[index] == 'a' && bytes[index + 1] == 'v' && bytes[index + 2] == 'c' &&
              bytes[index + 3] == 'C') {
            has_avcc = true;
            break;
          }
        }
      }
      position += box_size;
      if (position < static_cast<std::uint64_t>(file_size) &&
          FileSeek(file, static_cast<std::int64_t>(position), SEEK_SET) != 0) {
        failed = true;
        break;
      }
    }
    ok = !failed && has_ftyp && has_mdat && has_moov && has_avcc &&
         position == static_cast<std::uint64_t>(file_size);
    if (!ok && detail != nullptr) {
      *detail = failed ? "盒子尺寸越界或截断" : "缺少 ftyp/mdat/moov/avcC";
    }
  } while (false);
  std::fclose(file);
  return ok;
}

}  // namespace media
}  // namespace nycdesk
