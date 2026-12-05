// B7 媒体包头字节级契约单测（QA F10）。
//
// 为什么单独成文件：媒体包头是「三端唯一共享的二进制格式」，字节序/偏移错一个字节，
// Windows 主机、Android 控制端、Dart 侧三方就会各自「看起来都正常」地互相看不懂。
// 这 20 个字节的契约原来只在 Go 侧有测试，C++ 侧仅靠 frame_assembler 的间接用例覆盖——
// QA 的原始 C++ 套件丢失后，四处（字节序、越界、非对齐、布局）就完全裸奔了。
//
// 覆盖四块（与 QA F10 的四点一一对应）：
//   1. PackMediaHeader 逐字节小端（flags/frame_id/timestamp/display_id 四个宽度都验）；
//   2. UnpackMediaHeader 越界（size=19 / size=0 / data=nullptr / out=nullptr）
//      → 必须返回 false，且**绝不写 out**（用哨兵值验证，不是只看返回值）；
//   3. 非对齐缓冲（data()+1）解析必须成功——这是 memcpy/逐字节读 vs 强制转
//      uint32_t* 的分水岭，只有后者会在某些 ARM 上崩；
//   4. 布局固定：sizeof == 20 且十个字段的 offset 逐一对齐（0/1/2/4/8/10/12/16/17/18）。
//
// 纪律：断言写的是**协议约定值**（0xBB/0xAA、04 03 02 01），不是「跑一遍看看结果」；
// 实现一旦被「顺手优化」成大端或改了字段顺序，这里直接红。

#include "nycdesk/protocol_gen.hpp"

#include "mini_test.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using nycdesk::protocol::kMediaHeaderSize;
using nycdesk::protocol::MediaHeader;
using nycdesk::protocol::PackMediaHeader;
using nycdesk::protocol::UnpackMediaHeader;

// 全字段非零的样本：任何一个字节写错/读错都会落到断言里。
// 每个字段取「高低字节都非零且各自不同」的值，这样字节序错了必然被抓住
// （只填 0x01 只会在小端/大端下都出现 01 00，容易漏）。
MediaHeader MakeSampleHeader() {
  MediaHeader header;
  header.version = 0x01;
  header.kind = 0x02;
  header.flags = 0xAABB;
  header.frame_id = 0x01020304;
  header.frag_index = 0x1122;
  header.frag_total = 0x3344;
  header.timestamp_ms = 0x0A0B0C0D;
  header.stream_id = 0x05;
  header.duration_ms = 0x06;
  header.display_id = 0x7788;
  return header;
}

// 哨兵头：越界用例里先把它填成这个值，解析失败后必须原封不动。
MediaHeader MakeSentinelHeader() {
  MediaHeader header;
  header.version = 0xCC;
  header.kind = 0xCC;
  header.flags = 0xCCCC;
  header.frame_id = 0xCCCCCCCC;
  header.frag_index = 0xCCCC;
  header.frag_total = 0xCCCC;
  header.timestamp_ms = 0xCCCCCCCC;
  header.stream_id = 0xCC;
  header.duration_ms = 0xCC;
  header.display_id = 0xCCCC;
  return header;
}

bool IsSentinelIntact(const MediaHeader& header) {
  const MediaHeader sentinel = MakeSentinelHeader();
  return header.version == sentinel.version && header.kind == sentinel.kind &&
         header.flags == sentinel.flags && header.frame_id == sentinel.frame_id &&
         header.frag_index == sentinel.frag_index && header.frag_total == sentinel.frag_total &&
         header.timestamp_ms == sentinel.timestamp_ms && header.stream_id == sentinel.stream_id &&
         header.duration_ms == sentinel.duration_ms && header.display_id == sentinel.display_id;
}

bool SameHeader(const MediaHeader& left, const MediaHeader& right) {
  return left.version == right.version && left.kind == right.kind && left.flags == right.flags &&
         left.frame_id == right.frame_id && left.frag_index == right.frag_index &&
         left.frag_total == right.frag_total && left.timestamp_ms == right.timestamp_ms &&
         left.stream_id == right.stream_id && left.duration_ms == right.duration_ms &&
         left.display_id == right.display_id;
}

}  // namespace

// ---------------------------------------------------------------------------
// 4) 布局（编译期断言 + 运行时对偶）
//
// static_assert 放在文件作用域：布局一改，**整个测试二进制编译失败**（WERROR 下更是硬失败），
// 而不是等到某个用例报运行时错误——这是二进制契约该有的强度。
// ---------------------------------------------------------------------------

static_assert(sizeof(MediaHeader) == 20, "MediaHeader 必须是 20 字节（协议 [media.header].size）");
static_assert(kMediaHeaderSize == 20, "kMediaHeaderSize 必须与 [media.header].size 一致");

static_assert(offsetof(MediaHeader, version) == 0, "version 必须在 offset 0");
static_assert(offsetof(MediaHeader, kind) == 1, "kind 必须在 offset 1");
static_assert(offsetof(MediaHeader, flags) == 2, "flags 必须在 offset 2");
static_assert(offsetof(MediaHeader, frame_id) == 4, "frame_id 必须在 offset 4");
static_assert(offsetof(MediaHeader, frag_index) == 8, "frag_index 必须在 offset 8");
static_assert(offsetof(MediaHeader, frag_total) == 10, "frag_total 必须在 offset 10");
static_assert(offsetof(MediaHeader, timestamp_ms) == 12, "timestamp_ms 必须在 offset 12");
static_assert(offsetof(MediaHeader, stream_id) == 16, "stream_id 必须在 offset 16");
static_assert(offsetof(MediaHeader, duration_ms) == 17, "duration_ms 必须在 offset 17（schema_rev 24 把保留字节改成帧时长；字节数没变）");
static_assert(offsetof(MediaHeader, display_id) == 18, "display_id 必须在 offset 18");

TEST(protocol_header_layout_is_fixed) {
  // 运行时对偶：让「布局」这件事在 ctest 输出里也留一条 OK，而不是只在编译期发生。
  CHECK_EQ(static_cast<std::size_t>(sizeof(MediaHeader)), static_cast<std::size_t>(20));
  CHECK_EQ(static_cast<std::size_t>(kMediaHeaderSize), static_cast<std::size_t>(20));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, version)), static_cast<std::size_t>(0));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, kind)), static_cast<std::size_t>(1));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, flags)), static_cast<std::size_t>(2));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, frame_id)), static_cast<std::size_t>(4));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, frag_index)), static_cast<std::size_t>(8));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, frag_total)), static_cast<std::size_t>(10));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, timestamp_ms)), static_cast<std::size_t>(12));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, stream_id)), static_cast<std::size_t>(16));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, duration_ms)), static_cast<std::size_t>(17));
  CHECK_EQ(static_cast<std::size_t>(offsetof(MediaHeader, display_id)), static_cast<std::size_t>(18));
}

// ---------------------------------------------------------------------------
// 1) 逐字节小端
// ---------------------------------------------------------------------------

TEST(protocol_header_pack_is_little_endian) {
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(MakeSampleHeader());
  CHECK_EQ(packed.size(), static_cast<std::size_t>(20));

  // 单字节字段：原样放在 0/1。
  CHECK_EQ(static_cast<unsigned>(packed[0]), 0x01u);  // version
  CHECK_EQ(static_cast<unsigned>(packed[1]), 0x02u);  // kind

  // flags = 0xAABB → 低字节先出（0xBB 在 [2]，0xAA 在 [3]）。
  CHECK_EQ(static_cast<unsigned>(packed[2]), 0xBBu);
  CHECK_EQ(static_cast<unsigned>(packed[3]), 0xAAu);

  // frame_id = 0x01020304 → [4..7] = 04 03 02 01。
  CHECK_EQ(static_cast<unsigned>(packed[4]), 0x04u);
  CHECK_EQ(static_cast<unsigned>(packed[5]), 0x03u);
  CHECK_EQ(static_cast<unsigned>(packed[6]), 0x02u);
  CHECK_EQ(static_cast<unsigned>(packed[7]), 0x01u);

  // frag_index = 0x1122 → [8]=0x22，[9]=0x11；frag_total = 0x3344 → [10]=0x44，[11]=0x33。
  CHECK_EQ(static_cast<unsigned>(packed[8]), 0x22u);
  CHECK_EQ(static_cast<unsigned>(packed[9]), 0x11u);
  CHECK_EQ(static_cast<unsigned>(packed[10]), 0x44u);
  CHECK_EQ(static_cast<unsigned>(packed[11]), 0x33u);

  // timestamp_ms = 0x0A0B0C0D → [12..15] = 0D 0C 0B 0A。
  CHECK_EQ(static_cast<unsigned>(packed[12]), 0x0Du);
  CHECK_EQ(static_cast<unsigned>(packed[13]), 0x0Cu);
  CHECK_EQ(static_cast<unsigned>(packed[14]), 0x0Bu);
  CHECK_EQ(static_cast<unsigned>(packed[15]), 0x0Au);

  // stream_id=[16]、duration_ms=[17]（旧名 reserved）；display_id = 0x7788 → [18]=0x88，[19]=0x77。
  CHECK_EQ(static_cast<unsigned>(packed[16]), 0x05u);
  CHECK_EQ(static_cast<unsigned>(packed[17]), 0x06u);
  CHECK_EQ(static_cast<unsigned>(packed[18]), 0x88u);
  CHECK_EQ(static_cast<unsigned>(packed[19]), 0x77u);
}

TEST(protocol_header_pack_unpack_round_trip) {
  const MediaHeader source = MakeSampleHeader();
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(source);

  MediaHeader parsed;
  CHECK(UnpackMediaHeader(packed.data(), packed.size(), &parsed));
  CHECK(SameHeader(source, parsed));

  // 全 0 的头也要能往返（合法帧：version=0/kind=0 由上层校验，不是格式错误）。
  const MediaHeader zeroed;
  const std::array<std::uint8_t, kMediaHeaderSize> packed_zero = PackMediaHeader(zeroed);
  MediaHeader parsed_zero;
  parsed_zero.flags = 0xFFFF;  // 先弄脏，确认 unpack 真的写了
  CHECK(UnpackMediaHeader(packed_zero.data(), packed_zero.size(), &parsed_zero));
  CHECK(SameHeader(zeroed, parsed_zero));
}

TEST(protocol_header_unpack_accepts_trailing_payload) {
  // size > 20 是常态：包头后面紧跟媒体载荷，解析必须只看前 20 字节。
  const MediaHeader source = MakeSampleHeader();
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(source);
  std::vector<std::uint8_t> frame(packed.begin(), packed.end());
  for (std::uint8_t index = 0; index < 32; ++index) {
    frame.push_back(static_cast<std::uint8_t>(0xF0u + index));
  }

  MediaHeader parsed;
  CHECK(UnpackMediaHeader(frame.data(), frame.size(), &parsed));
  CHECK(SameHeader(source, parsed));
}

// ---------------------------------------------------------------------------
// 2) 越界必须失败，且不得写 out
// ---------------------------------------------------------------------------

TEST(protocol_header_unpack_rejects_short_buffer_without_writing_out) {
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(MakeSampleHeader());

  // size = 19（差一个字节）与 size = 0：都必须是 false，且 out 原封不动。
  // 只查返回值是不够的——第一版可以在校验前就先写 out->version，返回值仍然是 false，
  // 调用方拿着一个「半写」的 header 去用，比直接崩溃更难查。
  const std::size_t sizes[] = {19u, 0u};
  for (const std::size_t size : sizes) {
    MediaHeader out = MakeSentinelHeader();
    CHECK(!UnpackMediaHeader(packed.data(), size, &out));
    CHECK(IsSentinelIntact(out));
  }
}

TEST(protocol_header_unpack_rejects_null_arguments_without_writing_out) {
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(MakeSampleHeader());

  MediaHeader out = MakeSentinelHeader();
  CHECK(!UnpackMediaHeader(nullptr, packed.size(), &out));
  CHECK(IsSentinelIntact(out));

  // out == nullptr 时只要不崩就算过；data=nullptr 且 out=nullptr 的组合一并覆盖。
  CHECK(!UnpackMediaHeader(packed.data(), packed.size(), nullptr));
  CHECK(!UnpackMediaHeader(nullptr, 0, nullptr));
}

TEST(protocol_header_unpack_boundary_size_twenty_succeeds) {
  // 边界另一侧：恰好 20 字节必须成功（防止「越界校验写成 `size <= 20` 返回 false」）。
  const MediaHeader source = MakeSampleHeader();
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(source);
  MediaHeader parsed;
  CHECK(UnpackMediaHeader(packed.data(), 20, &parsed));
  CHECK(SameHeader(source, parsed));
}

// ---------------------------------------------------------------------------
// 3) 非对齐缓冲
// ---------------------------------------------------------------------------

TEST(protocol_header_unpack_accepts_misaligned_buffer) {
  // 真实链路里包头很少正好落在分配块起始位置（前面有其它报文/头部）。
  // 强制转 uint32_t* 的实现在 x86 上能过、在部分 ARM 上 SIGBUS——
  // 这条用例是那种「本机能过、端上崩」的 net。
  const MediaHeader source = MakeSampleHeader();
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(source);

  std::vector<std::uint8_t> shifted;
  shifted.reserve(packed.size() + 1);
  shifted.push_back(0x7F);  // 故意错开一个字节
  shifted.insert(shifted.end(), packed.begin(), packed.end());

  MediaHeader parsed;
  CHECK(UnpackMediaHeader(shifted.data() + 1, kMediaHeaderSize, &parsed));
  CHECK(SameHeader(source, parsed));

  // 再错开 3 个字节（让 uint32 字段落在 data()+7，奇数地址）。
  std::vector<std::uint8_t> shifted_three(3, 0x5A);
  shifted_three.insert(shifted_three.end(), packed.begin(), packed.end());
  MediaHeader parsed_three;
  CHECK(UnpackMediaHeader(shifted_three.data() + 3, kMediaHeaderSize, &parsed_three));
  CHECK(SameHeader(source, parsed_three));
}
