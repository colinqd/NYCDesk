#ifndef RUNNER_RUNNER_LOG_H_
#define RUNNER_RUNNER_LOG_H_

#include <cstdio>
#include <string>

#include <windows.h>

// runner 侧唯一的日志出口（NYCD-243 的提示条、NYCD-262 的首帧自证都走这里）。
//
// 为什么两路都写：stderr 是用户/支持能直接重定向带走的那一份（`app-err.log`）；
// OutputDebugString 是调试器和 DebugView 能看的那一份。只写 stderr 时，用户从任务栏
// 双击启动就什么都留不下；只写 OutputDebugString 时，命令行跑起来的日志抓不到。
//
// 为什么统一成 ASCII：stderr 在中文控制台上按 CP936 解码，UTF-8 写进去就是乱码，
// 而这些行的价值就在「原样贴给别人看」。面向用户的中文走宽字符 GUI。
inline void LogRunnerLine(const std::string& line) {
  std::fprintf(stderr, "%s\n", line.c_str());
  ::OutputDebugStringA((line + "\n").c_str());
}

#endif  // RUNNER_RUNNER_LOG_H_
