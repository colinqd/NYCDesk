// MP4 封装器单测：SPS 解析（含裁剪/高规格）、Annex-B 扫描、盒子结构与样本表、
// 坏输入拒收、.part 生命周期与不覆盖改名。用独立的小盒子解析器回读，不复用被测代码的写盒逻辑。

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "mp4_fixture.hpp"
#include "nycdesk/media/mp4_muxer.hpp"

namespace {

using nycdesk::media::H264AccessUnitInfo;
using nycdesk::media::H264SpsInfo;
using nycdesk::media::Mp4Muxer;
using nycdesk::test::PathExists;
using nycdesk::test::ReadRawFile;
using nycdesk::test::ScratchDirectory;
using namespace nycdesk_test::mp4;

}  // namespace

TEST(mp4_muxer_parse_sps_dimensions) {
  const std::vector<std::uint8_t> sps320 = Sps320();
  H264SpsInfo info{};
  CHECK(nycdesk::media::ParseH264Sps(sps320.data(), sps320.size(), &info));
  CHECK_EQ(info.width, 320u);
  CHECK_EQ(info.height, 240u);
  CHECK_EQ(info.profile_idc, 66u);
  CHECK_EQ(info.level_idc, 13u);

  const std::vector<std::uint8_t> sps640 = Sps640();
  CHECK(nycdesk::media::ParseH264Sps(sps640.data(), sps640.size(), &info));
  CHECK_EQ(info.width, 640u);
  CHECK_EQ(info.height, 480u);

  // 1080p：高度宏块 68*16=1088，靠 frame_cropping 裁到 1080（解析必须扣掉裁剪量）。
  const std::vector<std::uint8_t> sps1080 = HexBytes(kSps1080Hex);
  CHECK(nycdesk::media::ParseH264Sps(sps1080.data(), sps1080.size(), &info));
  CHECK_EQ(info.width, 1920u);
  CHECK_EQ(info.height, 1080u);

  // 截断 / 非 SPS 头 / 空：一律拒。
  CHECK(!nycdesk::media::ParseH264Sps(sps320.data(), 5, &info));
  const std::vector<std::uint8_t> not_sps = {0x68, 0xcb, 0x83, 0xcb, 0x20};
  CHECK(!nycdesk::media::ParseH264Sps(not_sps.data(), not_sps.size(), &info));
  CHECK(!nycdesk::media::ParseH264Sps(nullptr, 0, &info));
}

TEST(mp4_muxer_scan_access_unit) {
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x11);
  H264AccessUnitInfo info{};
  CHECK(nycdesk::media::ScanH264AccessUnit(key.data(), key.size(), &info));
  CHECK(info.has_idr);
  CHECK(info.has_sps);
  CHECK(info.has_pps);
  CHECK(info.sps == sps);
  CHECK(info.pps == pps);

  // 3 字节起始码同样识别。
  const std::vector<std::uint8_t> key3 = MakeKeyframeAu(sps, pps, 0x22, true);
  CHECK(nycdesk::media::ScanH264AccessUnit(key3.data(), key3.size(), &info));
  CHECK(info.has_idr && info.has_sps && info.has_pps);

  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x33);
  CHECK(nycdesk::media::ScanH264AccessUnit(delta.data(), delta.size(), &info));
  CHECK(!info.has_idr);
  CHECK(!info.has_sps);
  CHECK(!info.has_pps);

  const std::vector<std::uint8_t> garbage = {0x11, 0x22, 0x33, 0x44};
  CHECK(!nycdesk::media::ScanH264AccessUnit(garbage.data(), garbage.size(), &info));
  CHECK(!nycdesk::media::ScanH264AccessUnit(nullptr, 0, &info));
}

TEST(mp4_muxer_writes_valid_single_track_file) {
  ScratchDirectory scratch("nycd499-mux");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::string final_path = (scratch.root / "NYCDesk-screen-1000.mp4").u8string();
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x11);
  const std::vector<std::uint8_t> delta1 = MakeDeltaAu(0x22);
  const std::vector<std::uint8_t> delta2 = MakeDeltaAu(0x33);

  Mp4Muxer muxer;
  CHECK(nycdesk::IsOk(muxer.Open(final_path)));
  CHECK(PathExists(std::filesystem::u8path(final_path + ".part")));
  CHECK(nycdesk::IsOk(muxer.AddSample(key.data(), key.size(), 1'000'000, true)));
  CHECK(nycdesk::IsOk(muxer.AddSample(delta1.data(), delta1.size(), 1'033'333, false)));
  CHECK(nycdesk::IsOk(muxer.AddSample(delta2.data(), delta2.size(), 1'066'666, false)));
  CHECK(nycdesk::IsOk(muxer.Finish(1'100'000)));
  CHECK_EQ(muxer.sample_count(), 3u);
  CHECK_EQ(muxer.width(), 320u);
  CHECK_EQ(muxer.height(), 240u);
  CHECK_EQ(muxer.duration_ms(), 100u);
  CHECK_EQ(muxer.final_path(), final_path);
  CHECK(PathExists(std::filesystem::u8path(final_path)));
  CHECK(!PathExists(std::filesystem::u8path(final_path + ".part")));
  CHECK(Mp4Muxer::VerifyFile(final_path, nullptr));

  const std::vector<std::uint8_t> file = ReadWhole(std::filesystem::u8path(final_path));
  const std::vector<Box> top = ReadBoxes(file, 0, file.size());
  CHECK_EQ(top.size(), static_cast<std::size_t>(3));
  if (top.size() != 3) {
    return;
  }
  CHECK_EQ(top[0].type, std::string("ftyp"));
  CHECK_EQ(top[1].type, std::string("mdat"));
  CHECK_EQ(top[2].type, std::string("moov"));
  CHECK_EQ(top[0].offset + top[0].size, top[1].offset);
  CHECK_EQ(top[1].offset + top[1].size, top[2].offset);
  CHECK_EQ(top[2].offset + top[2].size, file.size());

  // avcC：profile/compat/level 与 SPS/PPS 原样。
  const Box* moov = FindBox(top, "moov");
  CHECK(moov != nullptr);
  const std::vector<Box> moov_children = ChildBoxes(file, *moov);
  const Box* mvhd = FindBox(moov_children, "mvhd");
  const Box* trak = FindBox(moov_children, "trak");
  CHECK(mvhd != nullptr && trak != nullptr);
  CHECK_EQ(Be32(file.data() + mvhd->offset + mvhd->header + 12), 1000u);  // timescale
  CHECK_EQ(Be32(file.data() + mvhd->offset + mvhd->header + 16), 100u);   // duration

  const std::vector<Box> trak_children = ChildBoxes(file, *trak);
  const Box* tkhd = FindBox(trak_children, "tkhd");
  const Box* mdia = FindBox(trak_children, "mdia");
  CHECK(tkhd != nullptr && mdia != nullptr);
  CHECK_EQ(Be32(file.data() + tkhd->offset + tkhd->size - 8), 320u << 16);
  CHECK_EQ(Be32(file.data() + tkhd->offset + tkhd->size - 4), 240u << 16);

  const std::vector<Box> mdia_children = ChildBoxes(file, *mdia);
  const Box* mdhd = FindBox(mdia_children, "mdhd");
  const Box* hdlr = FindBox(mdia_children, "hdlr");
  const Box* minf = FindBox(mdia_children, "minf");
  CHECK(mdhd != nullptr && hdlr != nullptr && minf != nullptr);
  CHECK_EQ(Be32(file.data() + mdhd->offset + mdhd->header + 12), 1000u);
  CHECK_EQ(Be32(file.data() + mdhd->offset + mdhd->header + 16), 100u);
  CHECK_EQ(std::memcmp(file.data() + hdlr->offset + hdlr->header + 8, "vide", 4), 0);

  const std::vector<Box> minf_children = ChildBoxes(file, *minf);
  const Box* stbl = FindBox(minf_children, "stbl");
  CHECK(stbl != nullptr);
  const std::vector<Box> stbl_children = ChildBoxes(file, *stbl);
  const Box* stsd = FindBox(stbl_children, "stsd");
  const Box* stts = FindBox(stbl_children, "stts");
  const Box* stss = FindBox(stbl_children, "stss");
  const Box* stsc = FindBox(stbl_children, "stsc");
  const Box* stsz = FindBox(stbl_children, "stsz");
  const Box* stco = FindBox(stbl_children, "stco");
  CHECK(stsd != nullptr && stts != nullptr && stss != nullptr && stsc != nullptr &&
        stsz != nullptr && stco != nullptr);
  if (stsd == nullptr || stts == nullptr || stss == nullptr || stsc == nullptr ||
      stsz == nullptr || stco == nullptr) {
    return;
  }

  // stsd: fullbox(4) + entry_count(4) -> avc1 sample entry（8 字节 sample entry 头 + 78 字节 visual）
  const std::size_t avc1_offset = stsd->offset + stsd->header + 8;
  CHECK_EQ(std::string(reinterpret_cast<const char*>(file.data() + avc1_offset + 4), 4),
           std::string("avc1"));
  const std::uint16_t avc1_width =
      static_cast<std::uint16_t>((file[avc1_offset + 8 + 6 + 2 + 2 + 2 + 12] << 8) |
                                 file[avc1_offset + 8 + 6 + 2 + 2 + 2 + 12 + 1]);
  const std::uint16_t avc1_height =
      static_cast<std::uint16_t>((file[avc1_offset + 8 + 6 + 2 + 2 + 2 + 12 + 2] << 8) |
                                 file[avc1_offset + 8 + 6 + 2 + 2 + 2 + 12 + 3]);
  CHECK_EQ(avc1_width, static_cast<std::uint16_t>(320));
  CHECK_EQ(avc1_height, static_cast<std::uint16_t>(240));
  const std::size_t avcc_offset = avc1_offset + 8 + 78;
  CHECK_EQ(std::string(reinterpret_cast<const char*>(file.data() + avcc_offset + 4), 4),
           std::string("avcC"));
  const std::uint8_t* avcc = file.data() + avcc_offset + 8;
  CHECK_EQ(avcc[0], static_cast<std::uint8_t>(1));
  CHECK_EQ(avcc[1], sps[1]);
  CHECK_EQ(avcc[2], sps[2]);
  CHECK_EQ(avcc[3], sps[3]);
  CHECK_EQ(avcc[4], static_cast<std::uint8_t>(0xFF));
  CHECK_EQ(avcc[5], static_cast<std::uint8_t>(0xE1));
  CHECK_EQ(avcc[6], static_cast<std::uint8_t>(sps.size() >> 8));
  CHECK_EQ(avcc[7], static_cast<std::uint8_t>(sps.size() & 0xFF));
  CHECK_EQ(std::memcmp(avcc + 8, sps.data(), sps.size()), 0);
  const std::size_t pps_field = 8 + sps.size();
  CHECK_EQ(avcc[pps_field], static_cast<std::uint8_t>(1));
  CHECK_EQ(avcc[pps_field + 1], static_cast<std::uint8_t>(pps.size() >> 8));
  CHECK_EQ(avcc[pps_field + 2], static_cast<std::uint8_t>(pps.size() & 0xFF));
  CHECK_EQ(std::memcmp(avcc + pps_field + 3, pps.data(), pps.size()), 0);

  // stts：3 个样本（33ms、33ms、34ms）→ 总时长 100ms。
  const std::uint32_t stts_entries = Be32(file.data() + stts->offset + stts->header + 4);
  std::uint32_t total_delta = 0;
  std::uint32_t total_count = 0;
  for (std::uint32_t index = 0; index < stts_entries; ++index) {
    const std::size_t at = stts->offset + stts->header + 8 + index * 8;
    total_count += Be32(file.data() + at);
    total_delta += Be32(file.data() + at) * Be32(file.data() + at + 4);
  }
  CHECK_EQ(total_count, 3u);
  CHECK_EQ(total_delta, 100u);

  // stss：只列同步样本 1。
  CHECK_EQ(Be32(file.data() + stss->offset + stss->header + 4), 1u);
  CHECK_EQ(Be32(file.data() + stss->offset + stss->header + 8), 1u);

  // stsc：单块，samples_per_chunk = 3。
  CHECK_EQ(Be32(file.data() + stsc->offset + stsc->header + 4), 1u);
  CHECK_EQ(Be32(file.data() + stsc->offset + stsc->header + 12), 3u);

  // stsz：3 个样本，大小 = 4 + NAL 长（SPS/PPS 不进样本）。
  CHECK_EQ(Be32(file.data() + stsz->offset + stsz->header + 4), 0u);
  CHECK_EQ(Be32(file.data() + stsz->offset + stsz->header + 8), 3u);
  const std::uint32_t expected_sizes[3] = {
      static_cast<std::uint32_t>(4 + IdrNal(0x11).size()),
      static_cast<std::uint32_t>(4 + DeltaNal(0x22).size()),
      static_cast<std::uint32_t>(4 + DeltaNal(0x33).size())};
  for (int index = 0; index < 3; ++index) {
    CHECK_EQ(Be32(file.data() + stsz->offset + stsz->header + 12 + index * 4),
             expected_sizes[index]);
  }

  // stco 指向 mdat 载荷起点；样本是 4 字节长度前缀的 AVCC。
  CHECK_EQ(Be32(file.data() + stco->offset + stco->header + 4), 1u);
  const std::uint32_t chunk_offset = Be32(file.data() + stco->offset + stco->header + 8);
  CHECK_EQ(static_cast<std::size_t>(chunk_offset), top[1].offset + top[1].header);
  CHECK_EQ(Be32(file.data() + chunk_offset), static_cast<std::uint32_t>(IdrNal(0x11).size()));
  CHECK_EQ(std::memcmp(file.data() + chunk_offset + 4, IdrNal(0x11).data(), IdrNal(0x11).size()),
           0);
  const std::uint32_t mdat_size = Be32(file.data() + top[1].offset);
  CHECK_EQ(static_cast<std::size_t>(mdat_size),
           top[1].header + expected_sizes[0] + expected_sizes[1] + expected_sizes[2]);
}

TEST(mp4_muxer_rejects_bad_first_samples) {
  ScratchDirectory scratch("nycd499-bad");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::string final_path = (scratch.root / "bad.mp4").u8string();
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x44);

  // 首帧不是 keyframe 位。
  {
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open(final_path)));
    CHECK_EQ(muxer.AddSample(delta.data(), delta.size(), 0, false),
             nycdesk::Status::InvalidArgument);
    muxer.Abort();
    CHECK(!PathExists(std::filesystem::u8path(final_path)));
    CHECK(!PathExists(std::filesystem::u8path(final_path + ".part")));
  }
  // keyframe 位 + 只有 P 片（没有真实 IDR）。
  {
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open(final_path)));
    CHECK_EQ(muxer.AddSample(delta.data(), delta.size(), 0, true),
             nycdesk::Status::InvalidArgument);
    muxer.Abort();
  }
  // IDR 但缺 SPS/PPS。
  {
    std::vector<std::uint8_t> only_idr;
    AppendNal(&only_idr, IdrNal(0x55));
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open(final_path)));
    CHECK_EQ(muxer.AddSample(only_idr.data(), only_idr.size(), 0, true),
             nycdesk::Status::InvalidArgument);
    muxer.Abort();
  }
  // 空/垃圾输入。
  {
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open(final_path)));
    const std::vector<std::uint8_t> junk = {1, 2, 3, 4};
    CHECK_EQ(muxer.AddSample(junk.data(), junk.size(), 0, true),
             nycdesk::Status::InvalidArgument);
    CHECK_EQ(muxer.AddSample(nullptr, 0, 0, true), nycdesk::Status::InvalidArgument);
    muxer.Abort();
  }
  // 没有样本就 Finish：不得产出文件。
  {
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open(final_path)));
    CHECK_EQ(muxer.Finish(1000), nycdesk::Status::InvalidArgument);
    CHECK(!PathExists(std::filesystem::u8path(final_path)));
    CHECK(!PathExists(std::filesystem::u8path(final_path + ".part")));
  }
}

TEST(mp4_muxer_pts_strictly_increasing_and_cropped_sps) {
  ScratchDirectory scratch("nycd499-pts");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::string final_path = (scratch.root / "pts.mp4").u8string();
  const std::vector<std::uint8_t> sps = HexBytes(kSps1080Hex);
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x66);
  const std::vector<std::uint8_t> delta = MakeDeltaAu(0x77);

  Mp4Muxer muxer;
  CHECK(nycdesk::IsOk(muxer.Open(final_path)));
  CHECK(nycdesk::IsOk(muxer.AddSample(key.data(), key.size(), 500'000, true)));
  // 同一时间戳/倒退的时间戳：必须被钳成严格递增（至少 1ms）。
  CHECK(nycdesk::IsOk(muxer.AddSample(delta.data(), delta.size(), 500'000, false)));
  CHECK(nycdesk::IsOk(muxer.AddSample(delta.data(), delta.size(), 499'000, false)));
  CHECK(nycdesk::IsOk(muxer.Finish(500'000)));
  CHECK_EQ(muxer.width(), 1920u);
  CHECK_EQ(muxer.height(), 1080u);
  CHECK(Mp4Muxer::VerifyFile(final_path, nullptr));

  const std::vector<std::uint8_t> file = ReadWhole(std::filesystem::u8path(final_path));
  const std::vector<Box> top = ReadBoxes(file, 0, file.size());
  const Box* moov = FindBox(top, "moov");
  CHECK(moov != nullptr);
  if (moov == nullptr) {
    return;
  }
  const std::vector<Box> moov_children = ChildBoxes(file, *moov);
  const Box* trak = FindBox(moov_children, "trak");
  CHECK(trak != nullptr);
  const std::vector<Box> trak_children =
      trak == nullptr ? std::vector<Box>() : ChildBoxes(file, *trak);
  const Box* mdia = FindBox(trak_children, "mdia");
  const std::vector<Box> mdia_children =
      mdia == nullptr ? std::vector<Box>() : ChildBoxes(file, *mdia);
  const Box* minf = FindBox(mdia_children, "minf");
  const std::vector<Box> minf_children =
      minf == nullptr ? std::vector<Box>() : ChildBoxes(file, *minf);
  const Box* stbl = FindBox(minf_children, "stbl");
  CHECK(stbl != nullptr);
  const std::vector<Box> stbl_children =
      stbl == nullptr ? std::vector<Box>() : ChildBoxes(file, *stbl);
  const Box* stts = FindBox(stbl_children, "stts");
  CHECK(stts != nullptr);
  if (stts == nullptr) {
    return;
  }
  const std::uint32_t entries = Be32(file.data() + stts->offset + stts->header + 4);
  std::uint32_t previous_end = 0;
  std::uint32_t last_delta = 0;
  for (std::uint32_t index = 0; index < entries; ++index) {
    const std::size_t at = stts->offset + stts->header + 8 + index * 8;
    const std::uint32_t count = Be32(file.data() + at);
    const std::uint32_t sample_delta = Be32(file.data() + at + 4);
    CHECK(sample_delta >= 1u);
    last_delta = sample_delta;
    previous_end += count * sample_delta;
  }
  CHECK_EQ(previous_end, 35u);  // 0 / +1ms / +2ms，末样本到结束补 33ms → 时长 35ms
  CHECK_EQ(last_delta, 33u);
}

TEST(mp4_muxer_no_overwrite_and_part_exclusive) {
  ScratchDirectory scratch("nycd499-overwrite");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::filesystem::path final_path = scratch.root / "NYCDesk-screen-42.mp4";
  CHECK(nycdesk::test::WriteRawFile(final_path, "user-file"));
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x12);

  // .part 已存在 → Open 拒绝（独占创建）。
  {
    Mp4Muxer muxer;
    CHECK(nycdesk::IsOk(muxer.Open((scratch.root / "dup.mp4").u8string())));
    muxer.Abort();
  }
  {
    const std::string part = (scratch.root / "dup.mp4.part").u8string();
    CHECK(nycdesk::test::WriteRawFile(std::filesystem::u8path(part), "stale"));
    Mp4Muxer muxer;
    CHECK_EQ(muxer.Open((scratch.root / "dup.mp4").u8string()),
             nycdesk::Status::AlreadyExists);
    std::error_code ignored;
    std::filesystem::remove(std::filesystem::u8path(part), ignored);
  }

  // 最终名已被用户文件占用：不覆盖，换后缀发布。
  Mp4Muxer muxer;
  CHECK(nycdesk::IsOk(muxer.Open(final_path.u8string())));
  CHECK(nycdesk::IsOk(muxer.AddSample(key.data(), key.size(), 1'000'000, true)));
  CHECK(nycdesk::IsOk(muxer.Finish(1'050'000)));
  CHECK_EQ(ReadRawFile(final_path), std::string("user-file"));
  CHECK(std::filesystem::u8path(muxer.final_path()) ==
        (scratch.root / "NYCDesk-screen-42-2.mp4"));
  CHECK(PathExists(std::filesystem::u8path(muxer.final_path())));
  CHECK(Mp4Muxer::VerifyFile(muxer.final_path(), nullptr));
}

TEST(mp4_muxer_verify_rejects_truncated_file) {
  ScratchDirectory scratch("nycd499-verify");
  CHECK(scratch.ok);
  if (!scratch.ok) {
    return;
  }
  const std::string final_path = (scratch.root / "ok.mp4").u8string();
  const std::vector<std::uint8_t> sps = Sps320();
  const std::vector<std::uint8_t> pps = Pps();
  const std::vector<std::uint8_t> key = MakeKeyframeAu(sps, pps, 0x13);
  Mp4Muxer muxer;
  CHECK(nycdesk::IsOk(muxer.Open(final_path)));
  CHECK(nycdesk::IsOk(muxer.AddSample(key.data(), key.size(), 0, true)));
  CHECK(nycdesk::IsOk(muxer.Finish(40'000)));
  CHECK(Mp4Muxer::VerifyFile(final_path, nullptr));

  const std::vector<std::uint8_t> whole = ReadWhole(std::filesystem::u8path(final_path));
  const std::string truncated(whole.begin(), whole.end() - 10);
  const std::filesystem::path bad = scratch.root / "truncated.mp4";
  CHECK(nycdesk::test::WriteRawFile(bad, truncated));
  std::string detail;
  CHECK(!Mp4Muxer::VerifyFile(bad.u8string(), &detail));
  CHECK(!detail.empty());
  CHECK(!Mp4Muxer::VerifyFile((scratch.root / "missing.mp4").u8string(), nullptr));
}
