// 服务进程入口：SCM 启动时无参数；控制子命令走同一个 exe。
//
// 为什么 install/uninstall 也放在服务 exe 里而不是只给 .cmd 脚本：脚本能做的事（拼 sc 参数）
// 已经在 control.cpp 里被单测钉住，这里只是把同一份计划交给 sc.exe。两套入口若各拼一遍参数，
// 迟早出现「脚本装的服务名和卸载逻辑找的名字不一致」这种只有用户才发现的问题。

#include <cstdio>
#include <string>

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/service_state.hpp"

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
      // 重跑 install 的语义是「把服务改成这台机器现在该有的样子」：已经装过就换 binPath
      // （升级到新构建）+ 确保自启，而不是让 sc create 报「已存在」把整条安装路径打断。
      // 判据先问 SCM 再决定用哪套计划 —— 不依赖 sc.exe 的失败码（那是字符串/退出码口径，
      // 换一个 Windows 版本就可能变，而「服务在不在」是可查的事实）。
      const bool installed =
          QueryServiceState(kServiceName).state != ServiceState::NotInstalled;
      int code = RunScPlan(installed ? BuildUpgradePlan(exe) : BuildInstallPlan(exe));
      if (!installed && code == 1073) {
        code = RunScPlan(BuildUpgradePlan(exe));
      }
      if (code == 0) {
        // 安装即默认开启：把启动也做掉，并对**安装者本人**授予启停权限。
        // 这一步是「一次授权换以后不再弹 UAC」的全部内容，所以它必须发生在提权上下文里
        // （install 本身就需要管理员），失败也必须说清楚——否则用户以后每次点开关都会
        // 撞上 ERROR_ACCESS_DENIED，而安装时没人告诉他。
        const std::string service_name = kServiceName;
        (void)RunScPlan(BuildStartPlan());
        std::string grant_detail;
        const nycdesk::Status granted =
            GrantServiceControlToCurrentUser(service_name, &grant_detail);
        const ServiceStatusInfo info = QueryServiceState(service_name);
        std::printf("service=%s state=%s auto_start=%d grant_user_control=%s\n", kServiceName,
                    ServiceStateName(info.state), info.auto_start ? 1 : 0,
                    nycdesk::IsOk(granted) ? "ok" : nycdesk::StatusName(granted));
        if (!nycdesk::IsOk(granted)) {
          std::fprintf(stderr,
                       "警告：未能把启停权限授予当前账户（%s）。客户端设置里的开关届时会要求"
                       "管理员权限。\n",
                       grant_detail.c_str());
        }
        std::printf("已登记服务 %s 并已启动：sc query %s\n", kServiceName, kServiceName);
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
    case ControlCommand::Helper: {
      // 口令从 stdin 来，**不在 argv 里**：进程列表对同机所有用户可见，
      // 一个出现在命令行里的口令等于公开。
      return RunUnlockHelper(request.session_id);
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
