#include "nycdesk/media/config_trace.hpp"

namespace nycdesk {
namespace media {

bool ParamTraceMatches(const ParamTrace& trace) noexcept {
  if (trace.effective != trace.set_value) {
    return false;
  }
  // 实际输出是"量到的"，允许有抖动：只在它比生效值还低一半以上时算不一致
  // （那说明根本没按生效值在发，是另一回事）。
  if (trace.actual < 0) {
    return true;
  }
  return trace.actual * 2 >= trace.effective;
}

std::string FormatParamTrace(const ParamTrace& trace) {
  std::string out = "config param=";
  out += trace.name == nullptr ? "?" : trace.name;
  out += " set=";
  out += std::to_string(trace.set_value);
  out += " effective=";
  out += std::to_string(trace.effective);
  out += " actual=";
  if (trace.actual < 0) {
    out += "unmeasured";
  } else {
    out += std::to_string(trace.actual);
  }
  out += ParamTraceMatches(trace) ? " status=ok" : " status=mismatch";
  out += " reason=";
  if (trace.reason != nullptr && trace.reason[0] != '\0') {
    out += trace.reason;
  } else if (ParamTraceMatches(trace)) {
    out += "-";
  } else {
    // 不一致却没给原因，是最坏的一种日志：必须显式说出来，否则下一个看日志的人会以为
    // 这行"没有原因"等于"不是问题"。
    out += "unexplained";
  }
  return out;
}

}  // namespace media
}  // namespace nycdesk
