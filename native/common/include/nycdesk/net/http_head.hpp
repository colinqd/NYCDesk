// 明文 HTTP 报文的**头部拆分**：端口映射（UPnP-IGD 的 SOAP 客户端）与它的假服务器
// （测试里的 IGD）共用这一份。
//
// 为什么放在 common 而不是各写一遍：这两边拆的是同一种报文，只是方向相反。
// 各写一份的结果是「客户端认 CRLF、假服务器只认 LF」这类只在联调时才炸的差异，
// 而 dup 门禁量到的也正是这种"同一段解析抄两遍"。
//
// 只做拆分与前几个字段的取值，不建表、不做 IO：没有用到的地方就不实现。

#ifndef NYCDESK_NET_HTTP_HEAD_HPP_
#define NYCDESK_NET_HTTP_HEAD_HPP_

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>

namespace nycdesk {
namespace net {

struct HttpMessageParts {
  std::string head;  // 首行 + 头部（不含结尾空行）
  std::string body;  // 空行之后的全部字节
};

// 以第一个 `\r\n\r\n` 切分。找不到空行时 head 为全部内容、body 为空并返回 false。
inline bool SplitHttpMessage(std::string_view raw, HttpMessageParts* parts) {
  if (parts == nullptr) {
    return false;
  }
  const std::size_t header_end = raw.find("\r\n\r\n");
  if (header_end == std::string_view::npos) {
    parts->head.assign(raw.data(), raw.size());
    parts->body.clear();
    return false;
  }
  parts->head.assign(raw.data(), header_end);
  parts->body.assign(raw.data() + header_end + 4, raw.size() - header_end - 4);
  return true;
}

// 状态行里的状态码（`HTTP/1.1 200 OK` → 200）；不是状态行返回 0。
inline int HttpStatusCode(std::string_view head) {
  if (head.rfind("HTTP/", 0) != 0) {
    return 0;
  }
  const std::size_t space = head.find(' ');
  if (space == std::string_view::npos) {
    return 0;
  }
  return std::atoi(std::string(head.substr(space + 1)).c_str());
}

// 请求行里的目标路径（`POST /ctl/IPConn HTTP/1.1` → `/ctl/IPConn`）。
inline std::string HttpStartLineTarget(std::string_view head) {
  const std::size_t first = head.find(' ');
  if (first == std::string_view::npos) {
    return std::string();
  }
  const std::size_t second = head.find(' ', first + 1);
  if (second == std::string_view::npos) {
    return std::string();
  }
  return std::string(head.substr(first + 1, second - first - 1));
}

// 取一个头部字段值（头名大小写不敏感）；不存在返回空串。
inline std::string HttpHeaderValue(std::string_view head, std::string_view name) {
  std::string lowered_name(name);
  for (char& c : lowered_name) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  std::size_t at = 0;
  while (at < head.size()) {
    const std::size_t line_end = head.find("\r\n", at);
    // 长度显式算出来：把 npos 当 count 传给 substr 会让 GCC 11 报一条 stringop-overread
    // （-Werror 下直接编译失败），而这里的读取本来就有界。
    const std::size_t line_length =
        (line_end == std::string_view::npos ? head.size() : line_end) - at;
    const std::string_view line = head.substr(at, line_length);
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      std::string lowered(line.substr(0, colon));
      for (char& c : lowered) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      if (lowered == lowered_name) {
        std::size_t value_at = colon + 1;
        while (value_at < line.size() && (line[value_at] == ' ' || line[value_at] == '\t')) {
          ++value_at;
        }
        std::string_view value = line.substr(value_at);
        while (!value.empty() && (value.back() == '\r' || value.back() == ' ' ||
                                  value.back() == '\t')) {
          value.remove_suffix(1);
        }
        return std::string(value);
      }
    }
    if (line_end == std::string_view::npos) {
      break;
    }
    at = line_end + 2;
  }
  return std::string();
}

}  // namespace net
}  // namespace nycdesk

#endif  // NYCDESK_NET_HTTP_HEAD_HPP_
