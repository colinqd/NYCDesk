// 第二个实例的"叫醒"动作：把已经在托盘里的那个窗口拉回前臺，然后自己退出。
//
// 为什么不是静默 exit 0：用户双击 exe，看到的是"什么都没发生"。单实例锁拦住的
// 恰恰是**用户以为程序没启动**的那一次点击，所以拦下来的同时必须把已有窗口叫出来。
//
// 只调 user32 的三个函数（找不到窗口也不能崩）：这里没有插件依赖，
// window_manager 的 hide() 走的就是 ShowWindow，SW_RESTORE 能把隐藏窗口显示出来。

import 'dart:ffi';
import 'dart:io';

import 'package:ffi/ffi.dart';
import 'package:flutter/foundation.dart';

/// 主窗口标题（`windows/runner/main.cpp` 里 `window.Create(L"NYCDesk", ...)` 的同一个串）。
const String kMainWindowTitle = 'NYCDesk';

/// 试着把已有实例的窗口显示并置前。返回是否真的找到了窗口。
bool activateExistingWindow({String title = kMainWindowTitle}) {
  if (!Platform.isWindows) {
    return false;
  }
  try {
    final DynamicLibrary user32 = DynamicLibrary.open('user32.dll');
    final int Function(Pointer<Utf16>, Pointer<Utf16>) findWindow = user32.lookupFunction<
        IntPtr Function(Pointer<Utf16>, Pointer<Utf16>),
        int Function(Pointer<Utf16>, Pointer<Utf16>)>('FindWindowW');
    final int Function(int, int) showWindow = user32
        .lookupFunction<Int32 Function(IntPtr, Int32), int Function(int, int)>('ShowWindow');
    final int Function(int) setForeground = user32
        .lookupFunction<Int32 Function(IntPtr), int Function(int)>('SetForegroundWindow');

    final Pointer<Utf16> className = 'FLUTTER_RUNNER_WIN32_WINDOW'.toNativeUtf16();
    final Pointer<Utf16> windowTitle = title.toNativeUtf16();
    final Pointer<Utf16> nullPtr = nullptr.cast<Utf16>();
    try {
      int handle = findWindow(className, windowTitle);
      if (handle == 0) {
        // 类名变了（换 runner 模板）也不该一声不响：退回到只按标题找。
        handle = findWindow(nullPtr, windowTitle);
      }
      if (handle == 0) {
        debugPrint('[nycdesk] 已有实例在运行，但找不到它的窗口（标题 $title）');
        return false;
      }
      const int swRestore = 9;
      showWindow(handle, swRestore);
      setForeground(handle);
      return true;
    } finally {
      calloc.free(className);
      calloc.free(windowTitle);
    }
  } on Object catch (error) {
    // 叫醒失败不影响"不要起第二个实例"这条更重要的规则：仍然退出。
    debugPrint('[nycdesk] 无法激活已有窗口：$error');
    return false;
  }
}
