// 配对码的规范化与格式（三端契约里的 C++ 一半）。
//
// 为什么规范化必须是一个**共享**的判定而不是各调用点自己处理：码是 SRP 口令的原文，
// 宿主用 `--require-code ABCD-1234`、主控端用 `--code abcd 1234` 时，两边对"什么算同一个码"
// 的答案必须逐字节相同，否则用户看到的是"码明明对、配对失败"。Go 侧同一套实现是
// server/signaling/internal/registry/paircode.go 的 NormalizePairCode，两侧单测读同一份
// 取值向量（tests/fixtures/paircode_vectors.json）。
//
// 格式：新码 8 位、字符取自 kPairCodeAlphabet（32 个：'1'-'9' + A-Z 去掉 I/L/O）；
// 旧码 6 位纯十进制在迁移期继续受理 —— 用户手里可能还有一张写着 6 位数字的便签。
//
// 实现放头文件（inline）而不是 .cpp：native/common 的源文件清单是手写的两份（common 与
// win_media），多加一个 .cpp 就要同时改两份清单，否则只有一份构建会漏编（common_sync 门禁
// 的存在理由）。这一层只有字符串处理，没有状态。

#ifndef NYCDESK_COMMON_PAIR_CODE_HPP_
#define NYCDESK_COMMON_PAIR_CODE_HPP_

#include <cstddef>
#include <string>
#include <string_view>

namespace nycdesk {

// 新码字符集。去掉 0/O 与 I/L 是因为它们在等宽字体与手写里互认；'1' 保留 ——
// 方案 §3 的展示样例 A1B2-C3D4 与共享向量 ABCD-1234 都含它，字符表以共享文件为准。
inline constexpr std::string_view kPairCodeAlphabet = "123456789ABCDEFGHJKMNPQRSTUVWXYZ";
inline constexpr std::size_t kPairCodeLength = 8;
inline constexpr std::size_t kLegacyPairCodeLength = 6;

// 去掉所有空格与连字符、拉丁小写转大写，然后判断长度与字符集。
//
// 合法时返回规范形式；不合法返回**空串**。空串不是"一个空的码"，而是"这个输入不能当码用"
// —— 调用方据此区分 PAIR_CODE_REQUIRED（没给码）与 PAIR_CODE_INVALID（给的不是码）。
inline std::string NormalizePairCode(std::string_view raw) {
  std::string text;
  text.reserve(raw.size());
  for (const char character : raw) {
    if (character == ' ' || character == '-') {
      continue;
    }
    if (character >= 'a' && character <= 'z') {
      text.push_back(static_cast<char>(character - ('a' - 'A')));
      continue;
    }
    text.push_back(character);
  }
  const auto all_in = [&text](std::string_view allowed) {
    for (const char character : text) {
      if (allowed.find(character) == std::string_view::npos) {
        return false;
      }
    }
    return true;
  };
  if (text.size() == kLegacyPairCodeLength && all_in("0123456789")) {
    return text;
  }
  if (text.size() == kPairCodeLength && all_in(kPairCodeAlphabet)) {
    return text;
  }
  return std::string();
}

// 报告 code 是否**已经是**规范形式且合法。
//
// 判据是"规范化之后还是它自己"：码表与 wire 上只认规范形式，带连字符或小写的输入必须在
// 进入系统的那一步被 NormalizePairCode 转掉。宽松版（内部先规范化再判合法）会让
// "--pair-code 收下了一个带连字符的值"看起来没问题，但落盘的是原始值、下一条路径按
// 规范形式比较 —— 症状是"设上了、重启后又对不上"。
inline bool ValidPairCode(std::string_view code) {
  return !code.empty() && NormalizePairCode(code) == code;
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_PAIR_CODE_HPP_
