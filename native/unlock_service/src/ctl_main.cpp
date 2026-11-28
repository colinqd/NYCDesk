// 宿主侧客户端 CLI：与宿主将来要用的 UnlockClient 是**同一份实现**。
//
// 存在的理由：阶段 1 要能「不经过锁屏、不动产品主路径」地验证 宿主 → 服务 → 活动桌面注入
// 这条链路。用 CLI 打同样的帧，等于把要接进宿主的那个类先当产品用一遍；同时也让
// 「服务装没装、密钥对不对、桌面能不能注入」三件事各自有独立的退出码，脚本可以判定。

#include <cstdio>
#include <string>

#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/service_state.hpp"

namespace nycdesk {
namespace unlock {

// JSON 字符串值里只需要挡掉引号、反斜杠与控制字符：detail 是我们自己的文案，
// 但它是**对端管道回包的一部分**，照样按不可信输入处理。
std::string JsonSafe(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const unsigned char byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (byte < 0x20) {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace unlock
}  // namespace nycdesk

namespace {

// 「可用」= 服务在跑 + 有交互会话。两个维度分开报：服务在跑但没人登录时，客户端要显示
// 「已开启（当前无人登录）」，而不是把可用性混进开关值里。
bool HasInteractiveSession() { return nycdesk::unlock::ActiveConsoleSession() >= 0; }

// 单行 JSON：桌面端（Dart）只读一行，不解析人类文案。**不含**管道名、密钥、会话号。
void PrintServiceJson(const nycdesk::unlock::ServiceStatusInfo& info, bool reachable) {
  const bool available = reachable && HasInteractiveSession();
  std::printf("{\"service\":\"%s\",\"running\":%s,\"available\":%s,\"reason\":\"%s\"}\n",
              reachable ? "running" : "unreachable",
              info.state == nycdesk::unlock::ServiceState::Running ? "true" : "false",
              available ? "true" : "false",
              nycdesk::unlock::JsonSafe(info.reason).c_str());
}

int PrintServiceStatus(bool, bool json) {
  const nycdesk::unlock::ServiceStatusInfo info =
      nycdesk::unlock::QueryServiceState(nycdesk::unlock::kServiceName);
  const bool running = info.state == nycdesk::unlock::ServiceState::Running;
  if (json) {
    PrintServiceJson(info, running);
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
    PrintServiceJson(info, IsOk(status));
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
