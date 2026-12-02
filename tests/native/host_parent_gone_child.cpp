// 验收用的**独立宿主进程**：真的取单实例锁、真的写实例记录、真的跑 RunHost。
//
// 为什么不让用例在测试进程里跑 RunHost：要断言的第一个事实是"宿主 **exit 0**"。
// 强杀（TerminateProcess / Job 的 KILL_ON_JOB_CLOSE）拿不到这个码，进程内跑就更拿不到——
// 而那正是本交付与"强杀"的分水岭（强杀会留下按下的键、留下记录让下一任只能 adopted）。
//
// 为什么它不是 `nycdesk_host.exe`：产品宿主的平台层（WGC/DXGI 捕获、SendInput 注入）只在
// MSVC 工程里链接得到，而这条验收必须在 MinGW 侧也跑（两侧 ctest 都要有它）。这里编的是
// **同一份 common 会话层**：RunHost、SRP、通道、InputPipeline、HostInstance、ParentLifetime
// 全是真的，只有"注入这一跳到 OS"换成了记录型后端（见 tests/support/recording_input_backend.hpp）。
// 也就是说：这条用例证明的是"收工路径把每个按下的键抬到了平台边界"，**不**证明
// "SendInput 落到了用户桌面的某个窗口"——后者只能在有窗口的真机上手工验（docs/test-injection-gate.md）。
// 两侧都要跑的理由与 protocol_dispatch 那次事故相同：/W4 与 -Wall 不是一套告警，
// 只在一侧绿，另一侧的行为没人看见。
//
// 用法（只给 tools/test 与 ctest 用，不是产品入口）：
//   host_parent_gone_child --shell-sleep-ms 120000          # 扮演"桌面壳"，被杀的那个父进程
//   host_parent_gone_child --parent-pid P --port N --instance-dir D --identity-dir I 
//                          --require-code C --record F

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "nycdesk/common/status.hpp"
#include "nycdesk/platform/host_instance.hpp"
#include "nycdesk/platform/parent_lifetime.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "recording_input_backend.hpp"


namespace {

struct ChildOptions {
  bool shell_mode{false};
  int shell_sleep_ms{0};
  int parent_pid{0};
  unsigned port{0};
  bool port_given{false};
  std::string instance_dir;
  std::string identity_dir;
  std::string require_code;
  std::string record_path;
};

void Usage() {
  std::printf(
      "host_parent_gone_child --shell-sleep-ms <ms>\n"
      "host_parent_gone_child --parent-pid <pid> --port <n> --instance-dir <dir>"
      " --identity-dir <dir> --require-code <code> --record <file>\n");
}

// 严格解析：拼错的参数在这条通道上等于"验收静默降级"，必须当场失败。
bool Parse(int argc, const char* const* argv, ChildOptions* out) {
  for (int index = 1; index < argc; ++index) {
    const std::string arg = argv[index];
    const bool has_value = index + 1 < argc;
    const auto take = [&index, argv]() { return std::string(argv[++index]); };
    if (arg == "--shell-sleep-ms" && has_value) {
      out->shell_mode = true;
      out->shell_sleep_ms = std::atoi(take().c_str());
      continue;
    }
    if (arg == "--parent-pid" && has_value) {
      out->parent_pid = std::atoi(take().c_str());
      continue;
    }
    if (arg == "--port" && has_value) {
      // 0 = 由内核分配（宿主自己打印真实端口）：验收不该替被测进程猜端口。
      out->port = static_cast<unsigned>(std::strtoul(take().c_str(), nullptr, 10));
      out->port_given = true;
      continue;
    }
    if (arg == "--instance-dir" && has_value) {
      out->instance_dir = take();
      continue;
    }
    if (arg == "--identity-dir" && has_value) {
      out->identity_dir = take();
      continue;
    }
    if (arg == "--require-code" && has_value) {
      out->require_code = take();
      continue;
    }
    if (arg == "--record" && has_value) {
      out->record_path = take();
      continue;
    }
    std::fprintf(stderr, "host_parent_gone_child: 不认识的参数 %s\n", arg.c_str());
    return false;
  }
  return true;
}

int RunShell(const ChildOptions& options) {
  if (options.shell_sleep_ms <= 0) {
    std::fprintf(stderr, "host_parent_gone_child: --shell-sleep-ms 需要正整数\n");
    return 2;
  }
  std::printf("shell_ready pid=alive sleep_ms=%d\n", options.shell_sleep_ms);
  std::fflush(stdout);
  std::this_thread::sleep_for(std::chrono::milliseconds(options.shell_sleep_ms));
  return 0;
}

int RunHostChild(const ChildOptions& options) {
  if (options.instance_dir.empty() || options.identity_dir.empty() || options.require_code.empty() ||
      options.record_path.empty() || !options.port_given) {
    std::fprintf(stderr, "host_parent_gone_child: 宿主模式参数不全\n");
    return 2;
  }

  nycdesk::platform::HostInstanceRequest request;
  // 测试档位（与产品宿主 `--profile test` 同一口径）：独立锁作用域、不碰生产身份。
  // 验收起的宿主必须走这一档 —— 它和用户正在用的被控端共享同一台机器，抢了生产锁
  // 就会把用户那条会话顶掉（CREW 的共享设备规则）。
  request.profile = nycdesk::platform::HostProfile::kTest;
  // 作用域按端口派生，与 native/host/main.cpp 的 test 分支逐字相同：同端口的两台测试台互斥，
  // 不同端口可以并行（按 PID 派生等于"永不冲突"，那是另一种错）。
  request.scope = "test|" + (options.port != 0 ? std::to_string(options.port) : std::string("port0"));
  request.metadata_directory = options.instance_dir;
  request.exe_path = nycdesk::platform::SelfExecutablePath();
  request.port = static_cast<std::uint16_t>(options.port);
  request.args_sha256 = std::string();
  request.parent_pid = options.parent_pid;
  const nycdesk::platform::HostInstanceResult instance =
      nycdesk::platform::AcquireHostInstance(request);
  const char* lock = "unavailable";
  if (instance.kind == nycdesk::platform::HostInstanceResult::Kind::kAcquired) {
    lock = "acquired";
  } else if (instance.kind == nycdesk::platform::HostInstanceResult::Kind::kAdopted) {
    lock = "adopted";
  } else if (instance.kind == nycdesk::platform::HostInstanceResult::Kind::kRefused) {
    lock = "refused";
  }
  std::printf("child_ready lock=%s port=%u self_pid=%d reason=%s\n", lock,
              static_cast<unsigned>(options.port), instance.self_pid, instance.reason.c_str());
  std::fflush(stdout);
  if (instance.kind != nycdesk::platform::HostInstanceResult::Kind::kAcquired &&
      instance.kind != nycdesk::platform::HostInstanceResult::Kind::kAdopted) {
    return 3;  // 与产品宿主同口径：抢不到身份不放行
  }

  nycdesk::test::RecordingInputBackend input(options.record_path);
  if (!input.ok()) {
    // 记录文件打不开 = 这条验收没有证据，直接失败比"什么都没记然后一路绿"好。
    std::fprintf(stderr, "host_parent_gone_child: 打不开记录文件 %s\n", options.record_path.c_str());
    nycdesk::platform::ReleaseHostInstance();
    return 1;
  }

  nycdesk::platform::ParentLifetime parent_lifetime;
  if (!parent_lifetime.Arm(options.parent_pid)) {
    // 产品宿主在同样情况下**降级启动**（少一层保护不等于被控不能用），但验收要的是那条
    // 被验的路径本身，绑不上就没有可断言的对象 —— 这里判失败而不是继续跑。
    std::fprintf(stderr, "host_parent_gone_child: 无法监视父进程 %d\n", options.parent_pid);
    nycdesk::platform::ReleaseHostInstance();
    return 4;
  }

  nycdesk::session::HostConfig config;
  std::snprintf(config.bind_addr, sizeof(config.bind_addr), "127.0.0.1");
  config.port = static_cast<std::uint16_t>(options.port);
  config.print_port = true;
  config.stop_requested = parent_lifetime.stop();
  config.require_code = options.require_code;
  config.input = &input;
  config.echo_only = false;

  const nycdesk::Status status = nycdesk::session::RunHost(config);
  parent_lifetime.Disarm();
  // 与产品宿主同一顺序：先让 RunHost 收工（放键/关通道/session.done），再放锁、删记录。
  const bool parent_gone = parent_lifetime.stop_requested();
  nycdesk::platform::ReleaseHostInstance();
  std::printf("child_exit status=%s parent_gone=%d\n", nycdesk::StatusName(status),
              parent_gone ? 1 : 0);
  std::fflush(stdout);
  return nycdesk::IsOk(status) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  ChildOptions options;
  if (!Parse(argc, argv, &options)) {
    Usage();
    return 2;
  }
  if (options.shell_mode) {
    return RunShell(options);
  }
  return RunHostChild(options);
}
