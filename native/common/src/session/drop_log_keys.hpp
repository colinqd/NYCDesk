// 解码失败日志里的键名列表（会话通道与文件通道共用）。
//
// 日志只列键名：值里可能有文件名/目录结构，而「缺了哪些键」才是排障要看的。
// 键名按报文里的顺序原样列出（生成器的编码顺序固定，所以同一类坏消息总是同一行）。

#ifndef NYCDESK_COMMON_SRC_SESSION_DROP_LOG_KEYS_HPP_
#define NYCDESK_COMMON_SRC_SESSION_DROP_LOG_KEYS_HPP_

#include <cstddef>
#include <string>
#include <string_view>

#include "nycdesk/json/json.hpp"

namespace nycdesk {
namespace session {

inline std::string DropLogKeysOf(const json::Value& root) {
  std::string keys;
  const std::size_t count = root.size();
  for (std::size_t index = 0; index < count && index < 16; ++index) {
    std::string_view key;
    const json::Value* value = nullptr;
    if (!root.TryEntry(index, &key, &value)) {
      break;
    }
    if (!keys.empty()) {
      keys.push_back(',');
    }
    keys.append(key);
  }
  return keys;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_COMMON_SRC_SESSION_DROP_LOG_KEYS_HPP_
