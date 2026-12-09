// 配对码的规范化与格式（三端契约里的 C++ 一半）。
//
// 为什么规范化必须是一个**共享**的判定而不是各调用点自己处理：码是 SRP 口令的原文，
// 宿主用 `--require-code ABCD-1234`、主控端用 `--code abcd 1234` 时，两边对"什么算同一个码"
// 的答案必须逐字节相同，否则用户看到的是"码明明对、配对失败"。Go 侧同一套实现是
// server/signaling/internal/registry/paircode.go 的 NormalizePairCode，两侧单测读同一份
// 取值向量（tests/fixtures/paircode_vectors.json）。
//
// 两条线必须分开看（用户 2026-12-09 定的口径，三端同一版）：
//   * **受理**：规范化后长度 **≥ 6**，字符**不限**（字母、数字、特殊字符都收）；忽略空格与
//     连字符、拉丁小写转大写。码是"与另一端存的值逐字符相等"，不是靠字符集算概率。
//     改前是「长度必须 6 或 8、只收 A-Z0-9」，而桌面设置页又只收 `^[0-9]{6}$` —— 三种要求
//     互相矛盾，用户设的码能不能用取决于从哪条路设的。
//   * **生成/展示**：长度 8，字符取自 kPairCodeAlphabet（31 个，去掉 0/O/1/I/L，
//     它们在等宽字体与手写里互认）。这一条只影响我们自己生成的码与文档示例。
//
// 为什么去掉上限与字符集：上限只会挡住用户自己起的码；字符集只会把「我打的就是它」
// 判成格式错误。安全性不靠字符集 —— 码与宿主存的值逐字符相等，猜码由 SRP + 在线限速挡。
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

// 生成/展示用的字符集：31 个，去掉 0/O/1/I/L。与共享向量文件的 generation_alphabet 相同。
inline constexpr std::string_view kPairCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
// 新码长度（**只约束生成/展示**；受理是「≥ 6 且不限字符」）。
inline constexpr std::size_t kPairCodeLength = 8;
// 受理的最小长度（旧 6 位码与用户自起的短码都落在这条线上）。
inline constexpr std::size_t kPairCodeMinLength = 6;

// 去掉所有空格与连字符、拉丁小写转大写，然后判长度（≥ 6）。字符不再受限。
//
// 空格与连字符仍然不计入：它们是**抄写容错**（屏幕上写 `ABCD-2345`，手抄成 `ABCD 2345`
// 也认），不是码的一部分。除此之外的字符一律原样保留，包括 `@`（连接串用**最后一个** `@`
// 分隔码与地址，所以码里带 `@` 也能被解析）。
//
// 合法时返回规范形式；不合法返回**空串**。空串不是"一个空的码"，而是"这个输入不能当码用"
// —— 调用方据此区分"没给码"与"给的不是码"。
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
  if (text.size() < kPairCodeMinLength) {
    return std::string();
  }
  return text;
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
