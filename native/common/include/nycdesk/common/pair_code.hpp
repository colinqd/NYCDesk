// 配对码的规范化与格式（四端契约里的 C++ 一半）。
//
// 为什么规范化必须是一个**共享**的判定而不是各调用点自己处理：码是 SRP 口令的原文，
// 宿主用 `--require-code ABCD-1234`、主控端用 `--code abcd 1234` 时，两边对"什么算同一个码"
// 的答案必须逐字节相同，否则用户看到的是"码明明对、配对失败"。
//
// 规则（Captain 2026-12-09 定稿，四端逐条一致：C++ / Go / Kotlin / Dart）：
//   1. **规范化只做两件事**：删掉所有 U+0020（空格）与 U+002D（连字符）；ASCII a-z 转大写。
//      其它字符一律原样保留 —— 不做 NFKC、不动全角、不删其它空白。
//   2. **长度**：规范化后 6–64 个 **Unicode 码点**（不是字节、不是 UTF-16 单元）。
//   3. **拒绝**：除 U+0020 外的任何空白、任何控制字符、以及 `@`（连接串的分隔符）。
//      拒绝时必须在文案里点名那一个字符（可打印给字符，不可打印给 U+XXXX）。
//   4. **生成/展示**：31 字符表、8 位、展示按 4 分组加 `-`（那个 `-` 是展示，会被规则 1 吃掉）。
//
// 取值向量放在 tests/fixtures/paircode_vectors.json，四个测试**直接读同一份文件**。
// 实现放头文件（inline）而不是 .cpp：native/common 的源文件清单是手写的两份（common 与
// win_media），多加一个 .cpp 就要同时改两份清单，否则只有一份构建会漏编（common_sync 门禁
// 的存在理由）。这一层只有字符串处理，没有状态。

#ifndef NYCDESK_COMMON_PAIR_CODE_HPP_
#define NYCDESK_COMMON_PAIR_CODE_HPP_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace nycdesk {

// 生成/展示用的字符集：31 个，去掉 0/O/1/I/L。与共享向量文件的 generation_alphabet 相同。
inline constexpr std::string_view kPairCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
// 生成/展示的长度。
inline constexpr std::size_t kPairCodeLength = 8;
// 受理的下限与上限（按 Unicode 码点数）。
inline constexpr std::size_t kPairCodeMinLength = 6;
inline constexpr std::size_t kPairCodeMaxLength = 64;

namespace pair_code_detail {

// UTF-8 解码一个码点（容错）：非法序列按单字节处理，绝不吞掉后面的内容 ——
// 吞字节会让"码里有个怪字符"变成"码短了一位"，而后者报的是长度错误，指向完全相反的方向。
inline std::uint32_t DecodeCodePoint(std::string_view text, std::size_t* index) {
  const unsigned char lead = static_cast<unsigned char>(text[*index]);
  std::size_t extra = 0;
  std::uint32_t value = 0;
  if (lead < 0x80) {
    ++*index;
    return lead;
  }
  if ((lead & 0xE0) == 0xC0) {
    extra = 1;
    value = lead & 0x1Fu;
  } else if ((lead & 0xF0) == 0xE0) {
    extra = 2;
    value = lead & 0x0Fu;
  } else if ((lead & 0xF8) == 0xF0) {
    extra = 3;
    value = lead & 0x07u;
  } else {
    ++*index;
    return lead;
  }
  if (*index + extra >= text.size()) {
    ++*index;
    return lead;  // 截断的多字节序列：按单字节处理
  }
  for (std::size_t offset = 1; offset <= extra; ++offset) {
    const unsigned char next = static_cast<unsigned char>(text[*index + offset]);
    if ((next & 0xC0) != 0x80) {
      ++*index;
      return lead;  // 续字节不合法：按单字节处理，从下一个字节继续
    }
    value = (value << 6) | (next & 0x3Fu);
  }
  *index += extra + 1;
  return value;
}

inline void AppendUtf8(std::uint32_t code_point, std::string* out) {
  if (code_point < 0x80) {
    out->push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

// Unicode White_Space，去掉 U+0020（它已经在规范化里被删掉了）。
inline bool IsOtherWhitespace(std::uint32_t code_point) {
  switch (code_point) {
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D:
    case 0x85:
    case 0xA0:
    case 0x1680:
    case 0x2028:
    case 0x2029:
    case 0x202F:
    case 0x205F:
    case 0x3000:
      return true;
    default:
      return code_point >= 0x2000 && code_point <= 0x200A;
  }
}

// C0 控制字符、DEL、C1 控制字符。
inline bool IsControl(std::uint32_t code_point) {
  return code_point < 0x20 || (code_point >= 0x7F && code_point <= 0x9F);
}

inline std::string DescribeCodePoint(std::uint32_t code_point) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "U+%04X", static_cast<unsigned>(code_point));
  return std::string(buffer);
}

}  // namespace pair_code_detail

// 一次判定的结果：合法时 [error] 为空、[normalized] 是规范形式；不合法时 [error] 是给用户看的那句。
struct PairCodeCheck {
  std::string normalized;
  std::string error;

  bool ok() const { return error.empty(); }
};

// 规范化 + 校验。长度与字符的判定顺序是固定的：先长度、再逐字符，
// 这样"太短"永远不会被报成"含非法字符"（用户改的方向完全相反）。
inline PairCodeCheck ParsePairCode(std::string_view raw) {
  using namespace pair_code_detail;
  std::string text;
  text.reserve(raw.size());
  std::size_t index = 0;
  while (index < raw.size()) {
    const std::uint32_t code_point = DecodeCodePoint(raw, &index);
    if (code_point == 0x20 || code_point == 0x2D) {
      continue;
    }
    AppendUtf8(code_point >= 'a' && code_point <= 'z' ? code_point - 0x20 : code_point, &text);
  }

  PairCodeCheck out;
  out.normalized = text;

  std::size_t code_points = 0;
  for (std::size_t cursor = 0; cursor < text.size();) {
    (void)DecodeCodePoint(text, &cursor);
    ++code_points;
  }
  if (code_points < kPairCodeMinLength) {
    out.error = "配对码至少 " + std::to_string(kPairCodeMinLength) + " 位（当前 " +
                std::to_string(code_points) + " 位）";
    return out;
  }
  if (code_points > kPairCodeMaxLength) {
    out.error = "配对码最多 " + std::to_string(kPairCodeMaxLength) + " 位（当前 " +
                std::to_string(code_points) + " 位）";
    return out;
  }
  for (std::size_t cursor = 0; cursor < text.size();) {
    const std::uint32_t code_point = DecodeCodePoint(text, &cursor);
    if (code_point == '@') {
      out.error = "配对码不能包含 @（连接串用它分隔码与地址）";
      return out;
    }
    if (IsOtherWhitespace(code_point)) {
      out.error = "配对码不能包含空白字符 " + DescribeCodePoint(code_point);
      return out;
    }
    if (IsControl(code_point)) {
      out.error = "配对码不能包含控制字符 " + DescribeCodePoint(code_point);
      return out;
    }
  }
  return out;
}

// 从 `--require-code-file` 的文件内容取码：一行（首尾 ASCII 空白去掉，容忍 UTF-8 BOM），
// 再走与命令行完全相同的 ParsePairCode。多行不猜哪一行有效 —— 选错一行就是另一个码，
// 而用户会看到一个能启动、能监听、却怎么输码都连不上的宿主。
// 限制在 4 KiB 以内：正常文件只有几十字节，读进来一整个大文件再报错属于给人递刀子。
inline PairCodeCheck ParsePairCodeFileContent(std::string_view content) {
  if (content.size() > 4096) {
    PairCodeCheck out;
    out.error = "配对码文件过大（最多 4 KiB）";
    return out;
  }
  std::size_t begin = 0;
  if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
      static_cast<unsigned char>(content[1]) == 0xBB &&
      static_cast<unsigned char>(content[2]) == 0xBF) {
    begin = 3;
  }
  const auto is_ascii_space = [](char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
  };
  while (begin < content.size() && is_ascii_space(content[begin])) {
    ++begin;
  }
  std::size_t end = content.size();
  while (end > begin && is_ascii_space(content[end - 1])) {
    --end;
  }
  const std::string_view line = content.substr(begin, end - begin);
  if (line.empty()) {
    PairCodeCheck out;
    out.error = "配对码文件为空";
    return out;
  }
  if (line.find('\n') != std::string_view::npos || line.find('\r') != std::string_view::npos) {
    PairCodeCheck out;
    out.error = "配对码文件必须只有一行";
    return out;
  }
  return ParsePairCode(line);
}

// 规范化后的码；不合法返回**空串**（空串不是"一个空的码"，而是"这个输入不能当码用"）。
inline std::string NormalizePairCode(std::string_view raw) {
  const PairCodeCheck check = ParsePairCode(raw);
  return check.ok() ? check.normalized : std::string();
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
