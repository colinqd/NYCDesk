// InputPipeline 实现：纯策略，不碰 OS。
//
// 「同一 Flush 周期」的判定：以 `Clock::NowUs()` 的**同一读数**为一个周期。
// 生产侧每帧调用一次 Flush()，两条移动之间时钟通常不同；测试里不推进 FakeClock
// 就等价于「同一 tick」，正好覆盖「3 条移动只下发 1 条」的契约。

#include "nycdesk/input/input_pipeline.hpp"

#include <cstddef>
#include <cstdio>

#include "nycdesk/media/scancode.hpp"

namespace nycdesk {
namespace input {
namespace {

constexpr std::size_t kSeqWords = kSeqWindowSize / 64u;

// 主动按一下退格用的 set-1 扫描码。这里不查 keymap.cpp 的表：那张表是 VK → 扫描码（反方向），
// 而这里是「按一个已知的物理键」。值必须与 Android ScanCodes.BACKSPACE、Dart 扫描码表一致（都是 0x0E）。
constexpr ScanCode kBackspaceScanCode = 0x000E;

// 把 256 位窗口左移 count 位（bit k ↔ seq_max - k，seq_max 增大 count 后旧 bit k 落到 k+count）。
void ShiftBitsLeft(std::array<std::uint64_t, kSeqWords>* bits, std::uint32_t count) noexcept {
  if (count == 0) {
    return;
  }
  const std::uint32_t word_shift = count / 64u;
  const std::uint32_t bit_shift = count % 64u;
  std::array<std::uint64_t, kSeqWords> shifted{};
  for (std::size_t index = kSeqWords; index-- > 0;) {
    if (index < static_cast<std::size_t>(word_shift)) {
      continue;
    }
    const std::size_t source = index - static_cast<std::size_t>(word_shift);
    std::uint64_t value = (*bits)[source] << bit_shift;
    if (bit_shift != 0 && source > 0) {
      value |= (*bits)[source - 1] >> (64u - bit_shift);
    }
    shifted[index] = value;
  }
  *bits = shifted;
}

// wire 的 x/y（0..kAbsoluteNormScale）→ [0,1]；越界/负数夹到边界（对端输入必须防御）。
float NormalizedCoordinate(std::int32_t value) noexcept {
  return Clamp01(static_cast<float>(value) / static_cast<float>(kAbsoluteNormScale));
}

Modifiers ToModifiers(std::uint16_t bits) noexcept {
  Modifiers modifiers;
  modifiers.ctrl = (bits & kInputModifierCtrl) != 0;
  modifiers.alt = (bits & kInputModifierAlt) != 0;
  modifiers.shift = (bits & kInputModifierShift) != 0;
  modifiers.meta = (bits & kInputModifierMeta) != 0;
  return modifiers;
}

}  // namespace

InputPipeline::InputPipeline(media::InputBackend& backend, Clock& clock) : backend_(backend), clock_(clock) {}

bool InputPipeline::AcceptSequence(std::uint32_t seq) {
  if (!seq_seen_) {
    seq_seen_ = true;
    seq_max_ = seq;
    seq_bits_.fill(0);
    seq_bits_[0] = 1;  // 当前最大的 seq 本身
    return true;
  }

  if (seq > seq_max_) {
    const std::uint32_t advance = seq - seq_max_;
    if (advance >= kSeqWindowSize) {
      seq_bits_.fill(0);  // 跨度超过整个窗口：旧记录全部过期
    } else {
      ShiftBitsLeft(&seq_bits_, advance);
    }
    seq_max_ = seq;
    seq_bits_[0] |= 1;
    return true;
  }

  // seq <= seq_max_：回退或重复，一律丢弃。
  // 传输层是 TCP（有序、无重复），Input.seq 在同一会话内必须单调递增（P1-4 的决定）；
  // 回退通常意味着对端异常重启了序号，此时放行反而会把旧操作重放一遍。
  const std::uint32_t behind = seq_max_ - seq;
  if (behind < kSeqWindowSize) {
    const std::size_t word = static_cast<std::size_t>(behind / 64u);
    if ((seq_bits_[word] & (1ull << (behind % 64u))) != 0) {
      return false;  // 重复（窗口内已见）
    }
  }
  // 窗口内未见但小于 max：仍按「回退」丢弃（上面的分支只用于区分重复/丢旧，两种都计数）。
  return false;
}

void InputPipeline::ResetSequenceWindow() noexcept {
  seq_seen_ = false;
  seq_max_ = 0;
  seq_bits_.fill(0);
}

Status InputPipeline::Apply(const protocol::Input& in) {
  last_event_us_ = clock_.NowUs();

  // seq 过滤先于一切副作用：旧包/重包连 pending 都不能碰。
  if (!AcceptSequence(in.seq)) {
    ++stats_.dropped_stale;
    return Status::Ok;
  }

  switch (in.kind) {
    case protocol::InputKind::MouseMove:
      return ApplyMove(in);

    case protocol::InputKind::MouseButton: {
      // 先落地挂起的移动，保证「移到目标点再点击」的顺序；移动失败就不点击，
      // 否则按钮会作用在旧坐标上（见 R-13）。
      //
      // 注意这里的「挂起移动」一定是**上一条 MouseMove**。MouseButton 帧自带的
      // x_norm/y_norm 不参与定位：真机反馈「触摸板上点一下，光标先跳到别处再按」
      // 就是因为曾经按这两个字段先移动了一次。触摸板模式下手指位置与远端光标
      // 位置无关，坐标只能是「当前光标在哪」的复述 —— 复述不该被当成移动指令。
      const Status flushed = DeliverPendingMove();
      if (!IsOk(flushed)) {
        return flushed;
      }
      if (in.button == protocol::MouseButton::None) {
        ++stats_.rejected;
        return Status::InvalidArgument;
      }
      const Status status = backend_.MouseButton(in.button, in.down);
      if (IsOk(status)) {
        ++stats_.applied;
        ++stats_.buttons;
      }
      return status;
    }

    case protocol::InputKind::MouseWheel: {
      const Status flushed = DeliverPendingMove();
      if (!IsOk(flushed)) {
        return flushed;
      }
      // schema_rev 11：一帧只表达**一个轴**。两轴同时非零是非法帧 —— 猜哪个优先会让
      // 「斜向滚」变成「一帧只生效一半」，而且两端各自的取舍还可能不同；宁可拒收。
      if (in.wheel != 0 && in.hwheel != 0) {
        ++stats_.rejected;
        return Status::InvalidArgument;
      }
      // hwheel 缺省 0 就是「没有横向滚动」：老客户端不发这个键，解出来恒为 0，
      // 于是继续走纵向那条路，行为与 schema_rev 10 逐字节一致。
      const Status status =
          in.hwheel != 0 ? backend_.MouseWheelX(in.hwheel) : backend_.MouseWheel(in.wheel);
      if (IsOk(status)) {
        ++stats_.applied;
        ++stats_.wheels;
      }
      return status;
    }

    case protocol::InputKind::Key: {
      // 扫描码非法必须在注入之前挡掉（0xE04B / 0x1E00 之类）。
      if (!IsValidScanCode(in.scan_code)) {
        ++stats_.rejected;
        return Status::InvalidArgument;
      }
      const Status flushed = DeliverPendingMove();
      if (!IsOk(flushed)) {
        return flushed;
      }
      const Status status = backend_.Key(in.scan_code, in.down, ToModifiers(in.modifiers));
      if (IsOk(status)) {
        ++stats_.applied;
        ++stats_.keys;
        // 记下来给 covered_key 用：上屏文本到达时，靠它判「这段字符是不是这条键的副本」
        // （判据是本会话里这条键注入过，见 ApplyText 的注释）。
        NoteInjectedKey(in.scan_code, ToModifiers(in.modifiers));
        // 只有真的注入成功才记账：被后端拒掉的 down 不会让系统进入「按住」状态。
        if (in.down) {
          NoteKeyDown(in.scan_code, clock_.NowUs());
        } else {
          NoteKeyUp(in.scan_code);
        }
      }
      return status;
    }

    case protocol::InputKind::ReleaseAll: {
      // 安全动作：挂起移动下发失败也必须释放按键；失败已计入 delivery_errors。
      (void)DeliverPendingMove();
      const Status status = backend_.ReleaseAll();
      if (IsOk(status)) {
        ++stats_.applied;
        ++stats_.release_all_count;
        // 全抬成功之后账本一定干净；不清的话看门狗会对着已经抬起的键再补 up
        // （线上 ReleaseAll 走这条分支，不经过 ReleaseAll(reason) 那个出口）。
        held_keys_.clear();
        // 文本尾巴同理：对端已经把这个会话的文本尾巴清掉了，再拿它算 replace_len
        // 只会去删下一个会话里跟它无关的字符。
        injected_tail_.clear();
        // 去重凭据一并作废：下一个会话的第一条文本不该跟上一个会话的按键扯上关系。
        injected_keys_.clear();
      }
      return status;
    }
  }

  // 未知 kind（协议升级/畸形包）：不猜语义，拒收并计数。
  ++stats_.rejected;
  return Status::InvalidArgument;
}

Status InputPipeline::ApplyText(const protocol::Text& text) {
  last_event_us_ = clock_.NowUs();

  // 空文本 + 没有回改长度 = 合法但无意义的包（schema 允许，发送方本应避免）：不计 rejected，
  // 否则一个行为不当的客户端会把统计刷成「大量拒绝」，掩盖真实问题。
  //
  // ⚠ 反过来「空文本 + replace_len>0」是**纯删除**，必须照做。主控端把输入法落点里的内容
  // 删掉时发的就是这一条（ime_text_forwarder.dart 的差分只对文本通道的字符用 replace_len；
  // ASCII 走按键通道，退格由客户端自己发）。早先这里按「空串 = 无操作」一律早退，于是每一次
  // 删除都在远端静默丢失：本地以为删掉了（基准照常推进），远端还留着。用户看到的是
  // 「远端凭空多出一个字符」——典型是输入法回改后残留的那个字母 a——而两端日志都正常。
  if (text.text.empty() && text.replace_len == 0) {
    return Status::Ok;
  }

  // covered_key：这条上屏是「刚才那个物理键的副本」（Windows 上一次按键既有 WM_KEYDOWN 也有
  // WM_CHAR）。判据放在被控端是有意的 —— 只有这里知道那条 Key 帧**真的注入成功了**；
  // 客户端按帧边界猜，漏判就是远端多一个字符（用户看到的"莫名其妙多一个 a"），
  // 误判就是把用户真要的字吞掉。两者都不可接受，所以把事实留给能看见事实的一端。
  //
  // 判据是两条事实，一条也不许换成时间窗口或「最近一条」：
  //   1. **本会话里这个扫描码注入成功过** —— 客户端只在「落点里正好多出一个字符、且这一拍
  //      有物理键走过扫描码通道」时才带 covered_key，所以带凭据的文本按构造就是副本。
  //      上一版还要求它「是最近那一条、且在 250ms 内」，两个都不是事实：窗口一过（背压/
  //      重连/重试）副本照打，中间夹了别的按键时凭据也对不上——两种情形都只剩「远端多一个
  //      字符」这一个结果，正是用户报的那一个。
  //   2. **那条键真的产出了字符** —— `SendInput` 收下不等于产出。死键在等第二个键、无字符键
  //      （方向键 / F 键）、前台挂着输入法（键进了 IME 的组合缓冲）三种情形下，字符只在文本
  //      通道那一份里；这时丢掉它就是吞用户真打的字。
  const InjectedKey* injected =
      text.covered_key != 0 ? FindInjectedKey(text.covered_key) : nullptr;
  if (injected != nullptr && backend_.KeyProducesCharacter(injected->code, injected->modifiers)) {
    ++text_dedup_dropped_;
    if (!logged_text_dedup_) {
      logged_text_dedup_ = true;
      std::fprintf(stderr,
                   "input: 上屏文本与 0x%X 的按键是同一物理键（本会话已注入过且产出了字符），"
                   "已丢弃文本副本\n",
                   static_cast<unsigned>(text.covered_key));
    }
    return Status::Ok;
  }
  if (injected != nullptr) {
    // 键注入过，但平台说它此刻不产字符（死键 / 输入法组合 / 无字符键）：保留文本那一份。
    // 这个计数是「为什么这次多了一个字符」唯一的可观测依据，所以它必须存在。
    ++text_kept_no_character_;
    if (!logged_text_kept_) {
      logged_text_kept_ = true;
      std::fprintf(stderr,
                   "input: 0x%X 的按键注入过，但平台说它此刻不产字符（死键/输入法/无字符键），"
                   "这次保留文本那一份\n",
                   static_cast<unsigned>(text.covered_key));
    }
  }

  // 先落地挂起的移动：文本要注入到「当前焦点」，而焦点可能刚被一次点击改变。
  // 顺序反了会把文本打进旧窗口（典型：点了输入框却打在上一处）。
  const Status flushed = DeliverPendingMove();
  if (!IsOk(flushed)) {
    return flushed;
  }

  if (text.replace_len != 0) {
    std::uint32_t remaining = 0;
    const Status deleted = DeleteInjectedTail(text.replace_len, &remaining);
    if (!IsOk(deleted)) {
      ++stats_.text_rejected;
      return deleted;
    }
  }

  if (text.text.empty()) {
    // 纯删除：这条消息要的目标状态已经达成，按「文本操作生效」计一次。
    ++stats_.text_applied;
    return Status::Ok;
  }

  const Status status = backend_.Text(text.text);
  if (IsOk(status)) {
    ++stats_.text_applied;
    // 只有真注入成功才记账：被后端拒掉的文本没进远端，记下来只会让下一次 replace_len
    // 去删一段根本不存在的文本。
    NoteInjectedText(text.text);
  } else {
    // NotSupported 也算 rejected：对端必须知道「这段文本没打出去」，
    // 否则用户看到输入框没反应却无从判断。
    ++stats_.text_rejected;
  }
  return status;
}

void InputPipeline::NoteInjectedText(std::string_view utf8) {
  for (const char raw : utf8) {
    const auto byte = static_cast<unsigned char>(raw);
    if ((byte & 0xC0u) == 0x80u) {
      continue;  // UTF-8 续字节：它属于上一个字符，不是独立的字符
    }
    // 4 字节序列是基本平面之外的字符（emoji、扩展区汉字），在 UTF-16 里占两个码元；
    // 其余（1..3 字节）都占一个。replace_len 数的是码元，所以这里必须区分。
    injected_tail_.push_back(byte >= 0xF0u ? 2u : 1u);
  }
  while (injected_tail_.size() > kInjectedTailChars) {
    injected_tail_.pop_front();
  }
}

Status InputPipeline::DeleteInjectedTail(std::uint32_t units, std::uint32_t* remaining) {
  std::uint32_t left = units;
  while (left > 0 && !injected_tail_.empty()) {
    const std::uint32_t width = injected_tail_.back();
    if (width > left) {
      // replace_len 把代理对劈成了两半。宁可少删一个字符：多按的那一次退格删掉的是远端
      // 别处的**用户正文**，而少删一格最多留一个字符，下一次差分就会对齐回来。
      break;
    }
    const Status status = PressBackspace();
    if (!IsOk(status)) {
      if (remaining != nullptr) {
        *remaining = left;
      }
      return status;
    }
    injected_tail_.pop_back();
    left -= width;
    text_units_deleted_ += width;
  }
  if (remaining != nullptr) {
    *remaining = left;
  }
  if (left != 0) {
    // 要删的内容不在本会话注入的文本里（走按键通道打进去的，或上一个会话留下的）。如实记下来，
    // 不凭猜测补退格：往远端按一次空格键就是删用户的正文，而这里的证据不足以判断该不该删。
    std::fprintf(stderr,
                 "input: replace_len=%u 超出本会话已注入的文本，还差 %u 个码元未删（不补猜测性退格）\n",
                 static_cast<unsigned>(units), static_cast<unsigned>(left));
  }
  return Status::Ok;
}

Status InputPipeline::PressBackspace() {
  const Status down = backend_.Key(kBackspaceScanCode, true, Modifiers{});
  if (!IsOk(down)) {
    return down;
  }
  // 记账走与真实按键同一条路：up 若注入失败（UIPI / 桌面切换），这条键会留在 held_keys_ 里，
  // 由 Tick 的看门狗在 kStuckKeyTimeoutUs 内补抬并记日志。
  NoteKeyDown(kBackspaceScanCode, clock_.NowUs());
  const Status up = backend_.Key(kBackspaceScanCode, false, Modifiers{});
  if (IsOk(up)) {
    NoteKeyUp(kBackspaceScanCode);
    ++stats_.applied;
    ++stats_.keys;
  }
  return up;
}

Status InputPipeline::ApplyMove(const protocol::Input& in) {
  const std::uint64_t now_us = last_event_us_;

  if (has_pending_move_ && pending_tick_us_ == now_us) {
    // 同一周期：只留最后一条，前一条计入合并数（3 条 → merged_moves=2）。
    pending_move_ = in;
    ++stats_.merged_moves;
    return Status::Ok;
  }
  if (has_pending_move_) {
    const Status status = DeliverPendingMove();
    if (!IsOk(status)) {
      return status;
    }
  }
  pending_move_ = in;
  pending_tick_us_ = now_us;
  has_pending_move_ = true;
  return Status::Ok;
}

Status InputPipeline::DeliverPendingMove() {
  if (!has_pending_move_) {
    return Status::Ok;
  }
  const protocol::Input move = pending_move_;
  has_pending_move_ = false;

  Status status = Status::Ok;
  const bool relative = move.dx != 0 || move.dy != 0;
  if (relative) {
    status = backend_.MouseRelative(RelDelta{move.dx, move.dy});
  } else {
    // 绝对坐标只认 x_norm/y_norm：schema 已把 x/y 标成 DEPRECATED（「仅解码兼容」），
    // 所有生产者（Android 主控、本机输入采集、FFI）写的都是 x_norm/y_norm。
    // 曾经这里读的是 x/y —— 那些字段恒为 0，于是每一次远端点击都落在屏幕左上角 (0,0)，
    // 表现为「点了没反应」；echo-only 路径不看注入效果，所以一直没暴露。
    const NormPoint point{NormalizedCoordinate(move.x_norm), NormalizedCoordinate(move.y_norm)};
    // 后端用 NotFound 表示「本机没有这块屏」。此时回退主屏并计数，而不是把事件丢掉：
    // 丢掉一条 move 会让对端以为光标还在原处，随后的点击就落到错的位置。
    // 只有后端明确说「没这块屏」才回退；其它失败（UIPI 等）原样上报，不掩盖。
    status = backend_.MouseAbsolute(point, move.display_id);
    if (status == Status::NotFound) {
      ++stats_.display_fallback;
      if (!logged_display_fallback_) {
        logged_display_fallback_ = true;
        std::fprintf(stderr, "input: 对端 display_id=%u 在本机不存在，已回退主屏\n",
                     static_cast<unsigned>(move.display_id));
      }
      status = backend_.MouseAbsolute(point, 0);
    }
  }
  if (IsOk(status)) {
    ++stats_.applied;
    if (relative) {
      ++stats_.rel_moves;
    } else {
      ++stats_.abs_moves;
    }
    // 只记「真的落地」的那一次：被后端拒掉的移动没有改变屏幕上的像素，
    // 拿它去逼一帧只会白白编码一张一模一样的图。
    last_pointer_move_us_ = clock_.NowUs();
  } else {
    ++stats_.delivery_errors;
  }
  return status;
}

Status InputPipeline::Flush() { return DeliverPendingMove(); }

Status InputPipeline::ReleaseAll(ReleaseReason why) {
  // 释放语义 = 结束输入：挂起的移动直接丢弃，避免「焦点已丢失还把光标挪走」。
  has_pending_move_ = false;

  const Status status = backend_.ReleaseAll();
  if (IsOk(status)) {
    ++stats_.applied;
    ++stats_.release_all_count;
    // 全抬成功之后账本一定干净；不清的话看门狗会对着已经抬起的键再补 up。
    held_keys_.clear();
    // 文本尾巴跨会话不成立（远端那段文本随会话一起没了）：留着会让下一条 replace_len
    // 去删用户正文。
    injected_tail_.clear();
  }
  // 会话/通道结束意味着下一条流可能从 seq=0 重新开始；重置窗口才不会全判 stale。
  // 去重凭据随释放一起作废：下一个会话的第一条文本不该跟上一个会话的按键扯上关系。
  injected_keys_.clear();
  if (why == ReleaseReason::SessionClosed || why == ReleaseReason::ChannelLost) {
    ResetSequenceWindow();
  }
  return status;
}

void InputPipeline::NoteInjectedKey(ScanCode code, Modifiers modifiers) {
  // 同一扫描码只记一次：凭据问的是「这条键注入过没有」，记几遍都一样，而集合大小
  // 因此被钉在「合法扫描码的种类数」上（<200），不会随会话长度增长。同一个键带不同
  // 修饰键时保留第一次见到的记录：凭据只用来判「这条键注入过」，修饰键只参与「产不产
  // 字符」的翻译，而带上不同的修饰键几乎只会把结果从「产字符」变成「不产」——那是
  // 保守方向（保留文本），不会吞字。
  if (FindInjectedKey(code) != nullptr) {
    return;
  }
  injected_keys_.push_back(InjectedKey{code, modifiers});
}

const InputPipeline::InjectedKey* InputPipeline::FindInjectedKey(ScanCode code) const noexcept {
  for (const InjectedKey& known : injected_keys_) {
    if (known.code == code) {
      return &known;
    }
  }
  return nullptr;
}

void InputPipeline::NoteKeyDown(std::uint16_t code, std::uint64_t now_us) {
  for (const HeldKey& held : held_keys_) {
    if (held.code == code) {
      // 同一键的重复 down 不刷新起点：重复本身就是「卡住」的症状，
      // 每次重复都刷新会让看门狗永远等不到超时。
      return;
    }
  }
  held_keys_.push_back(HeldKey{code, now_us});
}

void InputPipeline::NoteKeyUp(std::uint16_t code) noexcept {
  for (auto it = held_keys_.begin(); it != held_keys_.end(); ++it) {
    if (it->code == code) {
      held_keys_.erase(it);
      return;
    }
  }
}

Status InputPipeline::Tick(std::vector<StuckKeyRelease>* released) {
  if (held_keys_.empty()) {
    return Status::Ok;
  }
  const std::uint64_t now_us = clock_.NowUs();
  Status result = Status::Ok;
  for (auto it = held_keys_.begin(); it != held_keys_.end();) {
    const std::uint64_t held_us = now_us >= it->since_us ? now_us - it->since_us : 0;
    if (held_us < kStuckKeyTimeoutUs) {
      ++it;
      continue;
    }
    const StuckKeyRelease key{it->code, held_us};
    // 补一条不带修饰键的 keyup：卡住的若是 Shift/Ctrl，带着它们抬会把修饰键再按回去。
    const Status status = backend_.Key(it->code, false, Modifiers{});
    if (!IsOk(status)) {
      // 抬不起来就留到下一拍再试（UIPI 之类可能是暂时的）；不计入已释放。
      result = status;
      ++it;
      continue;
    }
    ++stuck_key_released_;
    if (released != nullptr) {
      released->push_back(key);
    }
    it = held_keys_.erase(it);
  }
  return result;
}

}  // namespace input
}  // namespace nycdesk
