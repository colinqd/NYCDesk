// 生效参数的「设置值 → 生效值 → 实际输出」三级诊断（Captain 2026-12-01 第 5 条）。
//
// 为什么要专门做这件事：用户报「200 kbps」时，日志里只有 `adaptive step=... target_kbps=200`
// 和 `video_live kbps=7`，没有人能回答"我设的是 8000，为什么发的是 200"。三级摆在一起，
// 不一致的地方才看得见：
//   设置值（用户/CLI 给的意图）→ 生效值（进程里真正在用的）→ 实际输出（链路上量到的）。
//
// 三级全等是常态；不等时必须带原因，否则运维只能猜。这里只负责**格式化与判定**，
// 原因由调用方给（只有它知道是自适应降的、还是被夹到地板、还是缩放后端不可用）。

#ifndef NYCDESK_MEDIA_CONFIG_TRACE_HPP_
#define NYCDESK_MEDIA_CONFIG_TRACE_HPP_

#include <cstdint>
#include <string>

namespace nycdesk {
namespace media {

/** 一个参数的三级取值。 */
struct ParamTrace {
  /** 参数名（snake_case，日志里按它 grep）。 */
  const char* name{""};
  /** 用户/CLI 要的值。 */
  std::int64_t set_value{0};
  /** 进程里真正生效的值。 */
  std::int64_t effective{0};
  /** 链路上量到的值；-1 = 还没测到（启动阶段）。 */
  std::int64_t actual{-1};
  /** 生效值与设置值不一致的原因；nullptr = 一致。 */
  const char* reason{nullptr};
};

/** 三级是否一致（实际输出没测到时只比前两级）。 */
bool ParamTraceMatches(const ParamTrace& trace) noexcept;

/**
 * 格式化成一行：`config param=<name> set=<..> effective=<..> actual=<..|unmeasured>
 * status=<ok|mismatch> reason=<..|->`。
 */
std::string FormatParamTrace(const ParamTrace& trace);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_CONFIG_TRACE_HPP_
