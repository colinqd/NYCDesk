// 捕获计划的两条纯规则单测：选适配器、单帧等待预算。
//
// 为什么要单测这两条：它们出错时**不会**产生任何错误码。选错适配器只是每帧多一次跨适配器
// 共享拷贝（远处看到的是「卡」，日志里一切正常）；预算算错只是在静态桌面上多卡几十毫秒
// （输入事件跟着一起被推迟）。两条都只能在真机上看 fps，而真机观测进不了 CI。
#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/capture_plan.hpp"

namespace {

using nycdesk::media::AdapterPick;
using nycdesk::media::AdapterRecord;
using nycdesk::media::FrameAcquireBudgetUs;
using nycdesk::media::MatchOutputAdapter;
using nycdesk::media::OutputRect;
using nycdesk::media::PickCaptureAdapter;

// 本机的真实形状（2026-11-27 实测）：唯一输出 1920×1080 在适配器 0 上，
// 另一块 APU 适配器有输出但矩形不同。夹具按「已枚举到的原始数据」给，不按期望结果反推。
constexpr OutputRect kSingleOutput[] = {
    {0, 0, 0, 0, 1920, 1080},
};

// 克隆显示：两块适配器各报一次同一矩形（顺序即枚举序）。
constexpr OutputRect kCloned[] = {
    {0, 0, 0, 0, 1920, 1080},
    {1, 0, 0, 0, 1920, 1080},
};

// 双屏左右排列：副屏在主屏左侧，因此矩形是负数。
constexpr OutputRect kDual[] = {
    {0, 0, -1280, 0, 0, 1024},
    {0, 1, 0, 0, 1920, 1080},
};

}  // namespace

TEST(capture_plan_match_exact_rect_picks_its_adapter) {
  unsigned output_index = 99;
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 0, 0, 1920, 1080, &output_index), 0);
  CHECK_EQ(output_index, 0u);
}

// 副屏在主屏左侧时矩形是负数：坐标一旦被当成无符号或不带符号比较，这条会红。
TEST(capture_plan_match_negative_origin_rect) {
  unsigned output_index = 99;
  CHECK_EQ(MatchOutputAdapter(kDual, 2, -1280, 0, 0, 1024, &output_index), 0);
  CHECK_EQ(output_index, 0u);
  CHECK_EQ(MatchOutputAdapter(kDual, 2, 0, 0, 1920, 1080, &output_index), 0);
  CHECK_EQ(output_index, 1u);
}

// 只认完全一致：包含/被包含/差一个像素都必须落空 —— 按重叠猜适配器得到的是
// 「画面能出但每帧跨适配器」，这种故障不会以错误码形式浮出来。
TEST(capture_plan_match_rejects_partial_overlap) {
  unsigned output_index = 99;
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 0, 0, 1921, 1080, &output_index), -1);
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 1, 0, 1920, 1080, &output_index), -1);
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 0, 0, 960, 540, &output_index), -1);
  CHECK_EQ(output_index, 99u);
}

TEST(capture_plan_match_first_wins_on_cloned_display) {
  unsigned output_index = 99;
  CHECK_EQ(MatchOutputAdapter(kCloned, 2, 0, 0, 1920, 1080, &output_index), 0);
  CHECK_EQ(output_index, 0u);
}

TEST(capture_plan_match_nothing_found) {
  unsigned output_index = 7;
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 0, 0, 1280, 720, &output_index), -1);
  CHECK_EQ(output_index, 7u);
  CHECK_EQ(MatchOutputAdapter(nullptr, 3, 0, 0, 1920, 1080, &output_index), -1);
  // 允许不关心 output_index 的调用方传 nullptr
  CHECK_EQ(MatchOutputAdapter(kSingleOutput, 1, 0, 0, 1920, 1080, nullptr), 0);
}

// 预算：一个上层帧间隔，夹在 [15ms, 100ms]。
// 这条规则的价值不在数本身，而在「它同时是输入延迟的上界」：等待发生在会话主循环里。
TEST(capture_plan_budget_is_one_pacing_interval) {
  CHECK_EQ(FrameAcquireBudgetUs(30), 33333u);
  CHECK_EQ(FrameAcquireBudgetUs(20), 50000u);
  CHECK_EQ(FrameAcquireBudgetUs(15), 66666u);
  CHECK_EQ(FrameAcquireBudgetUs(0), 33333u);  // 0 = 默认 30fps
}

TEST(capture_plan_budget_clamps_both_ends) {
  // 高刷屏：144Hz 的间隔只有 6.9ms，比一次 Sleep 的粒度还小，夹到 15ms。
  CHECK_EQ(FrameAcquireBudgetUs(144), 15000u);
  CHECK_EQ(FrameAcquireBudgetUs(240), 15000u);
  // 低帧率：1fps 会推出 1 秒 —— 那是把主循环（连输入注入）卡死一秒，夹到 100ms。
  CHECK_EQ(FrameAcquireBudgetUs(1), 100000u);
  CHECK_EQ(FrameAcquireBudgetUs(5), 100000u);
}

// ---------------------------------------------------------------------------
// 「设备必须建在被采集输出所属的适配器上」（NYCD-148）
// ---------------------------------------------------------------------------
//
// 夹具取自**生产侧**：2026-12-05 在这台笔记本上用 DXGI 枚举读出来的原始事实
// （本机双显卡，`Win32_VideoController` 报内屏分辨率挂在核显上）：
//
//   adapter[0] "NVIDIA GeForce RTX 4050 Laptop GPU" luid=0x00011165
//     output[0] "\.\DISPLAY1" rect=(0,0)-(1920,1080) attached=1 parent_luid=0x00011165
//   adapter[1] "AMD Radeon(TM) 780M"                luid=0x0000F7E5   （不报输出）
//
// 所以 kFieldAdapters / kFieldOutputs 逐字对应这台机器：内屏**是**独显的 output，
// 父适配器 LUID 也是独显。这条事实推翻「设备建在适配器 0 就是跨适配器」的猜测，
// 由 capture_plan_pick_follows_measured_machine 钉住。
constexpr AdapterRecord kFieldAdapters[] = {
    {0, 0x0000000000011165ull},
    {1, 0x000000000000F7E5ull},
};
constexpr OutputRect kFieldOutputs[] = {
    {0, 0, 0, 0, 1920, 1080, 0x0000000000011165ull},
};

TEST(capture_plan_pick_follows_measured_machine) {
  const AdapterPick pick =
      PickCaptureAdapter(kFieldOutputs, 1, kFieldAdapters, 2, 0, 0, 1920, 1080);
  CHECK_EQ(pick.adapter_index, 0);
  CHECK_EQ(pick.output_index, 0u);
  CHECK_EQ(pick.reported_adapter_index, 0);
  CHECK(pick.owner_verified);
  CHECK_EQ(pick.matches, 1u);
}

// 缺陷形态：输出被**报在**适配器 A 的输出表里，但它的父适配器是 B。
// 按枚举序建设备 = 每帧跨适配器（帧出得来、永远不变、没有错误码）；按身份建 = 建在 B 上。
// 改前这条会红在 `adapter_index == 0`（只有矩形匹配，没有身份校验）。
TEST(capture_plan_pick_follows_output_owner_over_enumeration_order) {
  constexpr OutputRect kReportedOnWrongAdapter[] = {
      {0, 0, 0, 0, 1920, 1080, 0x000000000000F7E5ull},  // 报在 0 上，父适配器是 1
  };
  const AdapterPick pick =
      PickCaptureAdapter(kReportedOnWrongAdapter, 1, kFieldAdapters, 2, 0, 0, 1920, 1080);
  CHECK_EQ(pick.adapter_index, 1);
  CHECK_EQ(pick.reported_adapter_index, 0);
  CHECK(pick.owner_verified);
}

// 克隆投屏：同一矩形在两块适配器上各报一次。结果必须可复现（取第一条身份可验证的），
// 同时把「这块屏被报了几次」如实说出去 —— 两个候选都是合法父适配器，DXGI 不回答
// 「谁在合成桌面」，所以这里能承诺的只有「说得清」，不是「猜得对」。
TEST(capture_plan_pick_reports_clone_ambiguity) {
  constexpr OutputRect kPercentClone[] = {
      {0, 0, 0, 0, 1920, 1080, 0x0000000000011165ull},
      {1, 0, 0, 0, 1920, 1080, 0x000000000000F7E5ull},
  };
  const AdapterPick pick = PickCaptureAdapter(kPercentClone, 2, kFieldAdapters, 2, 0, 0, 1920, 1080);
  CHECK_EQ(pick.adapter_index, 0);
  CHECK_EQ(pick.matches, 2u);
  CHECK(pick.owner_verified);
}

// 老驱动/查询失败：拿不到父适配器 LUID 就退回枚举序，但**不许**把 owner_verified 报成 true
// ——「没验证」与「验证通过」在日志里必须分得开。
TEST(capture_plan_pick_without_owner_luid_is_not_verified) {
  constexpr OutputRect kNoParent[] = {
      {0, 0, 0, 0, 1920, 1080, 0},
  };
  const AdapterPick pick = PickCaptureAdapter(kNoParent, 1, kFieldAdapters, 2, 0, 0, 1920, 1080);
  CHECK_EQ(pick.adapter_index, 0);
  CHECK(!pick.owner_verified);
  CHECK_EQ(pick.matches, 1u);
  // 表里有 LUID 但输出自报的那块已经不在（热插拔/驱动重启）同样退回枚举序。
  constexpr OutputRect kStaleParent[] = {
      {1, 0, 0, 0, 1920, 1080, 0x000000000000ABCDull},
  };
  const AdapterPick stale = PickCaptureAdapter(kStaleParent, 1, kFieldAdapters, 2, 0, 0, 1920, 1080);
  CHECK_EQ(stale.adapter_index, 1);
  CHECK(!stale.owner_verified);
}

// 传空适配器表 = 只要枚举序（老入口的语义），且空输出表/零个数一律落空。
TEST(capture_plan_pick_without_adapters_keeps_enumeration_order) {
  constexpr OutputRect kReportedOnWrongAdapter[] = {
      {0, 0, 0, 0, 1920, 1080, 0x000000000000F7E5ull},
  };
  const AdapterPick pick =
      PickCaptureAdapter(kReportedOnWrongAdapter, 1, nullptr, 0, 0, 0, 1920, 1080);
  CHECK_EQ(pick.adapter_index, 0);
  CHECK(!pick.owner_verified);
  CHECK_EQ(PickCaptureAdapter(kFieldOutputs, 1, kFieldAdapters, 2, 0, 0, 1280, 720).adapter_index, -1);
  CHECK_EQ(PickCaptureAdapter(nullptr, 0, kFieldAdapters, 2, 0, 0, 1920, 1080).adapter_index, -1);
}
