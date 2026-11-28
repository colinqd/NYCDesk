// `status --json` 输出的单测。
//
// 这一层的缺陷形态很具体（真实发生过）：停止服务后 `service` 字段仍写 "running"，
// 而同一个对象里的 `running` 已经是 false。读 JSON 的客户端只要挑错一个键，界面就会
// 显示与事实相反的状态。所以这里钉的不是「字段存在」，而是**两个字段永远同源**。

#include <string>

#include "mini_test.hpp"
#include "nycdesk/unlock/service_json.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

// 最小 JSON 值读取：这些用例只关心四个键，引入一个 JSON 解析器只为校验字符串不值当。
std::string ValueOf(const std::string& json, const std::string& key) {
  const std::string needle = "\"" + key + "\":";
  const std::size_t at = json.find(needle);
  if (at == std::string::npos) {
    return std::string();
  }
  std::size_t start = at + needle.size();
  if (start >= json.size()) {
    return std::string();
  }
  if (json[start] == '"') {
    const std::size_t end = json.find('"', start + 1);
    return end == std::string::npos ? std::string() : json.substr(start + 1, end - start - 1);
  }
  const std::size_t end = json.find_first_of(",}", start);
  return json.substr(start, end - start);
}

}  // namespace

TEST(unlock_service_json_running_state_is_consistent) {
  const std::string json = ServiceStatusJson(ServiceState::Running, /*available=*/true,
                                             "远程解锁服务正在运行");
  CHECK_EQ(ValueOf(json, "service"), std::string("running"));
  CHECK_EQ(ValueOf(json, "running"), std::string("true"));
  CHECK_EQ(ValueOf(json, "available"), std::string("true"));
  CHECK_EQ(ValueOf(json, "reason"), std::string("远程解锁服务正在运行"));
  // 单行：读取方按行切分，多一个换行就会把一条 JSON 切成两条。
  CHECK_EQ(json.find('\n'), json.size() - 1);
}

TEST(unlock_service_json_stopped_state_does_not_claim_running) {
  const std::string json =
      ServiceStatusJson(ServiceState::Stopped, /*available=*/false, "远程解锁服务已停止");
  // 上一版就是在这里错的：service 写 "running"，running 写 false。
  CHECK_EQ(ValueOf(json, "service"), std::string("stopped"));
  CHECK_EQ(ValueOf(json, "running"), std::string("false"));
  CHECK_EQ(ValueOf(json, "available"), std::string("false"));
}

TEST(unlock_service_json_service_field_matches_running_for_every_state) {
  const ServiceState states[] = {
      ServiceState::Running,     ServiceState::Stopped,      ServiceState::StartPending,
      ServiceState::StopPending, ServiceState::NotInstalled, ServiceState::AccessDenied,
      ServiceState::Unknown,
  };
  for (const ServiceState state : states) {
    const std::string json = ServiceStatusJson(state, /*available=*/false, "x");
    // 不变量：service == "running" ⟺ running == true。两处独立算值迟早会漂，这里是唯一判据。
    const bool says_running = ValueOf(json, "service") == "running";
    const bool flag_running = ValueOf(json, "running") == "true";
    CHECK_EQ(says_running ? 1 : 0, flag_running ? 1 : 0);
    // service 还必须真的是这个状态的名字，不能退化成「running / 其它」两档。
    CHECK_EQ(ValueOf(json, "service"), std::string(ServiceStateName(state)));
  }
}

TEST(unlock_service_json_reason_is_escaped) {
  const std::string json =
      ServiceStatusJson(ServiceState::AccessDenied, false, "需要管理员\"权限\"\n换行");
  // 引号必须转义，否则客户端解析整条会失败（表现是「查不到状态」而不是「没有权限」）。
  CHECK(json.find("\\\"权限\\\"") != std::string::npos);
  CHECK_EQ(json.find('\n'), json.size() - 1);
}

TEST(unlock_service_json_available_is_independent_of_running) {
  // 在跑但没人登录：available=false 而 running=true —— 两维必须能分开。
  const std::string json = ServiceStatusJson(ServiceState::Running, /*available=*/false, "无人登录");
  CHECK_EQ(ValueOf(json, "running"), std::string("true"));
  CHECK_EQ(ValueOf(json, "available"), std::string("false"));
}
