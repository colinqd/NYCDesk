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
      const std::string installer =
          request.exe_path.empty() ? CurrentProcessImagePath() : request.exe_path;
      if (installer.empty() || DirectoryOf(installer).empty()) {
        std::fprintf(stderr, "取不到当前可执行文件的完整路径，请用 --exe 指定\n");
        return 2;
      }
      // 重跑 install 的语义是「把服务改成这台机器现在该有的样子」，不是「跳过」：
      //   * 服务不在 → create 到安装目录；
      //   * 服务在、但登记的 binPath 在别处（旧构建目录/旧安装路径）→ **迁移**过去
      //     （先复制，再 sc config binPath=）。当成「已是该版本」跳过的话，机器上会一直
      //     跑着旧位置那份，而新装的文件永远不被 SCM 使用（NYCD-155）；
      //   * 服务在、登记的已经是安装目录那份 → 幂等地把 binPath/自启再写一遍。
      // 判据先问 SCM 拿到**实际登记的路径**，不依赖 sc.exe 的失败码（那是字符串/退出码口径，
      // 换一个 Windows 版本就可能变，而「服务在不在、挂在哪儿」是可查的事实）。
      const ServiceStatusInfo before = QueryServiceState(kServiceName);
      const bool installed = before.state != ServiceState::NotInstalled;
      // 先落地到 %ProgramFiles%\NYCDesk\unlock，再按那份登记：SCM 以 SYSTEM 启动的是
      // 安装目录里的文件，构建目录/下载目录可写与否不再影响服务的安全性。
      const FullInstallPlan plan =
          BuildFullInstallPlan(installer, DefaultProgramFilesDir(), installed, before.binary_path);
      // 源/目标/原登记路径先打出来：装失败时这三行就是「谁被复制到哪儿、SCM 原来挂的是哪份」。
      std::printf("install action=%s source=%s target=%s\n", InstallActionName(plan.action),
                  installer.c_str(), plan.layout.service_exe.c_str());
      if (installed) {
        std::printf("install registered_before=%s\n", plan.registered_bin_path.empty()
                                                          ? "(查不到)"
                                                          : plan.registered_bin_path.c_str());
      }
      std::string stage_detail;
      const nycdesk::Status staged = StageInstallFiles(plan.copies, plan.layout, &stage_detail);
      if (!nycdesk::IsOk(staged)) {
        // 原因照实报：只有 ERROR_ACCESS_DENIED 才是「需要管理员」；路径不存在/只读盘/
        // 被占用各自是一句话（旧版本把这几类全说成权限问题，用户照做后结果一模一样）。
        std::fprintf(stderr, "安装失败：无法把文件放进 %s\n  %s\n  %s\n",
                     plan.layout.directory.c_str(), stage_detail.c_str(),
                     InstallErrorHint(staged));
        return 1;
      }
      std::printf("staged=%s\n", plan.layout.directory.c_str());
      int code = RunScPlan(plan.sc);
      if (!installed && code == 1073) {
        code = RunScPlan(BuildUpgradePlan(plan.layout.service_exe));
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
        // 登记后的路径**从 SCM 读回来**，而不是回显刚传进去的那份：日志里说的
        // 「最终登记路径」必须是机器上真的生效的那个值（迁移有没有落地，看这一行）。
        std::printf("registered_bin_path=%s\n",
                    info.binary_path.empty() ? "(查不到)" : info.binary_path.c_str());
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
      // sc 的退出码也分「哪一类」：5 = 被拒（提权才有用），1073 = 已存在（先卸载）。
      std::fprintf(stderr, "安装失败（sc 退出码 %d）：%s\n", code,
                   code == 5      ? "服务控制被拒绝，需要在管理员命令提示符里重跑 install。"
                   : code == 1073 ? "服务已经存在：先 uninstall 再 install。"
                                  : "见上面每条 sc 的输出。");
      return 1;
    }
    case ControlCommand::Uninstall: {
      const int code = RunScPlan(BuildUninstallPlan());
      if (code != 0) {
        return 1;
      }
      // 服务注销之后再删文件：反过来会让 SCM 指向一个不存在的 exe（下次启动报错，服务还在）。
      std::string detail;
      const FullInstallPlan plan =
          BuildFullInstallPlan(CurrentProcessImagePath(), DefaultProgramFilesDir(), false,
                               std::string());
      if (!nycdesk::IsOk(RemoveInstallDir(plan.layout, &detail))) {
        std::fprintf(stderr, "服务已注销，但安装目录没有删干净（%s）：%s\n",
                     plan.layout.directory.c_str(), detail.c_str());
        return 1;
      }
      std::printf("卸载完成：服务已注销，%s 已删除\n", plan.layout.directory.c_str());
      return 0;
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
      return request.unlock_probe
                 ? RunUnlockProbe(request.session_id)
                 : RunUnlockHelper(request.session_id, request.lock_token);
    }
    case ControlCommand::LockScreenHelper: {
      LockScreenHelperOptions options;
      options.session_id = request.session_id;
      options.token = request.lock_token;
      options.target = request.lock_target;
      return RunLockScreenHelper(options);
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
