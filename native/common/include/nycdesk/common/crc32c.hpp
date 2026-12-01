// CRC32C（Castagnoli，多项式 0x1EDC6F41 / 反转 0x82F63B78）块校验。
//
// 为什么是 CRC32C 而不是 CRC32：校验对象是"对端已经收到的字节"，与网卡/RDMA 硬件校验用
// 同一个多项式，将来把这条通道下沉到零拷贝/硬件校验时口径不用改。
//
// 为什么不做整文件校验：整文件 SHA-256 已经在协议里；逐块 CRC 的唯一目的是**早失败**——
// 发现坏块时立刻取消，不让用户白等一整份文件的传输时间。CRC 的碰撞在"TLS 已保证传输完整性、
// 这里只防内存/落盘错位"的威胁模型下足够。
//
// 实现是查表版（256 项，首次调用时构建）。没有走 SSE4.2 的 `_mm_crc32_u64`：那需要平台头与
// 目标开关，而 common 的第一条纪律是零平台头。相对每个块还要做的 base64 与 JSON 编码，
// 查表的成本可以忽略。

#ifndef NYCDESK_COMMON_CRC32C_HPP_
#define NYCDESK_COMMON_CRC32C_HPP_

#include <cstdint>

#include "nycdesk/common/bytes.hpp"

namespace nycdesk {

// 计算 data 的 CRC32C 终值（已做最终异或，可直接与 wire 上的 crc32c 字段比较）。
// 空输入返回 0：CRC32C 对空串的终值就是 0，与常见实现（RFC 3720 附录）一致。
std::uint32_t Crc32c(ByteSpan data) noexcept;

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_CRC32C_HPP_
