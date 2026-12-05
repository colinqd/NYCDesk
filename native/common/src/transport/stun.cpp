// RFC 5389 客户端侧编解码的唯一实现（见 stun.hpp 的范围说明）。
//
// 三处容易写歪、且写歪之后症状很难看的地方，注释里逐条说明：
//   1. 属性体的前两个字节是 reserved(0) + family，不是 family + reserved 的顺序 —— 写反了
//      服务端照样回包，客户端只是"解析不出地址"，看起来像网络问题；
//   2. 属性长度必须按 4 字节对齐补齐（RFC 5389 §15），漏了会从错误的偏移继续读属性；
//   3. XOR 的两个对象不同：端口异或 magic cookie 的高 16 位，地址异或 4 字节 cookie。

#include "nycdesk/transport/stun.hpp"

#include <cstdio>
#include <cstring>

namespace nycdesk {
namespace transport {
namespace {

constexpr std::uint32_t kMagicCookie = 0x2112A442u;
constexpr std::uint16_t kTypeBindingRequest = 0x0001;
constexpr std::uint16_t kTypeBindingSuccess = 0x0101;
constexpr std::uint16_t kAttrXorMappedAddress = 0x0020;
constexpr std::uint16_t kAttrOtherAddress = 0x802C;
constexpr std::uint8_t kFamilyIPv4 = 0x01;

std::uint16_t ReadU16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t ReadU32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) | (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

void WriteU16(std::uint8_t* data, std::uint16_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 8);
  data[1] = static_cast<std::uint8_t>(value & 0xFF);
}

void WriteU32(std::uint8_t* data, std::uint32_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 24);
  data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  data[3] = static_cast<std::uint8_t>(value & 0xFF);
}

// 读一条 MAPPED-ADDRESS 形状的属性值（8 字节：reserved, family, port, ipv4）。
// xor_port/xor_ip 决定是否按 XOR-MAPPED-ADDRESS 解（OTHER-ADDRESS 不异或）。
void ReadAddressAttribute(const std::uint8_t* value, bool xor_mapped, char* host, std::size_t host_cap,
                          std::uint16_t* port) {
  const std::uint8_t family = value[1];
  if (family != kFamilyIPv4) {
    *port = 0;
    if (host_cap > 0) {
      host[0] = '\0';
    }
    return;
  }
  std::uint16_t raw_port = ReadU16(value + 2);
  std::uint8_t raw_ip[4] = {value[4], value[5], value[6], value[7]};
  if (xor_mapped) {
    raw_port = static_cast<std::uint16_t>(raw_port ^ static_cast<std::uint16_t>(kMagicCookie >> 16));
    const std::uint32_t cookie = kMagicCookie;
    raw_ip[0] = static_cast<std::uint8_t>(raw_ip[0] ^ ((cookie >> 24) & 0xFF));
    raw_ip[1] = static_cast<std::uint8_t>(raw_ip[1] ^ ((cookie >> 16) & 0xFF));
    raw_ip[2] = static_cast<std::uint8_t>(raw_ip[2] ^ ((cookie >> 8) & 0xFF));
    raw_ip[3] = static_cast<std::uint8_t>(raw_ip[3] ^ (cookie & 0xFF));
  }
  if (host_cap > 0) {
    std::snprintf(host, host_cap, "%u.%u.%u.%u", static_cast<unsigned>(raw_ip[0]),
                  static_cast<unsigned>(raw_ip[1]), static_cast<unsigned>(raw_ip[2]),
                  static_cast<unsigned>(raw_ip[3]));
  }
  *port = raw_port;
}

}  // namespace

void BuildBindingRequest(const std::uint8_t transaction_id[kStunTransactionIdBytes],
                         std::vector<std::uint8_t>* out) {
  if (out == nullptr) {
    return;
  }
  out->assign(kStunHeaderBytes, 0);
  WriteU16(out->data(), kTypeBindingRequest);
  WriteU16(out->data() + 2, 0);  // 无属性
  WriteU32(out->data() + 4, kMagicCookie);
  if (transaction_id != nullptr) {
    std::memcpy(out->data() + 8, transaction_id, kStunTransactionIdBytes);
  }
}

bool ParseBindingResponse(ByteSpan datagram, StunBindingResult* out) {
  if (out == nullptr) {
    return false;
  }
  *out = StunBindingResult{};
  if (datagram.data == nullptr || datagram.size < kStunHeaderBytes) {
    return false;
  }
  // 高 2 位必须为 0，类型必须是 Binding Success，magic cookie 必须对 —— 三条一起才叫"确实是 STUN"。
  if ((datagram.data[0] & 0xC0) != 0 || ReadU16(datagram.data) != kTypeBindingSuccess ||
      ReadU32(datagram.data + 4) != kMagicCookie) {
    return false;
  }
  const std::size_t body_length = ReadU16(datagram.data + 2);
  if (kStunHeaderBytes + body_length > datagram.size) {
    return false;
  }

  bool found_mapped = false;
  std::size_t offset = kStunHeaderBytes;
  const std::size_t end = kStunHeaderBytes + body_length;
  while (offset + 4 <= end) {
    const std::uint16_t attr_type = ReadU16(datagram.data + offset);
    const std::size_t attr_length = ReadU16(datagram.data + offset + 2);
    const std::size_t value_offset = offset + 4;
    if (value_offset + attr_length > end) {
      return false;  // 长度字段越界：整条不可信，别按它继续读
    }
    if (attr_length >= 8) {
      if (attr_type == kAttrXorMappedAddress) {
        ReadAddressAttribute(datagram.data + value_offset, true, out->mapped_host,
                             sizeof(out->mapped_host), &out->mapped_port);
        found_mapped = out->mapped_port != 0;
      } else if (attr_type == kAttrOtherAddress) {
        ReadAddressAttribute(datagram.data + value_offset, false, out->other_host,
                             sizeof(out->other_host), &out->other_port);
      }
    }
    // §15：属性按 4 字节对齐补齐，长度字段本身不含补齐字节。
    offset = value_offset + attr_length + ((4 - (attr_length % 4)) % 4);
  }
  out->ok = found_mapped;
  return out->ok;
}

}  // namespace transport
}  // namespace nycdesk
