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

namespace {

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
