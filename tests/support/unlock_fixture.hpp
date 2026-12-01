// 解锁服务用例共用的夹具：按种子生成 HmacKey。
//
// 为什么抽出来：`KeyWithSeed` 在 unlock_client / unlock_protocol 两份用例里逐字相同
// （dup 门禁的 97 token 块就是从 `#include` 一直连到它的函数体）。播种方式必须统一 ——
// 两个用例验的是同一条协议的收发两端，密钥派生不一致就会在「谁的 key 对」上互相打架。
// 这里只放夹具，不认识被测对象。

#ifndef NYCDESK_TESTS_SUPPORT_UNLOCK_FIXTURE_HPP_
#define NYCDESK_TESTS_SUPPORT_UNLOCK_FIXTURE_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace test_support {

inline unlock::HmacKey KeyWithSeed(std::uint8_t seed) {
  unlock::HmacKey key;
  for (std::size_t index = 0; index < key.bytes.size(); ++index) {
    key.bytes[index] = static_cast<std::uint8_t>(seed + index);
  }
  return key;
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_UNLOCK_FIXTURE_HPP_
