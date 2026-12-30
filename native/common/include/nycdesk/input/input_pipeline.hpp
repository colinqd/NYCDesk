// 输入策略层（P1-6，平台无关）：seq 去重/丢旧、鼠标移动合并、ReleaseAll。
//
// 这一层**不做**任何 OS 调用，只依赖 `InputBackend` 接口与 `Clock`，所以能在没有
// SendInput 的机器上（MinGW / CI）用 FakeInputBackend 单测。
//
// 三条纪律（每条都对应一种真实故障）：
//   1. seq 窗口 256：乱序/重复/回退的旧消息必须丢弃（`dropped_stale++`），
//      否则重连后旧包会把光标拉回几秒前的位置。注意这是**消息窗口**，
//      与 crypto 的 anti-replay 窗口（密文层）是两件事，故意不复用。
//   2. 同一 Flush 周期内只下发最后一条 MouseMove（`merged_moves` 计被合并掉的条数）。
//      Button / Wheel / Key / ReleaseAll **绝不合并**：连点两下必须注入两次，
//      合并会丢点击或改变顺序。
//   3. 扫描码非法（`IsValidScanCode` false）→ `rejected++` + InvalidArgument；
//      未知 kind 同样计入 rejected。宁可拒收，也不要静默注入一个错键。
//
// wire 口径（见 protocol/schema/protocol.toml 的 session.input）：
//   * `Input.x_norm / Input.y_norm`：归一化绝对坐标，取值 0..kAbsoluteNormScale 线性映射到
//     [0,1]。`Input.x / Input.y` 是 DEPRECATED 的物理像素字段，**不得**用它做注入；
//   * `Input.dx / Input.dy` 任一非 0 → 按相对位移处理，否则按绝对坐标处理；
//   * `Input.modifiers`：bit0 Ctrl / bit1 Alt / bit2 Shift / bit3 Meta（schema 的字段注释顺序）。

#ifndef NYCDESK_INPUT_INPUT_PIPELINE_HPP_
#define NYCDESK_INPUT_INPUT_PIPELINE_HPP_

#include <array>
#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace input {

// seq 窗口：记住最近 256 条消息的 seq（含当前最大 seq）。
inline constexpr std::uint32_t kSeqWindowSize = 256;
// `Input.x / Input.y` 的归一化满量程：0 → 0.0，kAbsoluteNormScale → 1.0。
inline constexpr std::int32_t kAbsoluteNormScale = 10000;
// COL-86：stuck key 看门狗的超时。
//
// 客户端把 keydown 发出来、keyup 丢了（socket 抖动、发送异常被吃掉），系统就会按自动
// 重复速率一直出这个字符——用户看到的是「连续 aaaa…」，而宿主这边计数一切正常。
// 2 秒取的是「系统重复延迟（默认 500ms）的 4 倍」：正常情况下 down/up 相隔是毫秒级，
// 真正在打字的连打也不会让同一个键按下超过 2 秒而不抬。
inline constexpr std::uint64_t kStuckKeyTimeoutUs = 2'000'000;

// 「已注入文本尾巴」的记录上限（字符数）。取一屏以内：replace_len 能触及的范围最多到这里，
// 再早的字符早已不在焦点窗口里，留着只是让状态无界增长。
inline constexpr std::size_t kInjectedTailChars = 4096;

// `session.text.covered_key` 的判据：**本会话内这个扫描码真的注入成功过**。
//
// 这里曾经有一个 250ms 的「窗口」（一条 Key 帧与它产生的那个字符之间允许的最大间隔）。
// 那是启发式，不是事实：真实链路里 Key 帧与上屏文本之间没有上界——发送队列背压、一次
// 重连、宿主侧一次 UIPI 重试，都会让两者相隔几百毫秒，而窗口一过这份副本就照打，远端
// 于是多一个字符（用户报的「莫名其妙多一个 a」）。反过来，凭据对不上时宁可多发一个字符
// 也不吞用户真打的字，所以判据只在「这条键确实注入过」这一个事实上成立。

// `Input.modifiers` 的位定义（与 schema 字段注释 Ctrl/Alt/Shift/Meta 的顺序一致）。
inline constexpr std::uint16_t kInputModifierCtrl = 0x0001;
inline constexpr std::uint16_t kInputModifierAlt = 0x0002;
inline constexpr std::uint16_t kInputModifierShift = 0x0004;
inline constexpr std::uint16_t kInputModifierMeta = 0x0008;

// 一次看门狗释放的结果：给宿主打日志用（scan + 按住了多久），不参与 input_stats 线上口径 ——
// 加字段就要动 schema，而这条纯属宿主侧自保，主控端不需要知道。
struct StuckKeyRelease {
  std::uint16_t scan_code{};
  std::uint64_t held_us{};
};

struct InputStats {
  std::uint64_t applied{};
  std::uint64_t dropped_stale{};
  std::uint64_t merged_moves{};
  std::uint64_t rejected{};
  std::uint64_t release_all_count{};
  // 挂起移动下发失败次数（UIPI/桌面切换等）。失败会阻止随后的点击/滚轮/按键，
  // 避免「移动没生效但按钮照发」导致点击落在旧坐标。
  std::uint64_t delivery_errors{};
  // 文本注入成功次数（session.text）。独立计数，便于区分「按键生效」与「文本生效」。
  std::uint64_t text_applied{};
  // 文本注入被后端拒绝（平台不支持 / 非法 UTF-8 / 超长）。与 rejected 分开，
  // 因为「文本无法注入」通常是平台能力缺失，而不是对端发了畸形包，诊断含义不同。
  std::uint64_t text_rejected{};
  // 对端报了本机不存在的 display_id、已回退主屏的次数。独立计数是为了让
  // 「对端屏表与本机不一致」这类配置错误可观测；日志只打第一条，不刷屏。
  std::uint64_t display_fallback{};
  // 已注入成功的输入按类型拆分（宿主日志诊断，不上线）：只有 applied 一个总数时，
  // 「光标不动」分不清是没收到 move（全是点击帧）还是 move 注进去了却没落到输入桌面
  // （NYCD-488：applied=342 而 OS 光标 75 秒没动，事后无法回答这 342 条是什么）。
  std::uint64_t abs_moves{};
  std::uint64_t rel_moves{};
  std::uint64_t buttons{};
  std::uint64_t wheels{};
  std::uint64_t keys{};
};

enum class ReleaseReason : std::uint8_t {
  SessionClosed,
  ChannelLost,
  FocusLost,
  UserRequest,
};

class InputPipeline {
 public:
  InputPipeline(media::InputBackend& backend, Clock& clock);

  InputPipeline(const InputPipeline&) = delete;
  InputPipeline& operator=(const InputPipeline&) = delete;

  // 收一条 Input：先做 seq 过滤，再按 kind 分发；MouseMove 可能只入 pending、暂不下发。
  Status Apply(const protocol::Input& in);

  // 文本注入（session.text）。与 Apply 分开的原因是 seq 空间独立：
  // protocol.text.seq 与 protocol.input.seq 各自单调（schema 已如此定义），
  // 若共用同一个序号窗口，文本会把输入的 seq 推高，导致随后到达的输入被判 stale 丢弃。
  //
  // replace_len 按 schema 的语义**真的执行**：先从本会话已注入的文本尾部删掉这么多 UTF-16
  // 码元，再注入 text；text 为空时就是纯删除。忽略它会让主控端每一次删除都在远端静默丢失
  // （详见实现处的注释）。
  Status ApplyText(const protocol::Text& text);
  // 把被合并的 MouseMove 立即下发（周期结束 / 调用方要求实时性时调用）。
  // 返回下发结果；失败时已计数（`delivery_errors`），调用方不得当成成功。
  Status Flush();
  // 释放全部由本管道注入的键与鼠标键；SessionClosed / ChannelLost 会顺带重置 seq 窗口
  // （新会话从 seq=0 重新开始时不会被旧窗口判成 stale）。
  Status ReleaseAll(ReleaseReason why);

  // 看门狗：某键按下超过 [kStuckKeyTimeoutUs] 仍没有 up，就地补一条 keyup（含修饰键同步），
  // 并把 [released] 填成「本次释放了哪些键、各自按住了多久」。宿主主循环每拍调一次。
  //
  // 为什么放在策略层而不是平台层：注入是 OS 调用，但「多久算卡住」是策略；平台层里没有
  // 时钟，也没有办法在没有 SendInput 的机器（MinGW / CI）上被测到。
  Status Tick(std::vector<StuckKeyRelease>* released = nullptr);

  const InputStats& stats() const noexcept { return stats_; }

  /**
   * 最近一次**真的下发成功**的鼠标移动时刻（本管道的时钟口径）；0 = 从未下发过。
   *
   * 为什么需要它（2026-12-09 NYCD-200）：被控端把光标画进视频帧（`cursor_baked`），
   * 于是「指针动了」这件事只体现在像素上；而静止闸门是按像素差异判的，一条只移动光标、
   * 背景没变的帧可能被判成「没变」丢掉——用户看到的是「点击落地、指针不跟随」。
   * 会话层拿这个时刻说：此后还没发过帧，就必须发。
   */
  std::uint64_t last_pointer_move_us() const noexcept { return last_pointer_move_us_; }

  /** 看门狗累计释放次数（宿主侧自保计数，不上线，不进 input_stats）。 */
  std::uint64_t stuck_key_released() const noexcept { return stuck_key_released_; }

  /** `replace_len` 累计删掉的 UTF-16 码元数（宿主侧自保计数，同上：不上线）。 */
  std::uint64_t text_units_deleted() const noexcept { return text_units_deleted_; }

  /** 按 covered_key 判为「同一物理键的副本」而丢弃的文本条数（宿主侧自保计数，不上线）。 */
  std::uint64_t text_dedup_dropped() const noexcept { return text_dedup_dropped_; }

  /** 键注入过、但平台说「当时不产字符」而保留文本的次数（同上，不上线）。 */
  std::uint64_t text_kept_no_character() const noexcept { return text_kept_no_character_; }

 private:
  Status ApplyMove(const protocol::Input& in);
  Status DeliverPendingMove();
  bool AcceptSequence(std::uint32_t seq);
  void ResetSequenceWindow() noexcept;
  // 记录一段刚注入成功的文本（只留「每个字符占几个 UTF-16 码元」的宽度）。
  void NoteInjectedText(std::string_view utf8);
  // 按 replace_len 删掉已注入文本的尾巴；返回删不掉的剩余码元数（0 = 全删）。
  Status DeleteInjectedTail(std::uint32_t units, std::uint32_t* remaining);
  // 一次完整的退格（down + up）；up 失败时把这条键留给看门狗兜底。
  Status PressBackspace();

  media::InputBackend& backend_;
  Clock& clock_;
  InputStats stats_{};

  // seq 窗口：bit k 置位 =「seq_max - k」这条消息已经收到过。
  bool seq_seen_{false};
  std::uint32_t seq_max_{0};
  std::array<std::uint64_t, kSeqWindowSize / 64u> seq_bits_{};

  // 最近一次下发成功的移动时刻（见 last_pointer_move_us 的理由）。
  std::uint64_t last_pointer_move_us_{0};

  // 待下发的移动（同 tick 只保留最后一条）。
  bool has_pending_move_{false};
  std::uint64_t pending_tick_us_{0};
  protocol::Input pending_move_{};
  // 「未知屏回退」的日志只打一次：对端持续发同一个错 id 时，每条都打会把日志淹掉。
  bool logged_display_fallback_{false};

  std::uint64_t last_event_us_{0};

  // 本管道按下过、还没抬起的键。同一个键重复 down 不刷新起点：重复正是「卡住」的表现，
  // 刷新起点会让看门狗永远追不上。
  struct HeldKey {
    std::uint16_t code{};
    std::uint64_t since_us{};
  };
  std::vector<HeldKey> held_keys_;
  std::uint64_t stuck_key_released_{0};

  // 本会话里已经交给**文本通道**的字符，每个字符占几个 UTF-16 码元（1 = 基本平面，2 = 代理对）。
  //
  // 只记宽度不记正文：`replace_len` 的单位是 UTF-16 码元，而退格删一格是「一个字符」，
  // 两者换算只需要宽度。把用户输入的正文留在注入层既没必要（一份不该被留存的副本），
  // 也会让「清空尾部」这类动作变成对敏感内容的操作。
  //
  // 上限按「一屏文本」取：`replace_len` 超出的部分本来也无从追溯（那时远端那段文本
  // 早就不在焦点窗口里了），留更长只会让这段状态无界增长。
  std::deque<std::uint8_t> injected_tail_;
  std::uint64_t text_units_deleted_{0};

  // 本会话内**真注入成功过**的按键（`ReleaseAll` 清空），连同当时的修饰键状态。
  //
  // 记**集合**而不是「最近一条」：covered_key 说的是「这段上屏是 0x1E 这个物理键的副本」，
  // 而 0x1E 可能在本会话里注入过很多次。只记最近一条时，「按 A、再按 B、随后 A 的上屏
  // 副本才到」就判不出来（最近一条是 B），副本照打，远端多一个字符。集合记的是事实：
  // 这条键注入过没有，与它是不是「刚才那条」无关。
  //
  // 修饰键跟着一起记：判「这条键产不产字符」要按**当时的**修饰状态翻译（Ctrl/AltGr
  // 会改变结果），事后再猜就只能猜。
  struct InjectedKey {
    ScanCode code{};
    Modifiers modifiers{};
  };
  std::vector<InjectedKey> injected_keys_;
  std::uint64_t text_dedup_dropped_{0};
  // 键注入过、但平台说「这条键在当时的布局下不产字符」（死键 / 输入法组合 / 无字符键）
  // 而**保留**了文本那一份的次数。没有这个计数，「为什么这次多了一个字符」就只能靠猜。
  std::uint64_t text_kept_no_character_{0};
  bool logged_text_dedup_{false};
  bool logged_text_kept_{false};

  void NoteInjectedKey(ScanCode code, Modifiers modifiers);
  const InjectedKey* FindInjectedKey(ScanCode code) const noexcept;

  void NoteKeyDown(std::uint16_t code, std::uint64_t now_us);
  void NoteKeyUp(std::uint16_t code) noexcept;
};

}  // namespace input
}  // namespace nycdesk

#endif  // NYCDESK_INPUT_INPUT_PIPELINE_HPP_
