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

#include "check.hpp"
#include "nycdesk/session/host_runner.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::HostAuthConfigured;
using nycdesk::session::HostConfig;
using nycdesk::session::RunHost;

// 停止位预先置真：RunHost 打开监听后的第一拍就按"外部要求停"返回 Ok。
// 这样用例既不阻塞，也不依赖任何真实连接——它只回答"这条配置能不能启动"。
HostConfig StoppingConfig() {
  static std::atomic<bool> stop{true};
  HostConfig config;
  config.print_port = false;
  config.echo_only = true;
  config.stop_requested = &stop;
  return config;
}

}  // namespace

int main() {
  {
    HostConfig config = StoppingConfig();
    CHECK(!HostAuthConfigured(config));
    // InvalidArgument 而不是 IoError/Timeout：这是"配置缺失"，重试一万次也不会变对。
    CHECK(RunHost(config) == Status::InvalidArgument);
  }

  {
    HostConfig config = StoppingConfig();
    config.allow_unauthenticated = true;
    CHECK(HostAuthConfigured(config));
    CHECK(RunHost(config) == Status::Ok);
  }

  {
    HostConfig config = StoppingConfig();
    config.require_code = "310002";
    CHECK(HostAuthConfigured(config));
    // 有码就必须能启动：那道闸挡住的是"空码 + 没声明"，不是"所有没声明 allow 的配置"。
    CHECK(RunHost(config) == Status::Ok);
  }

  return nycdesk::test_support::Finish("host_auth");
}
