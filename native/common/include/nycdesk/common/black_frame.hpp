// 黑帧检测器（G0「黑屏可恢复」的判定核心）。
//
// 纯算法：不碰 OS API、不知道 WGC/DXGI 存在，输入就是一块像素缓冲 + 格式描述。
// 这样它能被确定性单测覆盖（真实捕获路径在 Stage C 才上设备）。
//
// 判定的语义（刻意区分开，否则「黑屏」与「捕获挂了」混在一个布尔里就永远修不好）：
//   * NoData       —— **缓冲层**没数据：指针空 / size 为 0 / 宽度高未知导致行宽为 0 /
//                     stride 装不下一行 / 缓冲不足以容纳 height 行。
//                     一句话：这块 buffer 本身不合法，不能拿去判黑。
//   * BlankSurface —— surface 描述本身为空（width 或 height 为 0）：捕获对象没建起来。
//   * UniformBlack —— 有合法像素，但画面几乎全黑（非黑占比 <= min_non_black_ratio，或
//                     灰度极低且平坦）。**这才是要触发回退的黑屏**。
//   * Content      —— 其余情况，包括**纯白画面**（故意保留的反转用例：
//                     阈值只杀黑，不能把亮而平的画面也当黑）。
//
// ⚠ 语义修正（QA F6）：第一版把「采样下来全是 0」判成 NoData，导致
//   「锁屏 / 全屏独占 / 深色界面的合法全黑画面」永远不触发回退——黑屏不可恢复。
//   0 是完全合法的像素值，只有 buffer 不合法才是 NoData。
//
// 采样（QA F6 的第二个修正 + Stage C 的覆盖修正）：按两个**互素**步长（默认 7 / 11）在横向交替跳跃，
// 并给每一行一个不同的起始相位。单一固定步长会在「步长 == 图案周期」时整列只采到同一种像素
// （7px 白条纹被漏采成全黑 = 采样共振）；两个互素步长 + 逐行相位把这种对齐打散，
// 且仍是纯确定性算法（同一帧永远采到同一批点，可复现、可回归）。
//
// 纵向**必须铺满整个高度**（Stage C 真机抓出来的缺陷）：采样的行预算由「每行点数」反算，
//   per_row     = ceil(width / min(主步长, 交替步长))
//   rows_budget = max(1, sample_budget / per_row)
//   row_step    = ceil(height / rows_budget)
// 旧实现在纵向也用 x_step（7/11），于是 1920×1080 时 4096 的预算 19 行就耗尽，
// 实际只覆盖**最上面 163 行（15%）**——「上半屏正常、下半屏黑掉」会被判成有内容，
// 黑屏回退永远不触发（方向性错误，不是精度问题）。回归用例：
// black_frame_sampling_covers_full_height / _reverse。
//
// 【预算下限由判据分辨率反推】（Stage C 复测暴露的 P2，2026-11-22 定稿）
//
//   判据 min_non_black_ratio 的语义是「一条高度 2% 的白带就算有内容」。若纵向采样粒度比判据
//   还粗，判据在自己分辨率以下就直接失效：旧默认 4096、1920×1080 时 rows_budget=14
//   （纵向 7.2%），底部 4% 白带（43 行）**一个采样点都落不到**，实测 ratio 精确 0.0000；
//   3840×2160 同样 0.0000（实测见 tests/native/black_frame_test.cpp）。
//   这不是「精度差一点」，是「该判 Content 的目标物测出 0」——虚假降级成黑屏。
//
//   所以纵向分辨率是**不变量**，不是「尽量」：
//       row_step <= max(1, floor(height * min_non_black_ratio / 2))        // 2 倍余量
//   2 倍余量的含义：一条高度恰为判据阈值的白带至少压到 2 个采样行，而不是恰好落在两行之间。
//
//   预算按该不变量**动态反推**，`sample_budget` 只是「基准档位」，**不是天花板**：
//       min_rows    = ceil(height / row_step_limit)
//       实际预算     = clamp(max(sample_budget, min_rows * per_row), .., kMaxSampleBudget)
//   分辨率 → 不变量实际要多少点（per_row 已计入）：
//       1920×1080   per_row=275   min_rows=108  → ~29,700 点   （默认 32,768 档位够用）
//       3840×2160   per_row=549   min_rows=103  → ~56,547 点   （32,768 不够，必须顶上去）
//       7680×4320   per_row=1098  min_rows=101  → ~110,898 点  （继续自动长）
//       15360×8640  per_row=2195  min_rows=101  → ~221,695 点  （也才用到安全阀的 21%）
//   ⚠ 口径：上面四个数是**预算**（per_row × min_rows），不是实际采样点数。实际每帧采到的点数更低，
//   因为奇数行换成交替步长 11（每行点数约只有步长 7 的 7/11，少于 per_row 封顶值）：
//       1080p 预算 32,768 / 实采 24,237      4K 预算 56,547 / 实采 46,330
//       8K   预算 110,898 / 实采 90,865     16K 预算 221,695 / 实采 181,729
//   引用时别混着写（「4K 采 56,547 点」是错的，那是预算）。
//   ⚠ 32768 是**1080p 档位**，不要理解成「32768 就是全部」：写死 32768 会让 4K 的
//   row_step 变成 37（纵向 1.71%），直接违反上面的不变量。
//
//   成本（实测，同一台机器，见 black_frame_inspect_cost_stays_negligible 用例）：
//   单帧 Inspect 1080p = 33.7 µs（Release -O2）/ 126.8 µs（Debug），4K = 64.1 µs / 263.9 µs。
//   也就是最坏情况下 4K 也只吃 30fps 单帧预算（33,333 µs）的 0.8% —— 放大预算没有把
//   检测器变成瓶颈，这是「宁可多采」的依据。
//
// 【2% 是判据阈值，不是可靠检测下界】（QA 复验 D-1 纠错，2026-11-22）
//
//   上面的不变量只保证「一条 2% 白带不会被整条漏掉」，**不**保证读数接近 2%。
//   误差模型（可推导，不是经验值）：分子是「落进白带的**整数个**采样行」，
//       k = 采样行落进白带的个数 ∈ [floor(B/s), ceil(B/s)]，B = 白带行数，s = row_step
//       |k*s - B| <= s  ⇒  读数 = k*s/height ∈ [B/height - s/height, B/height + s/height]
//   而 s/height <= min_non_black_ratio / 2（这正是不变量的形式），于是
//       一条几何占比 ratio 的白带，读数落在 [ratio/2, 1.5 * ratio]
//   2% 白带的读数区间就是 **[1%, 3%]** —— 跨过判据两侧，所以判 Content 还是 UniformBlack
//   必然取决于奇偶行步长。⚠ 首次实现把这条写成「读数落在 0.019~0.021」是**错的**：
//   那个区间要求量化误差 < 5%，只有把余量提到 ~20 倍才可能，与「2 倍余量」自相矛盾。
//
//   逐高度全扫（默认配置、16:9、h=200..2400 共 2201 档，白带行数 = round(height*占比)）：
//       几何占比   判 UniformBlack   最低读数     出现高度
//       2.0%       1656/2201         0.0138       870p
//       2.2%       1100/2201         0.0150       931p
//       2.5%        535/2201         0.0170       1053p
//       3.0%          0/2201         0.0213       910p   ← 可靠下界
//       3.5%          0/2201         0.0257       1188p
//       4.0%          0/2201         0.0325       984p
//   ⇒ **几何 ≥3% 才 2201/2201 判 Content**；2.0%~2.5% 视高度可能判黑。
//   ⚠ 上表必须由 `python tools/hil/black_frame_sweep.py` 现算，禁止手抄：此前一版手抄成
//     「35/61、26/61、14/61」，48 种约定组合都算不出来（QA 穷举确认是计数脚本 bug）。
//     数字不可再生的文档就是下一个「0.019~0.021」。
//   3% 那条的可推导余量：读数下界 = 3% - row_step/height，实测网格上是 0.0207（1080p，s=10）
//   ~ 0.0238（800p，s=5），都高于判据；只有当 row_step 恰好顶到不变量上限（s/height = 1%）
//   时 3% 才会读到 2.0% 正好压在判据上 —— 这是 2 倍余量本身的极限。
//
//   方向很重要：漏检（该 Content 判成 UniformBlack）落在「误判黑 → 触发不必要的回退」
//   这一侧，是不安全的那一侧，所以这里必须写死数字而不是含糊成「大致正确」。
//   要彻底消除这条边界得把余量提到 3~4 倍（预算再涨 50%~100%），**当前不采纳**：
//   真实场景下界是 4% 白带（61/61 Content、最低读数 0.0364、距判据余量 0.0164 = 82%），
//   已由 black_frame_thin_band_1080p_bottom_4pct_is_content 等用例固定；
//   3% 下界由 black_frame_thin_band_3pct_is_content_at_many_heights 钉住。

#ifndef NYCDESK_COMMON_BLACK_FRAME_HPP_
#define NYCDESK_COMMON_BLACK_FRAME_HPP_

#include <cstdint>

#include "nycdesk/common/bytes.hpp"

namespace nycdesk {

struct BlackFrameConfig {
  std::uint32_t sample_stride_px{7};        // 主采样步长（素数）
  std::uint32_t sample_stride_alt{11};      // 交替采样步长（与主步长互素，破采样共振）
  std::uint32_t sample_phase_stride{5};     // 逐行相位步长（与两个采样步长都互素）
  // 采样预算（点/帧）的**基准档位**，默认 32768 对应 1920×1080。
  // ⚠ 它不是硬天花板：实际预算 = max(本值, 判据反推的预算)，再有 kMaxSampleBudget 安全阀。
  // 为什么改名（旧名 max_samples）：旧语义「单帧最多采样点数」与纵向分辨率不变量**不可能**
  // 同时成立（4K 要不变量就得 5.7 万点 > 32768）。留旧名会让读者以为放大分辨率后预算仍是
  // 32768，进而以为 4K 的不变量也满足了 —— 名字说谎比改名字危险，所以改成 sample_budget。
  std::uint32_t sample_budget{32768};
  std::uint8_t luma_black{16};              // luma <= 该值视为黑（limited range 黑电平 16）
  float min_non_black_ratio{0.02f};         // 非黑像素占比低于该值 → 判黑
  float min_luma_stddev{1.5f};              // 灰度标准差低于该值 → 视为平坦
};

enum class PixelFmt : std::uint8_t {
  BGRA8 = 0,  // Windows 桌面常见排布（字节序 B,G,R,A）
  RGBA8 = 1,  // 与 BGRA8 通道序相反
  NV12 = 2,   // Y 平面 + 交错的 UV 平面；只读 Y
};

enum class FrameVerdict : std::uint8_t {
  Content = 0,
  UniformBlack = 1,
  NoData = 2,
  BlankSurface = 3,
};

const char* FrameVerdictName(FrameVerdict verdict) noexcept;

// 「这一帧能不能让远端看见」比「这一帧是不是全黑」宽一档：整屏平均 luma 低于该值时，
// 远端看到的是一片漆黑，与全黑**无法区分**，但 UniformBlack 的判据（非黑占比 <= 2%）
// 会放它过去 —— 一条 2% 的亮带、一个烘焙进画面的光标、一屏「暗到几乎全黑」的合成结果，
// 都能把占比顶过判据，于是 capture_black 一次都不响（NYCD-148 现场就是这样：
// `capture_black frames=0` 与 `video_static skipped=1368` 并存）。
//
// 12 的来历：BlackFrameConfig::luma_black 是逐像素的黑电平（16，limited range）。
// 一帧的平均 luma **低于黑电平**，说明几乎没有像素在黑电平之上 —— 那不是「暗色主题的界面」
// （深色主题带文字时均值在 20~30），而是「没有画面」。留 4 的余量给采样与压缩抖动。
// 与占比判据互补：占比管「有多少内容是亮的」，均值管「整体亮不亮」，任一命中都算看不清。
constexpr float kUnreadableLumaMean = 12.0f;
struct BlackFrameStats {
  std::uint64_t inspected{0};        // 累计采样点
  std::uint64_t black{0};            // 累计判黑采样点
  float last_non_black_ratio{0.0f};  // 最近一帧的非黑占比
  float last_luma_mean{0.0f};        // 最近一帧的平均 luma
};

class BlackFrameDetector {
 public:
  explicit BlackFrameDetector(BlackFrameConfig config = BlackFrameConfig{});

  // 判定一帧。buffer 必须是**借用**视图，本类不持有其生命周期。
  FrameVerdict Inspect(ByteSpan buffer, std::uint16_t width, std::uint16_t height, std::uint32_t stride,
                       PixelFmt format);

  const BlackFrameStats& stats() const noexcept { return stats_; }
  const BlackFrameConfig& config() const noexcept { return config_; }

  // 只清统计，不改配置（换显示器/重连时用）。
  void Reset() noexcept;

 private:
  BlackFrameConfig config_;
  BlackFrameStats stats_;
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_BLACK_FRAME_HPP_
