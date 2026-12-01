// 宿主认证闸门（2026-12-01，NYCD-82）。
//
// 事故形态：`HostConfig::require_code` 为空时，host_runner 整段跳过 SRP 并照常跑业务消息，
// 于是"忘了带 --require-code"与"故意不认证"在代码里是同一条路径。这条用例钉住新口径：
// **空码不再是可用的默认值**——要么给码，要么显式 allow_unauthenticated，否则拒绝启动。
//
// 为什么归在平台工程而不是 MinGW 侧（与 session_recovery_test 同一个理由）：RunHost 要
// 真的 OpenListener，而 accept 循环依赖的 Socket/TLS 实现只在平台工程里链接。只测
// `main.cpp` 的参数解析是不够的——FFI、peer、单测夹具这些不经过壳的入口都直接调 RunHost，
// 壳上做检查只会让它们继续静默开一个不认证的监听，而测试全绿。
//
// 安全性：三个用例都不接受任何真实连接（stop_requested 预先置真，accept 循环第一拍就返回），
// 也不注入输入（echo_only）。跑它不会在这台机器上开一个可连的会话。

#include <atomic>
#include <cstdio>

#include "nycdesk/session/host_runner.hpp"

namespace {

int failures = 0;
int checks = 0;

void Expect(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}

void ExpectStatus(nycdesk::Status actual, nycdesk::Status expected, const char* what) {
  ++checks;
  if (actual != expected) {
    std::printf("FAIL %s: 期望 %s，实际 %s\n", what, nycdesk::StatusName(expected),
                nycdesk::StatusName(actual));
    ++failures;
  }
}

// 停止位预先置真：RunHost 打开监听后的第一拍就按"外部要求停"返回 Ok。
// 这样用例既不阻塞，也不依赖任何真实连接——它只回答"这条配置能不能启动"。
nycdesk::session::HostConfig StoppingConfig() {
  static std::atomic<bool> stop{true};
  nycdesk::session::HostConfig config;
  config.print_port = false;
  config.echo_only = true;
  config.stop_requested = &stop;
  return config;
}

}  // namespace

int main() {
  using nycdesk::Status;
  using nycdesk::session::HostAuthConfigured;
  using nycdesk::session::HostConfig;
  using nycdesk::session::RunHost;

  {
    HostConfig config = StoppingConfig();
    Expect(!HostAuthConfigured(config), "空码 + 未显式允许 → HostAuthConfigured 必须为 false");
    // InvalidArgument 而不是 IoError/Timeout：这是"配置缺失"，重试一万次也不会变对。
    ExpectStatus(RunHost(config), Status::InvalidArgument, "空码 + 未显式允许 → 拒绝启动");
  }

  {
    HostConfig config = StoppingConfig();
    config.allow_unauthenticated = true;
    Expect(HostAuthConfigured(config), "显式 allow_unauthenticated → HostAuthConfigured 必须为 true");
    ExpectStatus(RunHost(config), Status::Ok, "显式 allow_unauthenticated → 允许启动");
  }

  {
    HostConfig config = StoppingConfig();
    config.require_code = "310002";
    Expect(HostAuthConfigured(config), "有配对码 → HostAuthConfigured 必须为 true");
    // 有码就必须能启动：那道闸挡住的是"空码 + 没声明"，不是"所有没声明 allow 的配置"。
    ExpectStatus(RunHost(config), Status::Ok, "有配对码 → 允许启动（SRP 路径不退化）");
  }

  std::printf("HOST_AUTH checks=%d failures=%d\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
