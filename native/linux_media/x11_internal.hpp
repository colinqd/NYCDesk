// 所有 X11 头文件的唯一入口，并在包含之后立刻取消会改写项目类型的宏。
//
// 为什么必须有这个文件：X11 的头不是普通头，它们是**宏污染源**，而且撞的正是本项目最核心
// 的两个标识符：
//   * Xlib.h：`#define Status int` —— 一旦生效，`nycdesk::Status` 变成 `nycdesk::int`，
//     平台层所有 `return Status::Ok;` 都编不过（实测报错：「expected primary-expression before 'int'」）；
//   * X.h：`#define None 0L` —— 一旦生效，生成物里的 `MouseButton::None` 被改写成
//     `MouseButton::0L`，编译能过的地方语义已经变了。
//
// 所以顺序是死的：**先**把需要的 X 头全部包含完（它们的函数声明里用裸 `Status`/`Bool`，
// 必须在那之前解析完），**再**取消这两个宏，之后的代码只调用 X 函数、不再引入新的 X 头。
// `True`/`False`/`Bool`/`AllPlanes` 这些是调用 X API 时要用的值，故意保留。
//
// 不 include 本文件的翻译单元不许直接用 X 类型：x11_capture.hpp 与 x11_test_env.hpp
// 都用 Impl 把 X 类型藏起来，正是为了让这两个宏进不了上层翻译单元。

#ifndef NYCDESK_LINUX_MEDIA_X11_INTERNAL_HPP_
#define NYCDESK_LINUX_MEDIA_X11_INTERNAL_HPP_

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>

#undef Status
#undef None

#endif  // NYCDESK_LINUX_MEDIA_X11_INTERNAL_HPP_
