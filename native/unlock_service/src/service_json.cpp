// 服务状态 JSON（纯逻辑，无平台头：ctl 与单测共用同一份）。

#include "nycdesk/unlock/service_json.hpp"

#include <cstdio>

namespace nycdesk {
namespace unlock {

std::string JsonEscape(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const unsigned char byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (byte < 0x20) {
      // 控制字符换成空格：单行 JSON 里出现裸换行会让读取方按行切分时截断。
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string ServiceStatusJson(ServiceState state, bool available, const std::string& reason) {
  // service 与 running **同源**：running 由 state 派生，service 就是 state 的名字。
  // 这样「service=running 但 running=false」这种自相矛盾的输出在结构上不可能出现。
  const bool running = state == ServiceState::Running;
  std::string out = "{\"service\":\"";
  out += ServiceStateName(state);
  out += running ? "\",\"running\":true" : "\",\"running\":false";
  out += available ? ",\"available\":true" : ",\"available\":false";
  out += ",\"reason\":\"";
  out += JsonEscape(reason);
  out += "\"}\n";
  return out;
}

}  // namespace unlock
}  // namespace nycdesk
