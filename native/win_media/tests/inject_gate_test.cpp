// 注入闸门的 ctest 用例（2026-11-30 事故后定）。
//
// 为什么这份用例**不注入**：它验的正是"没开闸时连发键调用都到不了"。
// `WinInput::Send()` 的第一行就是闸门判断，闸门没开时立刻返回 `Status::NotSupported`，
// 所以下面的每个调用都在 `SendInput` 之前返回 —— 这条用例是"零注入"的，可以随便跑。
//
// 这也是正向对照的正确做法：2026-11-30 我之前用"自己往真实桌面发一个 a、再用全局钩子数
// LLKHF_INJECTED"来当正向对照，那次把字符发进了用户正在打字的窗口（同一天还有第二次、
// 第三次）。真实注入不是可接受的测试手段，比对函数返回值与日志行才是。
//
// 环境里若**已经**开了闸（NYCDESK_ALLOW_INJECT=1），本用例以 77 退出（ctest 记 Skipped）：
// 那种环境下这些调用会真的走到发送路径，绝不能在用户的桌面上跑。宁可少验一次，
// 也不许把"跑测试"变成"往别人窗口里打字"。

#include "win_internal.hpp"

#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

int failures = 0;
int checks = 0;

void expect_not_supported(const char* what, nycdesk::Status status) {
  ++checks;
  if (status != nycdesk::Status::NotSupported) {
    std::printf("FAIL %s: 期望 NotSupported，实际 %s\n", what, nycdesk::StatusName(status));
    ++failures;
  }
}

}  // namespace

int main() {
  // 先自证环境里没有开闸：这一步不是保险，是这条用例能安全跑的前提。
  char buffer[8] = {0};
  const DWORD written = ::GetEnvironmentVariableA("NYCDESK_ALLOW_INJECT", buffer,
                                                 static_cast<DWORD>(sizeof(buffer)));
  if (written == 1 && buffer[0] == '1') {
    std::printf("SKIP: NYCDESK_ALLOW_INJECT=1 已在环境里 —— 这份用例会走到真实发送路径，"
                "拒绝在本桌面执行\n");
    return 77;
  }

  nycdesk::media::win::WinInput input;

  // 键盘扫描码、文本、鼠标三条路径都必须被同一道闸门挡住：
  // 它们全部经过 WinInput::Send()，闸门放在那里就是为了"任何调用方都绕不过去"。
  expect_not_supported("Key(down)", input.Key(0x1E, true, nycdesk::Modifiers{}));
  expect_not_supported("Key(up)", input.Key(0x1E, false, nycdesk::Modifiers{}));
  expect_not_supported("Text", input.Text("a"));
  expect_not_supported("MouseAbsolute", input.MouseAbsolute(nycdesk::NormPoint{0.5f, 0.5f}, 0));
  expect_not_supported("MouseRelative", input.MouseRelative(nycdesk::RelDelta{1, 1}));
  expect_not_supported("MouseButton", input.MouseButton(nycdesk::protocol::MouseButton::Left, true));
  expect_not_supported("MouseWheel", input.MouseWheel(120));

  // 一条"没发出去"的按键不许被记成按下状态：否则 ReleaseAll() 会去抬一个从未按下的键，
  // 而真正的危险形态是反过来 —— 记成按下、ReleaseAll 又失败，本地就卡住一个键。
  ++checks;
  const nycdesk::Status released = input.ReleaseAll();
  if (released != nycdesk::Status::Ok) {
    std::printf("FAIL ReleaseAll: 期望 Ok，实际 %s\n", nycdesk::StatusName(released));
    ++failures;
  }

  std::printf("INJECT_GATE checks=%d failures=%d\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
