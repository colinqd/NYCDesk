// 服务控制命令单测：参数解析 + sc.exe 安装计划。
//
// 安装动作本身需要管理员，本机不能为跑单测提权；所以「安装时到底会执行哪些 sc 命令」
// 必须在这一层逐条钉死。计划是产品代码（Install 走的就是 BuildInstallPlan），
// 这里断言的就是将来真装机时那条路径。

#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/control.hpp"

namespace {

using namespace nycdesk::unlock;

ControlRequest ParseService(std::vector<std::string> arguments) {
  std::vector<const char*> argv;
  argv.push_back("nycdesk_unlock_service.exe");
  for (const std::string& item : arguments) {
    argv.push_back(item.c_str());
  }
  return ParseControlArgs(static_cast<int>(argv.size()), argv.data(), true);
}

ControlRequest ParseClient(std::vector<std::string> arguments) {
  std::vector<const char*> argv;
  argv.push_back("nycdesk_unlock_ctl.exe");
  for (const std::string& item : arguments) {
    argv.push_back(item.c_str());
  }
  return ParseControlArgs(static_cast<int>(argv.size()), argv.data(), false);
}

bool Contains(const std::vector<std::string>& items, const std::string& needle) {
  for (const std::string& item : items) {
    if (item == needle) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(unlock_control_service_commands) {
  CHECK_EQ(static_cast<int>(ParseService({"install"}).command), static_cast<int>(ControlCommand::Install));
  CHECK_EQ(static_cast<int>(ParseService({"uninstall"}).command), static_cast<int>(ControlCommand::Uninstall));
  CHECK_EQ(static_cast<int>(ParseService({"start"}).command), static_cast<int>(ControlCommand::Start));
  CHECK_EQ(static_cast<int>(ParseService({"stop"}).command), static_cast<int>(ControlCommand::Stop));
  CHECK_EQ(static_cast<int>(ParseService({"query"}).command), static_cast<int>(ControlCommand::Query));
  CHECK_EQ(static_cast<int>(ParseService({"serve"}).command), static_cast<int>(ControlCommand::Serve));
  CHECK_EQ(static_cast<int>(ParseService({}).command), static_cast<int>(ControlCommand::Help));
}

TEST(unlock_control_service_options) {
  const ControlRequest install = ParseService({"install", "--exe", "C:\\Program Files\\NYCDesk\\svc.exe"});
  CHECK(install.command == ControlCommand::Install);
  CHECK(install.exe_path == "C:\\Program Files\\NYCDesk\\svc.exe");

  const ControlRequest serve = ParseService({"serve", "--console", "--session", "2", "--key", "C:\\k.key"});
  CHECK(serve.command == ControlCommand::Serve);
  CHECK(serve.console);
  CHECK_EQ(serve.session_id, 2);
  CHECK(serve.key_path == "C:\\k.key");

  const ControlRequest bad_session = ParseService({"serve", "--console", "--session", "70000"});
  CHECK(bad_session.command == ControlCommand::Invalid);
  CHECK(!bad_session.error.empty());

  const ControlRequest unknown = ParseService({"frobnicate"});
  CHECK(unknown.command == ControlCommand::Invalid);
  CHECK(unknown.error.find("frobnicate") != std::string::npos);

  const ControlRequest stray = ParseService({"start", "--console"});
  CHECK(stray.command == ControlCommand::Invalid);

  const ControlRequest unknown_option = ParseService({"serve", "--watch"});
  CHECK(unknown_option.command == ControlCommand::Invalid);
}

TEST(unlock_control_client_key_arguments) {
  const ControlRequest down = ParseClient({"key", "30", "down", "--mods", "1", "--extended"});
  CHECK(down.command == ControlCommand::Key);
  CHECK_EQ(down.key.scan_code, static_cast<std::uint16_t>(30));
  CHECK(down.key.down);
  CHECK(down.key.extended);
  CHECK_EQ(down.key.mods, static_cast<std::uint16_t>(kModifierCtrl));

  const ControlRequest up = ParseClient({"key", "30", "up"});
  CHECK(up.command == ControlCommand::Key);
  CHECK(!up.key.down);
  CHECK_EQ(up.key.mods, static_cast<std::uint16_t>(0));

  CHECK(ParseClient({"key", "0", "down"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "middle"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "down", "--mods", "99"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "down", "--wat"}).command == ControlCommand::Invalid);
}

TEST(unlock_control_client_mouse_arguments) {
  const ControlRequest move = ParseClient({"mouse", "move", "5000", "2500"});
  CHECK(move.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(move.mouse.action), static_cast<int>(MouseEvent::Action::Move));
  CHECK(move.mouse.absolute);
  CHECK_EQ(move.mouse.x_norm, static_cast<std::uint16_t>(5000));
  CHECK_EQ(move.mouse.y_norm, static_cast<std::uint16_t>(2500));

  CHECK(ParseClient({"mouse", "move", "10001", "0"}).command == ControlCommand::Invalid);

  const ControlRequest click = ParseClient({"mouse", "button", "left", "down", "100", "200"});
  CHECK(click.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(click.mouse.action), static_cast<int>(MouseEvent::Action::Button));
  CHECK_EQ(static_cast<int>(click.mouse.button), 0);
  CHECK(click.mouse.down);
  CHECK(click.mouse.absolute);

  const ControlRequest release = ParseClient({"mouse", "button", "right", "up"});
  CHECK(release.command == ControlCommand::Mouse);
  CHECK(!release.mouse.down);
  CHECK(!release.mouse.absolute);

  CHECK(ParseClient({"mouse", "button", "side", "down"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"mouse", "button", "left", "down", "100"}).command == ControlCommand::Invalid);

  const ControlRequest wheel = ParseClient({"mouse", "wheel", "-120", "--horizontal"});
  CHECK(wheel.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(wheel.mouse.action), static_cast<int>(MouseEvent::Action::Wheel));
  CHECK_EQ(wheel.mouse.wheel, static_cast<std::int32_t>(-120));
  CHECK(wheel.mouse.horizontal);

  CHECK(ParseClient({"mouse", "wheel", "99999"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"mouse", "jump"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"ping"}).command == ControlCommand::Ping);
  CHECK(ParseClient({"keygen"}).command == ControlCommand::Keygen);
  CHECK(ParseClient({"nope"}).command == ControlCommand::Invalid);
}

TEST(unlock_control_install_plan_registers_service_and_recovery) {
  const std::string exe = "C:\\Program Files\\NYCDesk\\nycdesk_unlock_service.exe";
  const std::vector<std::vector<std::string>> plan = BuildInstallPlan(exe);
  CHECK_EQ(plan.size(), static_cast<std::size_t>(4));

  // 1) sc create：服务名、binPath 分开传（路径里有空格时拼串是安装失败的头号原因）、
  //    自启、LocalSystem。
  CHECK_EQ(plan[0].size(), static_cast<std::size_t>(10));
  CHECK(plan[0][0] == "create");
  CHECK(plan[0][1] == kServiceName);
  CHECK(plan[0][2] == "binPath=");
  CHECK(plan[0][3] == exe);
  CHECK(plan[0][4] == "start=");
  CHECK(plan[0][5] == "auto");
  CHECK(plan[0][8] == "obj=");
  CHECK(plan[0][9] == "LocalSystem");

  // 2) 描述（卸载时人要看得出这是什么服务）。
  CHECK(plan[1][0] == "description");
  CHECK(plan[1][1] == kServiceName);
  CHECK(plan[1][2] == kServiceDescription);

  // 3) 失败恢复：三次退避重启 + 每天重置计数。
  CHECK(plan[2][0] == "failure");
  CHECK(plan[2][1] == kServiceName);
  CHECK(Contains(plan[2], "reset="));
  CHECK(Contains(plan[2], "86400"));
  CHECK(Contains(plan[2], "actions="));
  CHECK(Contains(plan[2], "restart/5000/restart/30000/restart/60000"));

  // 4) 装完就起。
  CHECK(plan[3][0] == "start");
  CHECK(plan[3][1] == kServiceName);
}

TEST(unlock_control_uninstall_plan_stops_before_delete) {
  const std::vector<std::vector<std::string>> plan = BuildUninstallPlan();
  CHECK_EQ(plan.size(), static_cast<std::size_t>(2));
  // 先 stop 再 delete：直接 delete 一个正在跑的服务会失败，留下「半个卸载」状态。
  CHECK(plan[0][0] == "stop");
  CHECK(plan[1][0] == "delete");
  CHECK(plan[0][1] == kServiceName);
  CHECK(plan[1][1] == kServiceName);

  const std::vector<std::vector<std::string>> start = BuildStartPlan();
  CHECK_EQ(start.size(), static_cast<std::size_t>(1));
  CHECK(start[0][0] == "start");
  const std::vector<std::vector<std::string>> stop = BuildStopPlan();
  CHECK(stop[0][0] == "stop");
  const std::vector<std::vector<std::string>> query = BuildQueryPlan();
  CHECK(query[0][0] == "query");
}

TEST(unlock_control_usage_mentions_admin_requirement) {
  CHECK(!ServiceUsage().empty());
  CHECK(ServiceUsage().find("install") != std::string::npos);
  CHECK(ServiceUsage().find("--console") != std::string::npos);
  CHECK(!ClientUsage().empty());
  CHECK(ClientUsage().find("ping") != std::string::npos);
}
