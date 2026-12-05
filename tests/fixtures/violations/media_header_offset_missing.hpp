// 夹具：MediaHeader 缺 display_id（offset 18 丢失）。
// 期望：contract_check.py 的 media_header_ext 判红。

struct MediaHeader {
  std::uint8_t version{};
  std::uint8_t kind{};
  std::uint16_t flags{};
  std::uint32_t frame_id{};
  std::uint16_t frag_index{};
  std::uint16_t frag_total{};
  std::uint32_t timestamp_ms{};
  std::uint8_t stream_id{};
  std::uint8_t duration_ms{};
};

static_assert(sizeof(MediaHeader) == kMediaHeaderSize, "MediaHeader must be exactly 20 bytes");
