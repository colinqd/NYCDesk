// 文件管理窗口（第二个 Flutter 引擎）的入口。
//
// 这个引擎只装文件管理界面：**不建会话、不读会话设置、不加载宿主 DLL**。
// 子引擎里没有 `FfiFileManager`，被控端的读写全部走主窗口的代理通道
// （`file_proxy.dart` 的 `ProxiedRemoteFiles`）。这是刻意的分工 —— 一个 DLL 实例、
// 一份会话，两个引擎各持一份会有两份事件流、两套超时，断线时第一份就永远收不到。
//
// 为什么「第二入口」是这样接进来的：`desktop_multi_window` 的子窗口跑的是同一个
// `main()`，入口参数是 `["multi_window", "<id>", arguments]`。所以真正的分派在
// `main.dart` 的第一行（认这个标记就转到这里），而不是另起一个 `main` ——
// 想换入口就得改插件里的 C++（DartProject 的 entrypoint），那条路要动的平台代码
// 比这里多得多，且与「平台层只放 OS API」的规矩相冲。

import 'dart:async';
import 'dart:convert';

import 'package:desktop_multi_window/desktop_multi_window.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart' show MethodCall;
import 'package:window_manager/window_manager.dart';

import 'src/file_manager/file_manager_controller.dart';
import 'src/file_manager/file_manager_window.dart';
import 'src/file_manager/file_proxy.dart';
import 'src/file_manager/window_geometry.dart';
import 'src/theme/desktop_theme.dart';

/// 子引擎的入口参数第一个元素（`desktop_multi_window` 的约定值）。
const String kFileManagerWindowMarker = 'multi_window';

/// 主窗口的窗口 id（插件里 0 恒表示主窗口）。
const int kMainWindowId = 0;

/// 这一批入口参数是不是「开文件管理窗口」。
bool isFileManagerWindowEntry(List<String> args) =>
    args.isNotEmpty && args.first == kFileManagerWindowMarker;

/// 子窗口入口：建界面、报几何、关窗时收干净。
///
/// [args] 是插件塞进来的 `["multi_window", "<id>", arguments]`。
Future<void> runFileManagerWindow(List<String> args) async {
  final String windowArgument = args.length > 2 ? args[2] : '';
  final ProxiedRemoteFiles remote = ProxiedRemoteFiles(_invokeMain, displayNameValue: '被控端');

  await windowManager.ensureInitialized();
  await windowManager.setPreventClose(true);
  await windowManager.setMinimumSize(kFileManagerMinWindowSize);
  await windowManager.setTitle('文件管理');
  final WindowFrame? frame = decodeWindowFrame(_frameArguments(windowArgument));
  if (frame != null) {
    await windowManager.setBounds(frame.rect);
  }

  // 先问一次「被控端这一侧能不能用」，再建界面：不可用时那一栏直接写原因，
  // 而不是先给一排按钮、等用户按下才知道没有会话。
  await remote.refresh();

  final FileManagerController controller =
      FileManagerController.forDesktop(remote: remote);
  final _WindowLifecycle lifecycle = _WindowLifecycle(controller: controller, remote: remote);
  windowManager.addListener(lifecycle);

  // 主窗口发来的两条命令。窗口方法通道按引擎注册：主窗口注册的是「收文件请求」，
  // 这里注册的是「收抬起/关闭」，两边各收各的，不会互相顶掉。
  DesktopMultiWindow.setMethodHandler((MethodCall call, int fromWindowId) async {
    if (fromWindowId != kMainWindowId) {
      return null;
    }
    switch (call.method) {
      case kFileProxyFocus:
        // 重复点「文件」：把这扇已经存在的窗口抬上来。
        await windowManager.show();
        await windowManager.focus();
        return null;
      case kFileProxyCloseRequest:
        // 主窗口要关了：这里自己收拾完再走，别留在后台当一个「窗口已经没了、
        // 引擎还活着」的孤儿（任务栏会留一格点不动的白框）。
        await lifecycle.shutdown();
        return null;
      case kFileProxyTransferProgress:
        remote.handleTransferProgress(call.arguments);
        return null;
    }
    return null;
  });

  runApp(_FileManagerApp(controller: controller, onClose: lifecycle.shutdown));

  // 几何摆好、界面挂上之后再显示：否则窗口会先弹在系统默认位置上、再跳到上次的位置。
  try {
    await WidgetsBinding.instance.waitUntilFirstFrameRasterized;
  } on Object {
    // 老引擎没有这个 future：直接显示，最多闪一下位置。
  }
  await windowManager.show();
  await windowManager.focus();
  // 第一次落位也报一次：这一扇窗的几何从此有了记录，下次重开是同一个位置。
  await lifecycle.reportGeometry();
}

/// 关掉文件管理子窗口。
///
/// 不能用 `windowManager.destroy()`：它走 `PostQuitMessage(0)`，而子引擎与主窗口共用
/// 主线程的消息循环 —— 关文件管理窗口会把整个应用一起退出（实测 0xc0000005）。
/// 先放开 preventClose 再 close：WM_CLOSE 落到 DefWindowProc → DestroyWindow →
/// desktop_multi_window 在 WM_DESTROY 里销毁子引擎与窗口。
Future<void> closeFileManagerWindow() async {
  await windowManager.setPreventClose(false);
  await windowManager.close();
}

/// 子窗口 → 主窗口的调用（目标的 0 = 主窗口）。
///
/// 失败就让调用方自己接：`ProxiedRemoteFiles` 把失败翻成人话，几何上报那边直接吞掉
/// （存不上位置不该影响用窗口）—— 两处要的处置不同，所以这里不做统一处理。
Future<Object?> _invokeMain(String method, Object? arguments) =>
    DesktopMultiWindow.invokeMethod(kMainWindowId, method, arguments);

/// 入口参数里的几何：`{"frame": [left, top, width, height]}`。坏数据当「没有记录」。
Object? _frameArguments(String arguments) {
  if (arguments.isEmpty) {
    return null;
  }
  try {
    final Object? decoded = jsonDecode(arguments);
    return decoded is Map ? decoded['frame'] : null;
  } on FormatException {
    return null;
  }
}

class _FileManagerApp extends StatefulWidget {
  const _FileManagerApp({required this.controller, required this.onClose});

  final FileManagerController controller;
  final Future<void> Function() onClose;

  @override
  State<_FileManagerApp> createState() => _FileManagerAppState();
}

class _FileManagerAppState extends State<_FileManagerApp> {
  bool _ready = false;

  @override
  void initState() {
    super.initState();
    unawaited(widget.controller.init().whenComplete(() {
      if (mounted) {
        setState(() => _ready = true);
      }
    }));
  }

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      debugShowCheckedModeBanner: false,
      theme: nycDeskLightTheme,
      home: _ready
          ? FileManagerWindow(
              controller: widget.controller,
              framed: false,
              onClose: () => unawaited(widget.onClose()),
            )
          : const Scaffold(body: Center(child: CircularProgressIndicator())),
    );
  }
}

/// 窗口生命周期：几何落盘、关窗收尾。
///
/// 只监听 `onWindowMoved` / `onWindowResized`（拖动/缩放**结束之后**才来），
/// 不用 `onWindowMove` / `onWindowResize`（每一帧都来）—— 后者会让主窗口每帧写一次
/// 设置文件，用户拖动窗口时磁盘 IO 排在 UI 前面。
class _WindowLifecycle extends WindowListener {
  _WindowLifecycle({required this.controller, required this.remote});

  final FileManagerController controller;
  final ProxiedRemoteFiles remote;

  bool _shuttingDown = false;

  @override
  void onWindowMoved() => unawaited(reportGeometry());

  @override
  void onWindowResized() => unawaited(reportGeometry());

  @override
  void onWindowClose() => unawaited(shutdown());

  Future<void> shutdown() async {
    if (_shuttingDown) {
      return;
    }
    _shuttingDown = true;
    // 关之前最后报一次：窗口是在拖动过程中被关掉的，`onWindowMoved` 还没来过。
    await reportGeometry();
    try {
      await _invokeMain(kFileProxyClosed, null);
    } on Object {
      // 主窗口已经在退了：这条消息没人收是正常的，不该挡住关窗。
    }
    controller.dispose();
    remote.dispose();
    await closeFileManagerWindow();
  }

  /// 把当前矩形报给主窗口（由它写进设置文件）。子窗口自己不读设置。
  Future<void> reportGeometry() async {
    try {
      final Rect bounds = await windowManager.getBounds();
      if (bounds.width <= 0 || bounds.height <= 0) {
        return;
      }
      await _invokeMain(
        kFileProxyGeometry,
        encodeWindowFrame(WindowFrame.fromRect(bounds)),
      );
    } on Object catch (error) {
      // 几何存不上不该影响用窗口本身（下一个位置就存上了）。
      debugPrint('[nycdesk] file window geometry not reported: $error');
    }
  }
}
