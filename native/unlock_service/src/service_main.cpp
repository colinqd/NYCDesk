// 服务进程入口：SCM 启动时无参数；控制子命令走同一个 exe。
//
// 为什么 install/uninstall 也放在服务 exe 里而不是只给 .cmd 脚本：脚本能做的事（拼 sc 参数）
// 已经在 control.cpp 里被单测钉住，这里只是把同一份计划交给 sc.exe。两套入口若各拼一遍参数，
// 迟早出现「脚本装的服务名和卸载逻辑找的名字不一致」这种只有用户才发现的问题。

#include <cstdio>
#include <string>

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/platform.hpp"

int main(int argc, char** argv) {
  using namespace nycdesk::unlock;

  // SCM 启动服务时命令行是空的（argv 只有程序名）。这一条必须最先处理：
  // 若先走参数解析，SCM 启动会被当成「没给命令」而打印用法并退出 2，服务永远起不来。
  if (argc <= 1) {
    ServiceOptions options;
    return RunService(options);
  }

  const ControlRequest request = ParseControlArgs(argc, argv, true);
  switch (request.command) {
    case ControlCommand::Help:
      std::printf("%s", ServiceUsage().c_str());
      return 0;
    case ControlCommand::Invalid:
      std::fprintf(stderr, "%s\n\n%s", request.error.c_str(), ServiceUsage().c_str());
      return 2;
    case ControlCommand::Install: {
      const std::string exe =
          request.exe_path.empty() ? CurrentProcessImagePath() : request.exe_path;
      if (exe.empty()) {
        std::fprintf(stderr, "取不到当前可执行文件路径，请用 --exe 指定\n");
        return 2;
      }
      const int code = RunScPlan(BuildInstallPlan(exe));
      if (code == 0) {
        std::printf("已登记服务 %s 并尝试启动：sc query %s\n", kServiceName, kServiceName);
        return 0;
      }
      std::fprintf(stderr,
                   "安装失败（sc 退出码 %d）。install 需要**管理员**命令提示符；"
                   "若提示「服务已存在」，先 uninstall。\n",
                   code);
      return 1;
    }
    case ControlCommand::Uninstall: {
      const int code = RunScPlan(BuildUninstallPlan());
      return code == 0 ? 0 : 1;
    }
    case ControlCommand::Start: {
      const int code = RunScPlan(BuildStartPlan());
      return code == 0 ? 0 : 1;
    }
    case ControlCommand::Stop: {
      const int code = RunScPlan(BuildStopPlan());
      return code == 0 ? 0 : 1;
    }
    case ControlCommand::Query: {
      const int code = RunScPlan(BuildQueryPlan());
      return code == 0 ? 0 : 1;
    }
    case ControlCommand::Serve: {
      ServiceOptions options;
      options.session_id = request.session_id;
      options.key_path = request.key_path;
      options.console = request.console;
      return RunService(options);
    }
    default:
      std::fprintf(stderr, "这个命令属于 ctl，不属于服务进程\n\n%s", ServiceUsage().c_str());
      return 2;
  }
}
