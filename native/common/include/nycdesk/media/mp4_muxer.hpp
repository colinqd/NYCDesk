// 单轨 H.264 MP4 封装器（纯标准库，无第三方依赖，Win/Linux 同码）。
//
// 为什么自写而不是 MF SinkWriter / MediaMuxer：平台层预算只剩几百行且 Linux 没有
// 等价物；而本产品的编码流只有「单路 H.264、无 B 帧、Annex-B」一种形态，moov 的
// 盒子表是固定的一小张（ftyp/mdat/moov + avcC，不需要 ctts）。一份 common 实现让
// Win/Linux 与单测用同一段字节，避免两端各自封装出不同的文件。
//
// 约定（与 Android H264Mp4Recorder 同口径）：
//   * 首个样本必须是 keyframe 位 + 真实 IDR NAL，stss[0] = 1；
//   * 样本为 4 字节大端长度前缀的 AVCC（SPS/PPS 剥进 avcC，不留在样本里）；
//   * 时间戳用本端单调时钟（µs），轨道 timescale = 1000，严格递增（至少 1ms 步进）；
//   * 写 `<final>.part`，Finish 时回填 mdat 大小、写 moov、校验盒子链后不覆盖改名；
//   * 任何失败都不产出可发布的 .mp4：Abort/失败路径删掉 .part。

#ifndef NYCDESK_MEDIA_MP4_MUXER_HPP_
#define NYCDESK_MEDIA_MP4_MUXER_HPP_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

// 从 SPS 解析出的解码必需参数（宽高来自 pic_width/height 与 frame_cropping）。
struct H264SpsInfo {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint8_t profile_idc{0};
  std::uint8_t constraint_flags{0};
  std::uint8_t level_idc{0};
  std::uint8_t chroma_format_idc{1};
  std::uint8_t bit_depth_luma_minus8{0};
  std::uint8_t bit_depth_chroma_minus8{0};
};

// 一个 Annex-B 访问单元里与录制有关的事实：有没有 IDR、有没有 SPS/PPS（各取第一份）。
struct H264AccessUnitInfo {
  bool has_idr{false};
  bool has_sps{false};
  bool has_pps{false};
  std::vector<std::uint8_t> sps;
  std::vector<std::uint8_t> pps;
};

// 扫描 Annex-B 访问单元（不保留 VCL 载荷，只提取 SPS/PPS 与类型位）。
// 返回 false 表示输入为空或一个合法起始码都没有。
bool ScanH264AccessUnit(const std::uint8_t* data, std::size_t size, H264AccessUnitInfo* out);

// 解析 SPS 裸 NAL（含 1 字节 NAL 头，不含起始码）。失败返回 false（截断/非法指数哥伦布）。
bool ParseH264Sps(const std::uint8_t* nal, std::size_t size, H264SpsInfo* out);

class Mp4Muxer {
 public:
  Mp4Muxer();
  ~Mp4Muxer();
  Mp4Muxer(const Mp4Muxer&) = delete;
  Mp4Muxer& operator=(const Mp4Muxer&) = delete;

  // 创建 <final_path>.part（不覆盖已存在文件）并写 ftyp + mdat 占位头。
  // 目标 .part 已存在 -> AlreadyExists；目录不可写/创建失败 -> IoError/AccessDenied。
  Status Open(const std::string& final_path);

  // 追加一个 Annex-B 访问单元。首个样本必须 keyframe=true 且含 IDR 与可用 SPS/PPS。
  // 失败时调用方应 Abort（本对象不再可用）。
  Status AddSample(const std::uint8_t* annexb, std::size_t size, std::uint64_t pts_us,
                   bool keyframe);

  // 写 moov、回填 mdat 大小、校验文件、把 .part 不覆盖改名为最终 .mp4（重名自动换后缀）。
  Status Finish(std::uint64_t end_pts_us);

  // 关闭并删除 .part（幂等）。析构时若仍打开也会走这里。
  void Abort();

  bool is_open() const noexcept { return file_ != nullptr; }
  const std::string& final_path() const noexcept { return final_path_; }
  const std::string& part_path() const noexcept { return part_path_; }
  std::uint32_t width() const noexcept { return width_; }
  std::uint32_t height() const noexcept { return height_; }
  std::uint32_t sample_count() const noexcept {
    return static_cast<std::uint32_t>(samples_.size());
  }
  std::uint64_t duration_ms() const noexcept { return duration_ms_; }
  std::uint64_t bytes_written() const noexcept { return payload_bytes_; }

  // 独立的顶层盒子链校验：ftyp/mdat/moov 依次衔接且总长等于文件大小，moov 内有 avcC。
  // 供 Finish 在改名之前自证，也供测试与外部工具复用。
  static bool VerifyFile(const std::string& path, std::string* detail);

 private:
  struct Sample {
    std::uint32_t size{0};
    std::uint64_t offset{0};
    std::uint32_t pts_ms{0};
    bool sync{false};
  };

  bool WriteBytes(const void* data, std::size_t size);
  bool WriteU32At(std::uint64_t offset, std::uint32_t value);
  std::vector<std::uint8_t> BuildMoov(std::uint32_t end_ms) const;

  std::FILE* file_{nullptr};
  std::string final_path_;
  std::string part_path_;
  std::uint64_t mdat_start_{0};
  std::uint64_t payload_bytes_{0};
  std::uint64_t first_pts_us_{0};
  std::uint32_t last_pts_ms_{0};
  std::uint64_t duration_ms_{0};
  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::vector<std::uint8_t> sps_;
  std::vector<std::uint8_t> pps_;
  H264SpsInfo sps_info_{};
  std::vector<Sample> samples_;
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_MP4_MUXER_HPP_
