// Stage B 修复轮（F5/F6/F7/F8）独立复验 —— QA 自写，不复用 tests/native/mini_test.hpp。
//
// 刻意与仓库既有框架不同形：失败收集用 lambda + vector，而不是全局计数器；
// 断言宏只做「记录 + 继续」，最后统一汇总，这样一次运行能看到全部失败点。
//
// 编译（由同目录 run.sh 驱动）：
//   g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -I native/common/include
//       tests/qa/software-qa-engineer/stage_b_fix_qa.cpp native/common/src/*.cpp

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/common/capture_ladder.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/display_map.hpp"

namespace {

struct Failure {
  std::string where;
  std::string detail;
};

class Recorder {
 public:
  void Add(const char* file, int line, std::string detail) {
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s:%d", file, line);
    failures.push_back(Failure{buf, std::move(detail)});
  }
  std::vector<Failure> failures;
  int checks = 0;
};

Recorder g_rec;

#define QA_CHECK(cond)                                                       \
  do {                                                                       \
    ++g_rec.checks;                                                          \
    if (!(cond)) g_rec.Add(__FILE__, __LINE__, "断言失败: " #cond);           \
  } while (0)

#define QA_EQ(actual, expected)                                              \
  do {                                                                       \
    ++g_rec.checks;                                                          \
    const auto qa_a = (actual);                                              \
    const auto qa_b = (expected);                                            \
    if (!(qa_a == qa_b)) {                                                   \
      char qa_buf[256];                                                      \
      std::snprintf(qa_buf, sizeof(qa_buf), "期望 %lld，实际 %lld",          \
                    static_cast<long long>(qa_b),                            \
                    static_cast<long long>(qa_a));                           \
      g_rec.Add(__FILE__, __LINE__, qa_buf);                                 \
    }                                                                        \
  } while (0)

#define QA_TRUE(cond) QA_CHECK(cond)

using nycdesk::BlackFrameConfig;
using nycdesk::BlackFrameDetector;
using nycdesk::CaptureLevel;
using nycdesk::CaptureLadder;
using nycdesk::CaptureVerdict;
using nycdesk::DisplayInfo;
using nycdesk::DisplayMap;
using nycdesk::FakeClock;
using nycdesk::FrameVerdict;
using nycdesk::LadderAction;
using nycdesk::LadderEvent;
using nycdesk::LadderPolicy;
using nycdesk::PixelFmt;
using nycdesk::Status;

// ---------------------------------------------------------------------------
// F5：切源失败必须有退避（每帧重试会打爆 GPU 驱动初始化）
// ---------------------------------------------------------------------------

void CheckSwitchBackoff() {
  // 期望算式：首个降级点在黑帧数达到 black_frames_to_fallback=8 时触发（t=8*33.3ms≈266ms）；
  // 之后每次「尝试」至少间隔 min_ms_between_init_attempts=500ms。
  //   16 帧（t≈533ms）：只允许 1 次尝试（第二次最早 766ms）
  //   40 帧（t≈1332ms）：允许 3 次（266/766/1266ms）
  constexpr std::uint64_t kFrameUs = 33'333;
  struct Case {
    int frames;
    int max_attempts;
    const char* why;
  } cases[] = {
      {16, 1, "16 帧内失败重试超过 1 次 = 没有退避"},
      {40, 3, "40 帧内失败重试超过 3 次 = 冷却窗口没生效"},
  };

  for (const auto& c : cases) {
    FakeClock clock;
    int attempts = 0;
    std::vector<LadderEvent> events;
    LadderPolicy policy;  // 默认 8 帧 / 1500ms 切换防抖 / 500ms 重试冷却
    CaptureLadder ladder(
        policy,
        [&attempts](CaptureLevel) {
          ++attempts;
          return Status::IoError;  // 恒失败：目标级别起不来
        },
        [&events](const LadderEvent& e) { events.push_back(e); }, clock);

    for (int i = 0; i < c.frames; ++i) {
      clock.AdvanceUs(kFrameUs);
      (void)ladder.Report(CaptureVerdict::Black);
    }
    if (attempts > c.max_attempts) {
      char buf[256];
      std::snprintf(buf, sizeof(buf), "%s：%d 帧内尝试了 %d 次（上限 %d）", c.why, c.frames, attempts,
                    c.max_attempts);
      g_rec.Add(__FILE__, __LINE__, buf);
    }
    std::printf("[F5] %d 帧 → switch_fn 实际调用 %d 次（上限 %d）\n", c.frames, attempts,
                c.max_attempts);
    QA_CHECK(attempts >= 1);  // 反向：不能因为加了冷却就永远不尝试
    QA_CHECK(ladder.current() == CaptureLevel::WgcDisplay);  // 失败不该改级别
  }
}

// ---------------------------------------------------------------------------
// F6：黑帧判定 —— 全黑是黑，白色不是黑，非法 buffer 是 NoData，条纹不能漏采
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> MakeBGRA(std::uint16_t w, std::uint16_t h, std::uint8_t b, std::uint8_t g,
                                   std::uint8_t r) {
  std::vector<std::uint8_t> buf(static_cast<std::size_t>(w) * h * 4);
  for (std::size_t i = 0; i < buf.size(); i += 4) {
    buf[i] = b;
    buf[i + 1] = g;
    buf[i + 2] = r;
    buf[i + 3] = 255;
  }
  return buf;
}

void CheckBlackFrame() {
  constexpr std::uint16_t kW = 64;
  constexpr std::uint16_t kH = 64;
  BlackFrameDetector det;

  // 1) 纯黑 BGRA8（锁屏/全屏独占的合法画面）→ 必须 UniformBlack
  auto black = MakeBGRA(kW, kH, 0, 0, 0);
  QA_EQ(static_cast<int>(det.Inspect({black.data(), black.size()}, kW, kH, kW * 4, PixelFmt::BGRA8)),
        static_cast<int>(FrameVerdict::UniformBlack));

  // 2) 纯白 → Content（阈值只杀黑，不能把亮而平的画面当黑）
  auto white = MakeBGRA(kW, kH, 255, 255, 255);
  QA_EQ(static_cast<int>(det.Inspect({white.data(), white.size()}, kW, kH, kW * 4, PixelFmt::BGRA8)),
        static_cast<int>(FrameVerdict::Content));

  // 3) 缓冲只有 1 字节 → NoData（buffer 不合法，不是"画面黑"）
  std::uint8_t tiny = 0;
  QA_EQ(static_cast<int>(det.Inspect({&tiny, 1}, kW, kH, kW * 4, PixelFmt::BGRA8)),
        static_cast<int>(FrameVerdict::NoData));

  // 4) 采样共振：我自选的周期（7px）与亮度（20%），不是抄工程师用例里的参数
  auto stripe = MakeBGRA(kW, kH, 0, 0, 0);
  for (std::uint16_t y = 0; y < kH; ++y) {
    for (std::uint16_t x = 0; x < kW; ++x) {
      if (x % 7 == 0) {  // 每 7 列一条亮线
        auto* px = stripe.data() + (static_cast<std::size_t>(y) * kW + x) * 4;
        px[0] = px[1] = px[2] = 51;  // 约 20% 亮度
        px[3] = 255;
      }
    }
  }
  QA_EQ(static_cast<int>(det.Inspect({stripe.data(), stripe.size()}, kW, kH, kW * 4, PixelFmt::BGRA8)),
        static_cast<int>(FrameVerdict::Content));

  // 5) NV12：只读 Y 平面。Y 全 16 → 黑；Y 全 200 → 亮
  std::vector<std::uint8_t> nv12_black(static_cast<std::size_t>(kW) * kH * 3 / 2, 16);
  QA_EQ(static_cast<int>(det.Inspect({nv12_black.data(), nv12_black.size()}, kW, kH, kW, PixelFmt::NV12)),
        static_cast<int>(FrameVerdict::UniformBlack));

  std::vector<std::uint8_t> nv12_bright(static_cast<std::size_t>(kW) * kH * 3 / 2, 200);
  // 把 UV 平面涂成"极端值但 Y 亮"的垃圾数据，验证实现真的没读 UV
  std::memset(nv12_bright.data() + static_cast<std::size_t>(kW) * kH, 0x00,
              nv12_bright.size() - static_cast<std::size_t>(kW) * kH);
  QA_EQ(static_cast<int>(det.Inspect({nv12_bright.data(), nv12_bright.size()}, kW, kH, kW, PixelFmt::NV12)),
        static_cast<int>(FrameVerdict::Content));

  // 6) 短 1 字节：height 行装不下 → NoData（边界）
  std::vector<std::uint8_t> almost(kW * kH * 4 - 1, 0);
  QA_EQ(static_cast<int>(det.Inspect({almost.data(), almost.size()}, kW, kH, kW * 4, PixelFmt::BGRA8)),
        static_cast<int>(FrameVerdict::NoData));
}

// ---------------------------------------------------------------------------
// F7：相对位移误差扩散 —— +1/-1 必须净为 0
// ---------------------------------------------------------------------------

void CheckRelativeDrift() {
  struct Case {
    float scale;
    const char* name;
  } scales[] = {{1.0f, "100%"}, {1.25f, "125%"}, {1.5f, "150%"}, {2.0f, "200%"}};

  for (const auto& sc : scales) {
    DisplayMap map;
    std::vector<DisplayInfo> displays(1);
    displays[0].id = 1;
    displays[0].width = 3840;
    displays[0].height = 2160;
    displays[0].scale = sc.scale;
    displays[0].primary = true;
    QA_CHECK(map.SetDisplays(std::move(displays)) == Status::Ok);

    // +1 / -1 各 1000 次 → 净位移必须为 0
    long long net = 0;
    for (int i = 0; i < 1000; ++i) {
      net += map.ScaleRelative(1, 0, 1.0f).dx;
      net += map.ScaleRelative(-1, 0, 1.0f).dx;
    }
    if (net != 0) {
      char buf[160];
      std::snprintf(buf, sizeof(buf), "%s 下 +1/-1×1000 净位移 = %lld（期望 0）", sc.name, net);
      g_rec.Add(__FILE__, __LINE__, buf);
    }

    // +3 / -3 同理
    net = 0;
    DisplayMap map3;
    std::vector<DisplayInfo> d3(1);
    d3[0].id = 1;
    d3[0].width = 3840;
    d3[0].height = 2160;
    d3[0].scale = sc.scale;
    d3[0].primary = true;
    QA_CHECK(map3.SetDisplays(std::move(d3)) == Status::Ok);
    for (int i = 0; i < 1000; ++i) {
      net += map3.ScaleRelative(3, 0, 1.0f).dx;
      net += map3.ScaleRelative(-3, 0, 1.0f).dx;
    }
    if (net != 0) {
      char buf[160];
      std::snprintf(buf, sizeof(buf), "%s 下 +3/-3×1000 净位移 = %lld（期望 0）", sc.name, net);
      g_rec.Add(__FILE__, __LINE__, buf);
    }

    // 连续同向 100 次：累计位移 == round(100 * scale)（误差 ≤1px）
    DisplayMap map100;
    std::vector<DisplayInfo> d100(1);
    d100[0].id = 1;
    d100[0].width = 3840;
    d100[0].height = 2160;
    d100[0].scale = sc.scale;
    d100[0].primary = true;
    QA_CHECK(map100.SetDisplays(std::move(d100)) == Status::Ok);
    long long sum = 0;
    for (int i = 0; i < 100; ++i) sum += map100.ScaleRelative(1, 0, 1.0f).dx;
    const long long expect = static_cast<long long>(100 * sc.scale + 0.5f);
    const long long diff = sum > expect ? sum - expect : expect - sum;
    if (diff > 1) {
      char buf[200];
      std::snprintf(buf, sizeof(buf), "%s 下 100 次 +1 累计 = %lld，期望 %lld（误差 %lld > 1）", sc.name,
                    sum, expect, diff);
      g_rec.Add(__FILE__, __LINE__, buf);
    }
  }
}

// ---------------------------------------------------------------------------
// F8：锁屏期间不降级、解锁后重新数 8 帧
// ---------------------------------------------------------------------------

void CheckPeerLocked() {
  FakeClock clock;
  int switches = 0;
  std::vector<LadderEvent> events;
  CaptureLadder ladder(
      LadderPolicy{}, [&switches](CaptureLevel) {
        ++switches;
        return Status::Ok;
      },
      [&events](const LadderEvent& e) { events.push_back(e); }, clock);

  // 1) 锁屏期间黑帧：不算故障、不降级（20 帧 × 100ms = 2s，已越过 1.5s 防抖，
  //    所以不降级只能是"锁屏豁免"生效，不是防抖挡住的）
  ladder.SetPeerLocked(true);
  QA_CHECK(ladder.peer_locked());
  for (int i = 0; i < 20; ++i) {
    clock.AdvanceMs(100);
    QA_EQ(static_cast<int>(ladder.Report(CaptureVerdict::Black)),
          static_cast<int>(LadderAction::Keep));
  }
  QA_EQ(switches, 0);
  QA_CHECK(ladder.current() == CaptureLevel::WgcDisplay);

  // 2) 锁屏期间 NoFrame **不豁免**（header 明确：一帧都没有 = 采集链路真挂了，
  //    与锁屏无关）。这是设计取舍，我按它验：8 帧 NoFrame 必须触发一次降级。
  for (int i = 0; i < 7; ++i) {
    clock.AdvanceMs(100);
    (void)ladder.Report(CaptureVerdict::NoFrame);
  }
  QA_EQ(switches, 0);  // 第 1..7 帧还不降级
  clock.AdvanceMs(100);
  (void)ladder.Report(CaptureVerdict::NoFrame);
  QA_EQ(switches, 1);  // 第 8 帧降级 —— NoFrame 仍计数
  QA_CHECK(ladder.current() == CaptureLevel::DxgiDuplication);

  // 3) 已降级后重新锁屏：继续黑帧不得再降级
  ladder.SetPeerLocked(true);
  for (int i = 0; i < 20; ++i) {
    clock.AdvanceMs(100);
    (void)ladder.Report(CaptureVerdict::Black);
  }
  QA_EQ(switches, 1);
  QA_CHECK(ladder.current() == CaptureLevel::DxgiDuplication);

  // 4) 解锁：streak 清零（锁屏期间攒的不许带到解锁后），第 1..7 帧不切、第 8 帧才切
  events.clear();
  ladder.SetPeerLocked(false);
  for (int i = 0; i < 7; ++i) {
    clock.AdvanceMs(100);
    (void)ladder.Report(CaptureVerdict::Black);
  }
  QA_EQ(switches, 1);
  clock.AdvanceMs(100);
  const LadderAction action = ladder.Report(CaptureVerdict::Black);
  QA_EQ(switches, 2);
  QA_EQ(static_cast<int>(action), static_cast<int>(LadderAction::SwitchLevel));
  QA_CHECK(ladder.current() == CaptureLevel::WgcWindow);
  QA_EQ(static_cast<int>(events.size()), 1);
  if (!events.empty()) {
    QA_EQ(static_cast<std::uint32_t>(events[0].streak), 8u);
  }
}

// ---------------------------------------------------------------------------
// 反向敏感性：把"修复点"关掉，缺陷必须复现。否则上面那些 PASS 只是巧合。
// ---------------------------------------------------------------------------

void CheckReverseSensitivity() {
  // (a) F5：冷却置 0 → 应当退化成"每帧重试"（这就是修复前的行为）
  {
    FakeClock clock;
    int attempts = 0;
    LadderPolicy policy;
    policy.min_ms_between_init_attempts = 0;  // 关掉退避
    CaptureLadder ladder(
        policy,
        [&attempts](CaptureLevel) {
          ++attempts;
          return Status::IoError;
        },
        nullptr, clock);
    for (int i = 0; i < 16; ++i) {
      clock.AdvanceUs(33'333);
      (void)ladder.Report(CaptureVerdict::Black);
    }
    std::printf("[F5-反向] 冷却=0 时 16 帧调用 %d 次（修复前应远大于 1）\n", attempts);
    QA_CHECK(attempts > 1);  // 没有冷却就会多调 → 证明 500ms 冷却确实是判据
  }

  // (b) F6：采样共振的可复现构造。
  //     亮线放在 x%7==3（**与步长错开**）：退化采样（步长 7/7/7，相位恒 0）只会采到
  //     x=0,7,14... 这些暗列 → 判 UniformBlack（缺陷复现）；互素步长 7/11 + 逐行相位
  //     会打到亮列 → Content。两者对照才证明"互素步长"是承重的，而不是凑巧。
  {
    constexpr std::uint16_t kW = 64;
    constexpr std::uint16_t kH = 64;
    std::vector<std::uint8_t> stripe(static_cast<std::size_t>(kW) * kH * 4, 0);
    for (std::uint16_t y = 0; y < kH; ++y) {
      for (std::uint16_t x = 0; x < kW; ++x) {
        auto* px = stripe.data() + (static_cast<std::size_t>(y) * kW + x) * 4;
        px[3] = 255;
        if (x % 7 == 3) px[0] = px[1] = px[2] = 51;  // 20% 亮度
      }
    }

    BlackFrameConfig degenerate;
    degenerate.sample_stride_px = 7;
    degenerate.sample_stride_alt = 7;
    degenerate.sample_phase_stride = 7;
    BlackFrameDetector bad(degenerate);
    const auto badVerdict = bad.Inspect({stripe.data(), stripe.size()}, kW, kH, kW * 4, PixelFmt::BGRA8);
    std::printf("[F6-反向] 退化采样（7/7/7）对错位 7px 条纹判为 %s（缺陷复现）\n",
                nycdesk::FrameVerdictName(badVerdict));
    QA_EQ(static_cast<int>(badVerdict), static_cast<int>(FrameVerdict::UniformBlack));

    BlackFrameDetector good;  // 默认 7/11/5
    const auto goodVerdict = good.Inspect({stripe.data(), stripe.size()}, kW, kH, kW * 4, PixelFmt::BGRA8);
    std::printf("[F6] 默认互素步长对同一帧判为 %s（期望 Content）\n",
                nycdesk::FrameVerdictName(goodVerdict));
    QA_EQ(static_cast<int>(goodVerdict), static_cast<int>(FrameVerdict::Content));
  }

  // (c) F7：每帧新建 DisplayMap（余量被丢弃）→ 150% 下 100 次 +1 必须漂移
  {
    long long sum = 0;
    for (int i = 0; i < 100; ++i) {
      DisplayMap fresh;
      std::vector<DisplayInfo> d(1);
      d[0].id = 1;
      d[0].width = 3840;
      d[0].height = 2160;
      d[0].scale = 1.5f;
      d[0].primary = true;
      (void)fresh.SetDisplays(std::move(d));
      sum += fresh.ScaleRelative(1, 0, 1.0f).dx;
    }
    std::printf("[F7-反向] 每帧重置状态时 150%% 下 100 次 +1 累计 %lld（期望 150）\n", sum);
    QA_CHECK(sum > 160);  // 无误差扩散必然多跑 → 证明余量机制承重
  }

  // (d) F8：解锁状态下同样 20 帧黑必须降级（锁屏豁免是唯一原因）
  {
    FakeClock clock;
    int switches = 0;
    CaptureLadder ladder(
        LadderPolicy{}, [&switches](CaptureLevel) {
          ++switches;
          return Status::Ok;
        },
        nullptr, clock);
    for (int i = 0; i < 20; ++i) {
      clock.AdvanceMs(100);
      (void)ladder.Report(CaptureVerdict::Black);
    }
    std::printf("[F8-反向] 未锁屏 20 帧黑 → 降级 %d 次\n", switches);
    QA_CHECK(switches >= 1);
  }
}

}  // namespace

int main() {
  CheckSwitchBackoff();
  CheckBlackFrame();
  CheckRelativeDrift();
  CheckPeerLocked();
  CheckReverseSensitivity();

  for (const auto& f : g_rec.failures) {
    std::fprintf(stderr, "[FAIL] %s  %s\n", f.where.c_str(), f.detail.c_str());
  }
  std::printf("断言 %d 条，失败 %zu 条\n", g_rec.checks, g_rec.failures.size());
  return g_rec.failures.empty() ? 0 : 1;
}
