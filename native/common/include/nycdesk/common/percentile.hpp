// 最近秩（nearest-rank）百分位：主控端量输入往返（native/client）与量帧间隔
// （client_runner）是同一套口径，收在一处免得两边的「p95」慢慢漂成两个定义。
//
// 不用插值：两条路径量的都是整数毫秒，插出来的「小数毫秒」会让人以为量到了亚毫秒精度。

#ifndef NYCDESK_COMMON_PERCENTILE_HPP_
#define NYCDESK_COMMON_PERCENTILE_HPP_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {

// 排序后取 ceil(p/100 * n) - 1：p<=0 落到最小、越过 100 落到最大（不越界）。
inline std::uint32_t PercentileMs(std::vector<std::uint32_t> values, double percent) {
  if (values.empty()) {
    return 0;
  }
  std::sort(values.begin(), values.end());
  const double rank = percent / 100.0 * static_cast<double>(values.size());
  std::size_t index = rank <= 0.0 ? 0u : static_cast<std::size_t>(std::ceil(rank)) - 1u;
  if (index >= values.size()) {
    index = values.size() - 1u;
  }
  return values[index];
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_PERCENTILE_HPP_
