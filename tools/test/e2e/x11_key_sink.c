// 验收用的「目标窗口」：一个真实的 X 窗口，只做一件事 —— 把收到的按键事件按行打出来。
//
// 为什么需要它（而不是看 input_stats 或 xterm）：NYCD-21 的教训是"注入计数正常 ≠ 按键到位"。
// 被控端放键时，XTest 把 keyup 交给**当前的输入焦点窗口**；要证明"那个键真的抬起来了"，
// 必须有一个窗口把事件读出来。xterm 不打印事件，xev 又要靠窗口管理器给焦点，所以这里自己
// 建窗口并自己 `XSetInputFocus`（无 WM 时也能确定焦点是谁）。
//
// 只跑在隔离的 X 服务器上（脚本里是 Xvfb :99）。**绝不要**指向用户真实的 DISPLAY：
// 它会抢焦点，而抢焦点正是 2026-11-30 那次"幽灵 a"事故的一半。
//
// 用法：x11_key_sink [窗口名]
// 输出：`ready window=0x…`，随后是 `KeyPress keycode=N` / `KeyRelease keycode=N`，逐行 flush。

#include <X11/Xlib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv) {
  const char* const title = argc > 1 ? argv[1] : "nycdesk-key-sink";
  Display* const display = XOpenDisplay(NULL);
  if (display == NULL) {
    fprintf(stderr, "x11_key_sink: 打不开 DISPLAY=%s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "(空)");
    return 2;
  }
  const Window window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 320, 200, 0,
                                            BlackPixel(display, 0), WhitePixel(display, 0));
  XSelectInput(display, window, KeyPressMask | KeyReleaseMask | StructureNotifyMask | FocusChangeMask);
  XStoreName(display, window, title);
  XMapWindow(display, window);
  // 等窗口真的映射出来再抢焦点：映射前设焦点会被服务器忽略。
  for (;;) {
    XEvent event;
    XNextEvent(display, &event);
    if (event.type == MapNotify) {
      break;
    }
  }
  XSetInputFocus(display, window, RevertToParent, CurrentTime);
  XSync(display, False);
  printf("ready window=0x%lx\n", (unsigned long)window);
  fflush(stdout);

  for (;;) {
    XEvent event;
    XNextEvent(display, &event);
    if (event.type == KeyPress || event.type == KeyRelease) {
      printf("%s keycode=%u\n", event.type == KeyPress ? "KeyPress" : "KeyRelease",
             (unsigned int)event.xkey.keycode);
      fflush(stdout);
    }
  }
}
