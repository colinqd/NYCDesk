// NYCD-243 自证单测：显示拓扑分类。
//
// 关键回归点（都是「写反了也编译得过」的那一类）：
//   * 只有间接输出（16/17）在活动路径里 → 必须报 indirect_only，这是要提示用户的现场；
//   * 有任何一个直连输出（内屏 0x80000000、HDMI、DP、无线投屏）→ 必须不报，
//     否则一台正常的笔记本也会被盖上警告条；
//   * 非活动路径不算数：拔掉的虚拟显示器不能顶替活动输出；
//   * 一个活动输出都没有 → 不报：那不是「只有虚拟显示器」，提示语在这里是错的；
//   * 16/17 之外的未知值一律按直连处理（宁可漏报，也不要把新显示技术误报成虚拟显示器）。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/common/display_topology.hpp"

namespace {

nycdesk::DisplayOutput Output(std::int32_t technology, bool active = true) {
  nycdesk::DisplayOutput output;
  output.technology = technology;
  output.active = active;
  return output;
}

nycdesk::DisplayTopology Summarize(std::initializer_list<nycdesk::DisplayOutput> outputs) {
  return nycdesk::SummarizeDisplayTopology(outputs.begin(), outputs.size());
}

}  // namespace

TEST(display_topology_only_indirect_wired_is_reported) {
  // 现场实测：QueryDisplayConfig 只有一条活动路径，outputTechnology=16，friendly=VDisplay00。
  const nycdesk::DisplayTopology summary = Summarize({Output(nycdesk::kOutputTechnologyIndirectWired)});
  CHECK(summary.indirect_only);
  CHECK_EQ(summary.active, 1);
  CHECK_EQ(summary.indirect, 1);
  CHECK_EQ(summary.direct, 0);
}

TEST(display_topology_only_indirect_virtual_is_reported) {
  CHECK(Summarize({Output(nycdesk::kOutputTechnologyIndirectVirtual)}).indirect_only);
}

TEST(display_topology_indirect_plus_internal_is_not_reported) {
  // 典型笔记本：内屏 + ToDesk 虚拟显示器都在。Flutter 在内屏上能正常呈现，不该提示。
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyInternal), Output(nycdesk::kOutputTechnologyIndirectWired)});
  CHECK(!summary.indirect_only);
  CHECK_EQ(summary.active, 2);
  CHECK_EQ(summary.direct, 1);
  CHECK_EQ(summary.indirect, 1);
}

TEST(display_topology_indirect_plus_hdmi_is_not_reported) {
  CHECK(!Summarize({Output(nycdesk::kOutputTechnologyIndirectVirtual), Output(5)}).indirect_only);
}

TEST(display_topology_only_direct_is_not_reported) {
  const nycdesk::DisplayTopology summary = Summarize({Output(5)});
  CHECK(!summary.indirect_only);
  CHECK_EQ(summary.direct, 1);
  CHECK_EQ(summary.indirect, 0);
}

TEST(display_topology_no_active_output_is_not_reported) {
  // 无头机/驱动没起来：报告「只有虚拟显示器」会把排查方向带错。
  CHECK(!nycdesk::SummarizeDisplayTopology(nullptr, 0).indirect_only);
  CHECK(!Summarize({Output(nycdesk::kOutputTechnologyIndirectWired, false)}).indirect_only);
}

TEST(display_topology_inactive_indirect_does_not_count) {
  // 拔掉的虚拟显示器还在配置里，但不在活动路径上：不能顶替活动输出。
  const nycdesk::DisplayTopology summary = Summarize({Output(nycdesk::kOutputTechnologyIndirectWired, false), Output(5)});
  CHECK(!summary.indirect_only);
  CHECK_EQ(summary.active, 1);
  CHECK_EQ(summary.indirect, 0);
}

TEST(display_topology_miracast_is_not_indirect) {
  // 无线投屏（15）是真实呈现目标，不是 IDD。把它算成间接会让投屏用户看到假警告。
  CHECK(!Summarize({Output(15)}).indirect_only);
  CHECK(!nycdesk::IsIndirectOutputTechnology(15));
}

TEST(display_topology_duplicate_indirect_paths_are_counted) {
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyIndirectWired), Output(nycdesk::kOutputTechnologyIndirectVirtual)});
  CHECK(summary.indirect_only);
  CHECK_EQ(summary.indirect, 2);
  CHECK_EQ(summary.active, 2);
}

TEST(display_topology_summary_line_is_stable) {
  // 宿主日志 `host_display …` 与桌面壳日志 `[display_topology] …` 共用这一段格式：
  // 现场与脚本都按 `indirect_only=1` 这串字 grep，键序与拼写不能随手改。
  const nycdesk::DisplayTopology indirect = Summarize({Output(nycdesk::kOutputTechnologyIndirectWired)});
  CHECK_EQ(nycdesk::FormatDisplayTopologySummary(indirect, "VDisplay00=indirect-wired(16)"),
           std::string("indirect_only=1 active=1 indirect=1 direct=0 outputs=VDisplay00=indirect-wired(16)"));

  const nycdesk::DisplayTopology direct = Summarize({Output(5)});
  CHECK_EQ(nycdesk::FormatDisplayTopologySummary(direct, ""),
           std::string("indirect_only=0 active=1 indirect=0 direct=1 outputs=none"));
}

TEST(display_topology_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::DisplayOutputTechnologyName(nycdesk::kOutputTechnologyIndirectWired)),
           std::string("indirect-wired"));
  CHECK_EQ(std::string(nycdesk::DisplayOutputTechnologyName(nycdesk::kOutputTechnologyIndirectVirtual)),
           std::string("indirect-virtual"));
  CHECK_EQ(std::string(nycdesk::DisplayOutputTechnologyName(nycdesk::kOutputTechnologyInternal)),
           std::string("internal"));
  CHECK_EQ(std::string(nycdesk::DisplayOutputTechnologyName(5)), std::string("hdmi"));
  CHECK_EQ(std::string(nycdesk::DisplayOutputTechnologyName(99)), std::string("other"));
}
