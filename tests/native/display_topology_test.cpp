// NYCD-243 / NYCD-255 自证单测：显示拓扑三态（no_outputs / indirect_only / ok）与提示文案。
//
// 关键回归点（都是「写反了也编译得过」的那一类）：
//   * 只有间接输出（16/17）在活动路径里 → indirect_only，这是「窗口空白」的现场；
//   * 一个活动输出都没有 → no_outputs，这是「远程画面全黑」的现场。两者文案必须不同：
//     套错文案会把用户引到错误的排查方向（「换成直连输出」对一台没有输出的机器毫无意义）；
//   * 有任何一个直连输出（内屏 0x80000000、HDMI、DP、无线投屏）→ ok，不许弹提示条；
//   * 非活动路径不算数：拔掉的虚拟显示器不能顶替活动输出；
//   * 16/17 之外的未知值一律按直连处理（宁可漏报，也不要把新显示技术误报成虚拟显示器）。
//
// 断言判事实不判措辞：文案要能被改得更清楚而不用改测试，但它必须**包含**那条事实
// （「没有任何显示输出」/「只有虚拟/间接显示器」）与数字，且不许串台。
// 只有「日志行的键序」按契约钉死——现场与文档都按那一串字符 grep（含 state= 前缀）。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/common/display_topology.hpp"
#include "nycdesk/common/display_topology_banner.hpp"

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

std::wstring Banner(const nycdesk::DisplayTopology& topology) {
  return nycdesk::DisplayTopologyBannerText(topology);
}

bool Contains(const std::wstring& text, const wchar_t* needle) {
  return text.find(needle) != std::wstring::npos;
}

}  // namespace

TEST(display_topology_only_indirect_wired_is_reported) {
  // 现场实测：QueryDisplayConfig 只有一条活动路径，outputTechnology=16，friendly=VDisplay00。
  const nycdesk::DisplayTopology summary = Summarize({Output(nycdesk::kOutputTechnologyIndirectWired)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kIndirectOnly);
  CHECK(summary.indirect_only());
  CHECK_EQ(summary.active, 1);
  CHECK_EQ(summary.indirect, 1);
  CHECK_EQ(summary.direct, 0);
}

TEST(display_topology_only_indirect_virtual_is_reported) {
  const nycdesk::DisplayTopology summary = Summarize({Output(nycdesk::kOutputTechnologyIndirectVirtual)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kIndirectOnly);
}

TEST(display_topology_indirect_plus_internal_is_ok) {
  // 典型笔记本：内屏 + ToDesk 虚拟显示器都在。Flutter 在内屏上能正常呈现，不该提示。
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyInternal), Output(nycdesk::kOutputTechnologyIndirectWired)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kOk);
  CHECK(!summary.indirect_only());
  CHECK_EQ(summary.active, 2);
  CHECK_EQ(summary.direct, 1);
  CHECK_EQ(summary.indirect, 1);
}

TEST(display_topology_indirect_plus_hdmi_is_ok) {
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyIndirectVirtual), Output(5)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kOk);
}

TEST(display_topology_only_direct_is_ok) {
  const nycdesk::DisplayTopology summary = Summarize({Output(5)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kOk);
  CHECK_EQ(summary.direct, 1);
  CHECK_EQ(summary.indirect, 0);
}

TEST(display_topology_no_active_output_is_named_no_outputs) {
  // 无头机/合盖/驱动没起来：这是**另一种**现场（远程画面全黑），不是「只有虚拟显示器」。
  const nycdesk::DisplayTopology none = nycdesk::SummarizeDisplayTopology(nullptr, 0);
  CHECK(none.state == nycdesk::DisplayTopologyState::kNoOutputs);
  CHECK(!none.indirect_only());
  CHECK_EQ(none.active, 0);

  const nycdesk::DisplayTopology inactive =
      Summarize({Output(nycdesk::kOutputTechnologyIndirectWired, false)});
  CHECK(inactive.state == nycdesk::DisplayTopologyState::kNoOutputs);
}

TEST(display_topology_inactive_indirect_does_not_count) {
  // 拔掉的虚拟显示器还在配置里，但不在活动路径上：不能顶替活动输出。
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyIndirectWired, false), Output(5)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kOk);
  CHECK_EQ(summary.active, 1);
  CHECK_EQ(summary.indirect, 0);
}

TEST(display_topology_miracast_is_not_indirect) {
  // 无线投屏（15）是真实呈现目标，不是 IDD。把它算成间接会让投屏用户看到假警告。
  CHECK(Summarize({Output(15)}).state == nycdesk::DisplayTopologyState::kOk);
  CHECK(!nycdesk::IsIndirectOutputTechnology(15));
}

TEST(display_topology_duplicate_indirect_paths_are_counted) {
  const nycdesk::DisplayTopology summary =
      Summarize({Output(nycdesk::kOutputTechnologyIndirectWired), Output(nycdesk::kOutputTechnologyIndirectVirtual)});
  CHECK(summary.state == nycdesk::DisplayTopologyState::kIndirectOnly);
  CHECK_EQ(summary.indirect, 2);
  CHECK_EQ(summary.active, 2);
}

TEST(display_topology_summary_line_names_the_state) {
  // 宿主日志 `host_display …` 与桌面壳日志 `[display_topology] …` 共用这一段格式：
  // 现场与脚本按 `state=` 这串字 grep，键序与拼写不能随手改。
  const std::string indirect =
      nycdesk::FormatDisplayTopologySummary(Summarize({Output(nycdesk::kOutputTechnologyIndirectWired)}),
                                           "VDisplay00=indirect-wired(16)");
  CHECK(indirect == "state=indirect_only active=1 indirect=1 direct=0 outputs=VDisplay00=indirect-wired(16)");
  CHECK(nycdesk::FormatDisplayTopologySummary(Summarize({Output(5)}), "") ==
        "state=ok active=1 indirect=0 direct=1 outputs=none");
  // 本机 2026-12-13 的现场：QueryDisplayConfig 一条路径都没有。
  CHECK(nycdesk::FormatDisplayTopologySummary(nycdesk::SummarizeDisplayTopology(nullptr, 0), "none") ==
        "state=no_outputs active=0 indirect=0 direct=0 outputs=none");
}

TEST(display_topology_state_names_are_stable) {
  CHECK(std::string(nycdesk::DisplayTopologyStateName(nycdesk::DisplayTopologyState::kNoOutputs)) == "no_outputs");
  CHECK(std::string(nycdesk::DisplayTopologyStateName(nycdesk::DisplayTopologyState::kIndirectOnly)) ==
        "indirect_only");
  CHECK(std::string(nycdesk::DisplayTopologyStateName(nycdesk::DisplayTopologyState::kOk)) == "ok");
}

TEST(display_topology_banner_no_outputs_says_the_screen_is_black) {
  const std::wstring text = Banner(nycdesk::SummarizeDisplayTopology(nullptr, 0));
  // 事实一：没有任何显示输出。事实二：远程画面会是全黑（WGC/DXGI 无输出，GDI 兜底也是黑）。
  CHECK(Contains(text, L"没有任何显示输出"));
  CHECK(Contains(text, L"全黑"));
  // 断言数字，避免「间接/直连」两个计数被写反。
  CHECK(Contains(text, L"间接 0 路"));
  CHECK(Contains(text, L"直连 0 路"));
  // 不许串台到「只有虚拟显示器」那条文案：它会把排查引向「换成直连输出」。
  CHECK(!Contains(text, L"只有虚拟"));
}

TEST(display_topology_banner_indirect_only_keeps_its_wording) {
  const std::wstring text = Banner(Summarize({Output(nycdesk::kOutputTechnologyIndirectWired)}));
  CHECK(Contains(text, L"只有虚拟/间接显示器"));
  CHECK(Contains(text, L"空白"));
  CHECK(Contains(text, L"间接 1 路"));
  CHECK(Contains(text, L"直连 0 路"));
  // 不许串台到「没有任何显示输出」那条：这台机器其实有输出，只是没有直连输出。
  CHECK(!Contains(text, L"没有任何显示输出"));
}

TEST(display_topology_banner_is_empty_when_ok) {
  // 有直连输出：不弹提示条。空串即契约（桌面壳按空串决定不建窗口）。
  CHECK(Banner(Summarize({Output(5)})).empty());
  CHECK(Banner(Summarize({Output(nycdesk::kOutputTechnologyInternal), Output(16)})).empty());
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
