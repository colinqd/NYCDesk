// 日志里的敏感串（口令、配对码）只允许出现长度与固定占位。
//
// 为什么连 sha8 一起删掉（NYCD-352 F-01 / NYCD-351 N-01）：6 位配对码只有 10^6 种、
// 口令的熵也不足以抵抗离线穷举，SHA-256 前 4 字节就是一个可在 GPU 上秒级还原的指纹；
// 扫描码序列（含 Shift 位）更是逐字符可还原。跨跳排障只需要长度：某一跳把字符串截断、
// 多做/少做一次编码转换，长度先变，而长度本身不泄露任何字符。

#ifndef NYCDESK_COMMON_REDACT_HPP_
#define NYCDESK_COMMON_REDACT_HPP_

#include <string>
#include <string_view>

namespace nycdesk {

// `pwd_hop=<hop> len=<N>` 里 `pwd_hop` 之后的那一段。
inline std::string RedactedLengthTag(std::string_view secret) {
  return "len=" + std::to_string(secret.size());
}

// `pair_code=<redacted> pair_code_len=<N>` 里 `pair_code=` 之后的那一段。
// 为什么占位值是 `<redacted>` 而不是把长度塞进同一个 token：消费方（桌面壳
// `hostLineValue`、脚本 grep）按空格切字段，token 里再带空格会被截成半个值。
inline std::string RedactedPairCodeTag(std::string_view code) {
  return std::string("<redacted> pair_code_len=") + std::to_string(code.size());
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_REDACT_HPP_
