// 生效参数三级诊断（suite: config_trace）。
//
// 现场（2026-12-01）：用户看到「200 kbps」却没人能回答"我设的是 8000，为什么发 200"。
// 三级（设置/生效/实际）摆在一起、不一致必须带原因，是这个诊断存在的全部理由；
// 所以这里钉的是**不一致时那行长什么样**，而不只是它不崩。

#include <string>

#include "mini_test.hpp"
#include "nycdesk/media/config_trace.hpp"

namespace {

using nycdesk::media::FormatParamTrace;
using nycdesk::media::ParamTrace;
using nycdesk::media::ParamTraceMatches;

}  // namespace

TEST(config_trace_consistent_line) {
  const ParamTrace trace{"fps", 30, 30, 30, nullptr};
  CHECK(ParamTraceMatches(trace));
  const std::string line = FormatParamTrace(trace);
  CHECK(line == "config param=fps set=30 effective=30 actual=30 status=ok reason=-");
}

TEST(config_trace_mismatch_carries_reason) {
  const ParamTrace trace{"bitrate_kbps", 8000, 1200, 1180, "adaptive"};
  CHECK(!ParamTraceMatches(trace));
  const std::string line = FormatParamTrace(trace);
  CHECK(line ==
        "config param=bitrate_kbps set=8000 effective=1200 actual=1180 status=mismatch "
        "reason=adaptive");
}

TEST(config_trace_unmeasured_actual_is_spelled_out) {
  // 启动阶段还没量到输出：必须写 unmeasured，不许印 0 —— 0 的意思是"链路上一字节都没有"。
  const ParamTrace trace{"max_width", 1920, 1280, -1, "adaptive_resolution"};
  const std::string line = FormatParamTrace(trace);
  CHECK(line.find("actual=unmeasured") != std::string::npos);
  CHECK(line.find("status=mismatch") != std::string::npos);
}

TEST(config_trace_mismatch_without_reason_is_called_out) {
  // 不一致又没给原因是最坏的一种日志：必须显式写出来，否则下一个看日志的人会以为不是问题。
  const ParamTrace trace{"width", 1920, 0, -1, nullptr};
  const std::string line = FormatParamTrace(trace);
  CHECK(line.find("reason=unexplained") != std::string::npos);
}

TEST(config_trace_actual_jitter_does_not_flip_status) {
  // 实际输出是量出来的，允许抖动：只掉了一半以上才算没按生效值在发。
  CHECK(ParamTraceMatches(ParamTrace{"bitrate_kbps", 1200, 1200, 900, nullptr}));
  CHECK(!ParamTraceMatches(ParamTrace{"bitrate_kbps", 1200, 1200, 300, nullptr}));
}
