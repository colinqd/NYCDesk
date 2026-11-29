// 定长字符缓冲的写入：截断 + 保证以 '\0' 结尾。
//
// 为什么收在 common：会话配置里的 host/bind_addr 都是 char[N]，三个壳（client / host / FFI）
// 各写一份「拷多少、补不补 '\0'」的结果，是最典型的差一字节错误 —— 少补一个 '\0' 时
// 表现是「地址后面多几个垃圾字符」，而报错指向的是 DNS 解析失败。

#ifndef NYCDESK_COMMON_TEXT_HPP_
#define NYCDESK_COMMON_TEXT_HPP_

#include <cstddef>
#include <cstring>

namespace nycdesk {

// 把 source 写进 dest（容量 capacity，含结尾 '\0'）。source 为 nullptr 时写成空串。
// capacity 为 0 时什么都不写（没有空间可写，也没有位置可放 '\0'）。
inline void CopyTextTruncated(char* dest, std::size_t capacity, const char* source) noexcept {
  if (dest == nullptr || capacity == 0) {
    return;
  }
  if (source == nullptr) {
    dest[0] = '\0';
    return;
  }
  std::size_t length = std::strlen(source);
  if (length >= capacity) {
    length = capacity - 1;
  }
  std::memcpy(dest, source, length);
  dest[length] = '\0';
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_TEXT_HPP_
