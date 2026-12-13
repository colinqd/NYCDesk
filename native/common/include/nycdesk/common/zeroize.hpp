// 显式清零（不依赖编译器「写后没人读」的优化判断）。
//
// 为什么要单独一处：`std::fill` / `memset` 到一块即将释放的缓冲上时，编译器有权把写入
// 整个删掉——于是「用完清零」在源码里成立、在二进制里不成立。口令、会话密钥、明文帧
// 都只能走这条不会被动优化的路径。
//
// 平台无关：只写普通内存，不碰 OS 安全 API；平台层若需要 `SecureZeroMemory` 语义，
// 语义与这里等价，不必再分叉一份。

#ifndef NYCDESK_COMMON_ZEROIZE_HPP_
#define NYCDESK_COMMON_ZEROIZE_HPP_

#include <cstddef>
#include <string>

namespace nycdesk {

// 把 size 字节清零。data 为空或 size 为 0 时什么都不做。
void SecureZero(void* data, std::size_t size) noexcept;

// 清零字符串的内容，然后清空并把容量还给分配器（避免明文留在空闲块里）。
// 空串是合法输入（幂等）。
void SecureZeroString(std::string* value) noexcept;

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_ZEROIZE_HPP_
