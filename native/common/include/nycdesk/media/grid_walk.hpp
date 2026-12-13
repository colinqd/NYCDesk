// 块级网格的 8 邻域展开（帧变化检测与文字检测共用）。
//
// 为什么抽出来：`FrameChangeDetector::ComputeGeometry` 的脏块连通域与 `TextMask` 的
// 孤立块剔除，内层是同一段「8 邻域、跳过自身、越界检查、邻居下标」的循环；两处各写一遍
// 就是「改一处漏一处」——而这类错的表现是「某一类画面下连通域数突然变了」，
// 既不会崩也不会报错。
//
// 只做展开、不决定语义：是否接受邻居、接受后打什么标记、压不压栈，都由调用方给。
// 显式栈仍在调用方（最大 8160 格，递归会爆栈）。

#ifndef NYCDESK_MEDIA_GRID_WALK_HPP_
#define NYCDESK_MEDIA_GRID_WALK_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {
namespace detail {

// accept(neighbour)：这个邻居算不算本连通域的一部分；visit(neighbour)：算的话做什么。
// 两个回调都用模板参数传，热路径上不留 std::function 的间接。
template <typename Accept, typename Visit>
inline void ForEachNeighbour8(std::uint32_t cols, std::uint32_t rows, std::uint32_t x,
                              std::uint32_t y, Accept accept, Visit visit) {
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0) {
        continue;
      }
      const int nx = static_cast<int>(x) + dx;
      const int ny = static_cast<int>(y) + dy;
      if (nx < 0 || ny < 0 || nx >= static_cast<int>(cols) || ny >= static_cast<int>(rows)) {
        continue;
      }
      const std::uint32_t neighbour =
          static_cast<std::uint32_t>(static_cast<std::size_t>(ny) * cols + static_cast<std::uint32_t>(nx));
      if (!accept(neighbour)) {
        continue;
      }
      visit(neighbour);
    }
  }
}

}  // namespace detail
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_GRID_WALK_HPP_
