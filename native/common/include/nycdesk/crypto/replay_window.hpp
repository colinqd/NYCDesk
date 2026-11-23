// 64 位滑动窗口重放防护。
//
// 语义（与常见 DTLS/IPsec 实现一致）：
//   * seq 高于当前最高序号 → 接受，窗口右移；
//   * seq 落在窗口内且该位未置位 → 接受并置位；
//   * seq 落在窗口内但该位已置位 → 重复包（duplicates）；
//   * seq 落后窗口超过 64 → 太旧（too_old）。
// 计数器只做统计，不参与判定；Reset 会连同计数器一起清零。

#ifndef NYCDESK_CRYPTO_REPLAY_WINDOW_HPP_
#define NYCDESK_CRYPTO_REPLAY_WINDOW_HPP_

#include <cstdint>

namespace nycdesk {
namespace crypto {

class ReplayWindow {
 public:
  static constexpr std::uint64_t kWindowBits = 64;

  // 返回 true 表示该序号可接受（首次出现）；重复/太旧返回 false。
  bool Accept(std::uint64_t seq);

  void Reset();

  std::uint64_t accepted() const noexcept { return accepted_; }
  std::uint64_t duplicates() const noexcept { return duplicates_; }
  std::uint64_t too_old() const noexcept { return too_old_; }

 private:
  bool initialized_{false};
  std::uint64_t highest_{0};
  std::uint64_t bitmap_{0};
  std::uint64_t accepted_{0};
  std::uint64_t duplicates_{0};
  std::uint64_t too_old_{0};
};

}  // namespace crypto
}  // namespace nycdesk

#endif  // NYCDESK_CRYPTO_REPLAY_WINDOW_HPP_
