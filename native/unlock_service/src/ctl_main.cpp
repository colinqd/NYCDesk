// 宿主侧客户端 CLI：与宿主将来要用的 UnlockClient 是**同一份实现**。
//
// 存在的理由：阶段 1 要能「不经过锁屏、不动产品主路径」地验证 宿主 → 服务 → 活动桌面注入
// 这条链路。用 CLI 打同样的帧，等于把要接进宿主的那个类先当产品用一遍；同时也让
// 「服务装没装、密钥对不对、桌面能不能注入」三件事各自有独立的退出码，脚本可以判定。

#include <cstdio>
#include <string>

#include "nycdesk/unlock/auto_unlock.hpp"
#include "nycdesk/unlock/auto_unlock_win.hpp"
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/service_json.hpp"
#include "nycdesk/unlock/service_state.hpp"

namespace {

// 「可用」= 服务在跑 + 有交互会话。两个维度分开报：服务在跑但没人登录时，客户端要显示
// 「已开启（当前无人登录）」，而不是把可用性混进开关值里。
bool HasInteractiveSession() { return nycdesk::unlock::ActiveConsoleSession() >= 0; }

// 单行 JSON：桌面端（Dart）只读一行，不解析人类文案。**不含**管道名、密钥、会话号。
// 内容由 service_json.cpp 生成（纯函数，单测钉住「service 与 running 永不自相矛盾」）。
void PrintServiceJson(const nycdesk::unlock::ServiceStatusInfo& info) {
  const bool available = info.state == nycdesk::unlock::ServiceState::Running &&
                         HasInteractiveSession();
  std::printf("%s", nycdesk::unlock::ServiceStatusJson(info.state, available, info.reason).c_str());
}

int PrintServiceStatus(bool, bool json) {
  const nycdesk::unlock::ServiceStatusInfo info =
      nycdesk::unlock::QueryServiceState(nycdesk::unlock::kServiceName);
  const bool running = info.state == nycdesk::unlock::ServiceState::Running;
  if (json) {
    PrintServiceJson(info);
    return running ? 0 : 3;
  }
  std::printf("service=%s state=%s auto_start=%d available=%d reason=%s\n",
              nycdesk::unlock::kServiceName, nycdesk::unlock::ServiceStateName(info.state),
              info.auto_start ? 1 : 0, (running && HasInteractiveSession()) ? 1 : 0,
              info.reason.c_str());
  // 退出码沿用既有约定：0 = 已经在运行 / 已停止成功；3 = 不可达（未安装或未运行）；
  // 4 = 需要管理员权限。脚本据此决定是去装服务还是去补授权。
  if (running) {
    return 0;
  }
  return info.state == nycdesk::unlock::ServiceState::AccessDenied ? 4 : 3;
}

int ApplyServicePower(bool enable, bool json) {
  nycdesk::unlock::ServiceStatusInfo info;
  const nycdesk::Status status =
      enable ? nycdesk::unlock::StartService(nycdesk::unlock::kServiceName, &info)
             : nycdesk::unlock::StopService(nycdesk::unlock::kServiceName, &info);
  if (json) {
    PrintServiceJson(info);
  } else {
    std::printf("service=%s action=%s ok=%d state=%s reason=%s\n", nycdesk::unlock::kServiceName,
                enable ? "start" : "stop", IsOk(status) ? 1 : 0,
                nycdesk::unlock::ServiceStateName(info.state), info.reason.c_str());
  }
  if (IsOk(status)) {
    return 0;
  }
  if (info.state == nycdesk::unlock::ServiceState::NotInstalled) {
    return 3;
  }
  if (info.state == nycdesk::unlock::ServiceState::AccessDenied) {
    return 4;
  }
  return 5;
}

// 自动解锁（功能 2）的开关与状态。
//
// 为什么这条命令不碰 SCM 也不碰管道：它管的是**凭据文件**里的一位开关。服务没装/没跑时
// 用户仍然要能打开或关闭这个功能（否则界面只能显示「不可用」，用户连下一步都点不了）。
// available 单独报「此刻能不能真解锁」，那是另一个问题。
int AutoUnlockCommand(bool json, bool apply, bool enabled) {
  using namespace nycdesk;
  using namespace nycdesk::unlock;
  const std::string path = DefaultAutoUnlockPath();
  AutoUnlockCredential credential;
  std::string detail;
  const Status loaded = LoadAutoUnlockCredential(path, &credential, &detail);
  const bool read_failed = !IsOk(loaded) && loaded != Status::NotFound;
  if (loaded == Status::NotFound) {
    credential = AutoUnlockCredential{};
  }
  // 首次 `auto-unlock off` 不落盘：盘上本来就是关，新建一份 enabled=false 的文件
  // 只会让宿主/排障以为用户开过这个功能（NYCD-352 F-11）。
  if (!read_failed &&
      AutoUnlockShouldSave(loaded == Status::Ok, apply, enabled, credential.learned)) {
    credential.enabled = enabled;
    std::string save_detail;
    if (!IsOk(SaveAutoUnlockCredential(path, credential, &save_detail))) {
      if (json) {
        std::printf(
            "%s",
            AutoUnlockStatusJson(credential, false, save_detail, AutoUnlockMarkedStale()).c_str());
      } else {
        std::fprintf(stderr, "保存自动解锁开关失败：%s\n", save_detail.c_str());
      }
      return 5;
    }
  }
  if (read_failed) {
    // 读不出来也照样给一行 JSON：界面按行解析，空输出会被当成「ctl 输出不是 JSON」，
    // 于是「文件坏了」会被显示成「ctl 找不到」。
    if (json) {
      std::printf("%s", AutoUnlockStatusJson(AutoUnlockCredential{}, false, detail, false).c_str());
    } else {
      std::fprintf(stderr, "读自动解锁凭据失败：%s\n", detail.c_str());
    }
    return 5;
  }
  const bool available = QueryServiceState(kServiceName).state == ServiceState::Running &&
                         HasInteractiveSession();
  // 状态行的文案只有这一个出处：开关关着 / 开着但还没学 / 学好了。
  if (!credential.enabled) {
    detail = "自动解锁已关闭";
  } else if (credential.learned) {
    detail = "自动解锁已开启（已学习）";
  } else {
    detail = "自动解锁已开启（待学习：下一次远程解锁成功后自动记住）";
  }
  if (json) {
    // stale 只读旁路标记：它是宿主「连续失败用满」的事实投影，不是凭据格式的一部分。
    std::printf("%s",
                AutoUnlockStatusJson(credential, available, detail, AutoUnlockMarkedStale()).c_str());
  } else {
    std::printf("auto_unlock enabled=%d learned=%d available=%d reason=%s\n",
                credential.enabled ? 1 : 0, credential.learned ? 1 : 0, available ? 1 : 0,
                detail.c_str());
  }
  return 0;
}

// 清除已学密码（`auto-unlock forget`）：删凭据 + stale 标记。
//
// 为什么这条不能只靠「关掉开关」：开关关掉只置 enabled 位、密文保留（重开不要求重学），
// 而改过 Windows 口令之后**旧密文还留在那儿**、learned 闸门永久关闭，唯一补救就是删文件。
// 删除之后如实回一行状态（enabled/learned 都是 false）：界面据此显示「已关闭、下次手动
// 解锁成功后重新学习」，而不是继续写「已学习」。
int AutoUnlockForget(bool json) {
  using namespace nycdesk;
  using namespace nycdesk::unlock;
  std::string detail;
  const Status status = ForgetStoredAutoUnlock(&detail);
  const bool available = QueryServiceState(kServiceName).state == ServiceState::Running &&
                         HasInteractiveSession();
  if (!IsOk(status)) {
    // 删除失败绝不能冒充成功：删凭据是「旧密文不许再喂给账户锁定策略」的唯一手段，
    // 报成功会让设置页显示「已关闭」并把「清除已学密码」按钮藏起来，而旧密文还在盘上、
    // 每次锁屏照旧撞一次。回包里报**盘上此刻的真实状态**（不是构造的空凭据），
    // 这样界面即使只看 JSON 也不会把它画成「已清除」。
    AutoUnlockCredential stored;
    std::string ignored;
    (void)LoadAutoUnlockCredential(DefaultAutoUnlockPath(), &stored, &ignored);
    if (json) {
      std::printf("%s",
                  AutoUnlockStatusJson(stored, available, detail, AutoUnlockMarkedStale()).c_str());
    } else {
      std::fprintf(stderr, "清除已学密码失败：%s\n", detail.c_str());
    }
    return 5;
  }
  AutoUnlockCredential cleared;  // 文件已删：enabled / learned 都是事实上的 false。
  if (json) {
    std::printf("%s", AutoUnlockStatusJson(cleared, available, detail, false).c_str());
  } else {
    std::printf("auto_unlock forget ok=1 enabled=0 learned=0 available=%d reason=%s\n",
                available ? 1 : 0, detail.c_str());
  }
  return 0;
}

int ExitCodeFor(const nycdesk::unlock::ClientResult& result) {
  using nycdesk::unlock::ClientOutcome;
  switch (result.outcome) {
    case ClientOutcome::Ok:
      return 0;
    case ClientOutcome::ServiceUnavailable:
      return 3;
    case ClientOutcome::AuthenticationFailed:
      return 4;
    case ClientOutcome::Rejected:
      return 5;
    case ClientOutcome::BadResponse:
      return 6;
    case ClientOutcome::TransportError:
      return 3;
  }
  return 6;
}

const char* OutcomeName(nycdesk::unlock::ClientOutcome outcome) {
  using nycdesk::unlock::ClientOutcome;
  switch (outcome) {
    case ClientOutcome::Ok:
      return "ok";
    case ClientOutcome::ServiceUnavailable:
      return "service_unavailable";
    case ClientOutcome::AuthenticationFailed:
      return "auth_failed";
    case ClientOutcome::Rejected:
      return "rejected";
    case ClientOutcome::BadResponse:
      return "bad_response";
    case ClientOutcome::TransportError:
      return "transport_error";
  }
  return "unknown";
}

}  // namespace

int main(int argc, char** argv) {
  using namespace nycdesk::unlock;

  const ControlRequest request = ParseControlArgs(argc, argv, false);
  if (request.command == ControlCommand::Help) {
    std::printf("%s", ClientUsage().c_str());
    return 0;
  }
  if (request.command == ControlCommand::Invalid) {
    std::fprintf(stderr, "%s\n\n%s", request.error.c_str(), ClientUsage().c_str());
    return 2;
  }

  const int session_id = request.session_id >= 0 ? request.session_id : CurrentProcessSession();
  if (session_id < 0) {
    std::fprintf(stderr, "取不到当前会话号，请用 --session 指定\n");
    return 2;
  }
  const std::string key_path =
      request.key_path.empty() ? KeyPathForSession(session_id) : request.key_path;
  if (request.command == ControlCommand::Keygen) {
    if (key_path.empty()) {
      std::fprintf(stderr, "找不到会话密钥目录（环境变量 ProgramData 未设置）\n");
      return 3;
    }
    HmacKey created;
    const nycdesk::Status status = CreateSessionKey(key_path, &created);
    if (status != nycdesk::Status::Ok) {
      std::fprintf(stderr, "生成会话密钥失败（%s）：%s\n", nycdesk::StatusName(status),
                   key_path.c_str());
      return 1;
    }
    std::printf("session=%d key_written=%s\n", session_id, key_path.c_str());
    return 0;
  }
  // 开关这两条只问 SCM，与管道、会话密钥无关：服务**停着**的时候也要能查、能拉起，
  // 那正是这个开关存在的理由。放在读密钥之前处理，否则「服务没装/没密钥」会挡在最前面，
  // 用户看到的是「读不到会话密钥」而不是「服务已停止」。
  if (request.command == ControlCommand::Status) {
    return PrintServiceStatus(false, request.json);
  }
  if (request.command == ControlCommand::ServicePower) {
    return ApplyServicePower(request.service_enabled, request.json);
  }
  if (request.command == ControlCommand::AutoUnlockStatus) {
    return AutoUnlockCommand(request.json, /*apply=*/false, false);
  }
  if (request.command == ControlCommand::AutoUnlockForget) {
    return AutoUnlockForget(request.json);
  }
  if (request.command == ControlCommand::AutoUnlockOn ||
      request.command == ControlCommand::AutoUnlockOff) {
    return AutoUnlockCommand(request.json, /*apply=*/true, request.command == ControlCommand::AutoUnlockOn);
  }
  if (key_path.empty()) {
    std::fprintf(stderr, "找不到会话密钥目录（环境变量 ProgramData 未设置）\n");
    return 3;
  }
  HmacKey key;
  const nycdesk::Status loaded = LoadSessionKey(key_path, &key);
  if (loaded != nycdesk::Status::Ok) {
    std::fprintf(stderr, "读不到会话密钥（%s）：%s\n宿主进程还没为本会话生成密钥？\n",
                 nycdesk::StatusName(loaded), key_path.c_str());
    return 3;
  }

  std::unique_ptr<PipeTransport> transport = CreateNamedPipeTransport(session_id);
  UnlockClient client(transport.get(), key);
  ClientResult result;
  switch (request.command) {
    case ControlCommand::Ping:
      result = client.Ping();
      break;
    case ControlCommand::Key:
      result = client.InjectKey(request.key);
      break;
    case ControlCommand::Mouse:
      result = client.InjectMouse(request.mouse);
      break;
    default:
      std::fprintf(stderr, "这个命令属于服务进程，不属于 ctl\n\n%s", ClientUsage().c_str());
      return 2;
  }
  std::printf("session=%d outcome=%s ack=%d detail=%s\n", session_id, OutcomeName(result.outcome),
              static_cast<int>(result.ack), result.detail.c_str());
  return ExitCodeFor(result);
}
