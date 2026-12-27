// 宿主注册 capabilities 与授权一致（NYCD-351 N-11）。
//
// 反向验证：把 HostCapabilities 改回硬编码 {"input","video"}，下面「未授权 input 不出现」
// 与 audio/file/clipboard 的断言立刻变红。剪贴板默认开启（用户 2026-12-27），
// 不随其他授权位变化，始终宣称 clipboard。

#include <algorithm>
#include <string>
#include <vector>

#include "capabilities.hpp"
#include "mini_test.hpp"

namespace {

using nycdesk::host::HostCapabilities;

bool Has(const std::vector<std::string>& values, const std::string& needle) {
  return std::find(values.begin(), values.end(), needle) != values.end();
}

}  // namespace

TEST(host_capabilities_reflect_authorization) {
  const std::vector<std::string> none = HostCapabilities(false, false, false, false);
  CHECK(Has(none, "video"));
  CHECK(Has(none, "clipboard"));
  CHECK(!Has(none, "input"));
  CHECK(!Has(none, "camera"));
  CHECK(!Has(none, "audio"));
  CHECK(!Has(none, "file"));

  const std::vector<std::string> input_only = HostCapabilities(true, false, false, false);
  CHECK(Has(input_only, "input"));
  CHECK(Has(input_only, "clipboard"));
  CHECK(!Has(input_only, "camera"));

  const std::vector<std::string> all = HostCapabilities(true, true, true, true);
  CHECK(Has(all, "video"));
  CHECK(Has(all, "input"));
  CHECK(Has(all, "camera"));
  CHECK(Has(all, "audio"));
  CHECK(Has(all, "file"));
  CHECK(Has(all, "clipboard"));
  CHECK_EQ(all.size(), static_cast<std::size_t>(6));
}
