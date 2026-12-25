// 主窗口这一侧：怎么把「文件管理」开成一扇**真的** OS 顶层窗口。
//
// 为什么不再用 `Navigator.push` 冒充窗口：用户 2026-12-15 的原话是「点文件不是独立
// 窗口」。路由 + 遮罩 + 自绘标题栏在画面里看着像窗口，但它在任务栏里没有自己的一格、
// 不能拖到另一块屏、不能被 Alt+Tab 单独切到 —— 而「一边等传输、一边看远端画面」
// 正是当初要独立窗口的理由，所以这几条恰恰是必须真的。
//
// 所以承载方式是 `desktop_multi_window`：另起一个 Flutter 引擎 + 一个原生 Win32
// 顶层窗口，只装文件管理界面。会话、DLL、事件流全部留在主引擎里，两个引擎之间只有
// 一条方法通道（见 file_proxy.dart）—— 一个 DLL 实例、一份会话，绝不复制第二份。
//
// 生命周期（每一条都对应一个会出问题的场景）：
//   * 重复点「文件」：不重复开窗，把已有那扇抬起来（否则用户会开出七扇一模一样的窗）；
//   * 子窗口被系统关掉：句柄作废，下次点击重新开（不缓存一个死句柄）；
//   * 主窗口关闭/收起：连带关掉子窗口（否则「关掉程序」之后桌面上还留着一扇翻不了目录的窗）；
//   * 几何：存进设置文件，重开时恢复，越界/换屏时夹回工作区（window_geometry.dart）。

import 'dart:async';
import 'dart:convert';

import 'package:desktop_multi_window/desktop_multi_window.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/painting.dart' show Offset, Rect;
import 'package:flutter/services.dart' show MethodCall;
import 'package:screen_retriever/screen_retriever.dart';

import '../settings/desktop_settings.dart';
import 'file_manager_binding.dart';
import 'file_proxy.dart';
import 'window_geometry.dart';

/// 「打开文件管理窗口」这一步的注入点。
///
/// 单独抽一个接口的理由与 `RemoteFilesBinding` 一样：widget 层不能直接依赖
/// `desktop_multi_window`（插件要在真实引擎里才答话），否则会话页的 widget 测试
/// 会为了点一下「文件」而需要起第二个 Flutter 引擎。
abstract class FileManagerWindowLauncher {
  /// 打开（或聚焦）文件管理窗口。[remote] 是被控端那一侧手边可用的通道。
  Future<void> open(RemoteFilesBinding? remote);

  /// 主窗口要关了：把所有文件管理窗口收掉。
  Future<void> closeAll();
}

/// 生产实现：`desktop_multi_window` 的子窗口。
class OsFileManagerWindowLauncher implements FileManagerWindowLauncher {
  OsFileManagerWindowLauncher({required this.settings, this.workAreaProvider});

  /// 几何存在哪：与技术偏好同一份设置文件（见 `DesktopSettings.fileManagerWindowFrame`）。
  final SettingsStore settings;

  /// 屏幕工作区。null = 问 `screen_retriever`；测试注入一个固定矩形。
  final Future<Rect> Function()? workAreaProvider;

  /// 进程内唯一的那一份。main() 装配之后由会话页兜底取用。
  static OsFileManagerWindowLauncher? instance;

  WindowController? _window;
  RemoteFilesBinding? _remote;
  bool _handlerRegistered = false;
  late final FileProxyHost _proxy = FileProxyHost(
    binding: () => _remote,
    sendProgress: (int windowId, String method, Object? arguments) {
      // 子窗口可能已经被用户关掉：进度推不到不是错误，不该把主窗口的传输带崩。
      unawaited(DesktopMultiWindow.invokeMethod(windowId, method, arguments)
          .then<void>((_) {}, onError: (Object _) {}));
    },
  );

  @override
  Future<void> open(RemoteFilesBinding? remote) async {
    _remote = remote;
    _ensureHandler();

    final WindowController? existing = _window;
    if (existing != null) {
      try {
        // 子窗口把它自己 show + focus：`show()` 只保证显示，不保证拿到焦点
        // （Win32 的 SetForegroundWindow 有限制，所以由窗口自己那一边试）。
        await DesktopMultiWindow.invokeMethod(existing.windowId, kFileProxyFocus);
        return;
      } on Object catch (error) {
        // 窗口已经不在了（任务管理器结束、崩溃、用户从系统菜单关掉）。
        // 这里**不能**继续用这个句柄：桌面上什么都不会出现，而用户以为程序卡了。
        debugPrint('[nycdesk] file window handle stale: $error');
        _window = null;
      }
    }

    final WindowFrame frame = await _restoreFrame();
    final WindowController created = await DesktopMultiWindow.createWindow(
      jsonEncode(<String, Object?>{'frame': encodeWindowFrame(frame)}),
    );
    _window = created;
    // 子窗口自己恢复几何之后再 show（否则会先弹在一块默认位置上、再跳到上次的位置）。
    // 但引擎起不来时不能什么都不出现：兜一个 2 秒的 show —— 已经显示时它是空操作。
    unawaited(Future<void>.delayed(const Duration(seconds: 2), () async {
      if (!identical(_window, created)) {
        return;
      }
      try {
        await created.show();
      } on Object catch (error) {
        debugPrint('[nycdesk] file window fallback show failed: $error');
      }
    }));
  }

  @override
  Future<void> closeAll() async {
    final WindowController? window = _window;
    _window = null;
    if (window == null) {
      return;
    }
    try {
      await DesktopMultiWindow.invokeMethod(window.windowId, kFileProxyCloseRequest);
    } on Object catch (error) {
      debugPrint('[nycdesk] file window close request failed: $error');
    }
  }

  /// 主引擎里只注册这一次：窗口方法通道是按引擎注册的，注册两次等于把第一条顶掉。
  void _ensureHandler() {
    if (_handlerRegistered) {
      return;
    }
    DesktopMultiWindow.setMethodHandler(_handleWindowCall);
    _handlerRegistered = true;
  }

  /// 子窗口发来的三件事：几何、已关闭、以及全部文件请求（转给代理）。
  Future<Object?> _handleWindowCall(MethodCall call, int fromWindowId) async {
    final int? expectedWindowId = _window?.windowId;
    if (expectedWindowId == null || fromWindowId != expectedWindowId) {
      return <String, Object?>{
        'ok': false,
        'code': 'IPC_UNAUTHORIZED',
        'message': '未授权的文件管理窗口调用',
      };
    }
    switch (call.method) {
      case kFileProxyGeometry:
        await _persistFrame(call.arguments);
        return null;
      case kFileProxyClosed:
        // 子窗口自己关掉了：丢掉句柄，用户下次点「文件」重新开一扇新的。
        _window = null;
        return null;
      default:
        return _proxy.handle(call, fromWindowId: fromWindowId);
    }
  }

  Future<void> _persistFrame(Object? raw) async {
    final WindowFrame? frame = decodeWindowFrame(raw);
    if (frame == null) {
      return;
    }
    final DesktopSettings current = settings.current ?? const DesktopSettings();
    await settings.save(current.copyWith(fileManagerWindowFrame: encodeWindowFrame(frame)));
  }

  Future<WindowFrame> _restoreFrame() async {
    final WindowFrame? saved =
        decodeWindowFrame((settings.current ?? const DesktopSettings()).fileManagerWindowFrame);
    final Rect area = await _workArea(saved);
    // 存下来的矩形可能是「副屏已拔掉」的位置：夹一次再交出去，否则用户点「文件」
    // 之后桌面上什么都不出现（窗口在屏幕外，任务栏那一格也点不到）。
    return saved == null ? defaultWindowFrame(area) : clampWindowFrame(saved, workArea: area);
  }

  Future<Rect> _workArea(WindowFrame? saved) async {
    final Future<Rect> Function()? provider = workAreaProvider;
    if (provider != null) {
      return provider();
    }
    try {
      final List<Display> displays = await screenRetriever.getAllDisplays();
      final List<Rect> areas = displays.map((Display display) {
        final Offset origin = display.visiblePosition ?? Offset.zero;
        return origin & (display.visibleSize ?? display.size);
      }).toList(growable: false);
      final Display primary = await screenRetriever.getPrimaryDisplay();
      final Offset origin = primary.visiblePosition ?? Offset.zero;
      final Rect primaryArea = origin & (primary.visibleSize ?? primary.size);
      return workAreaForSavedFrame(saved, areas, primaryArea);
    } on Object catch (error) {
      // 问不到屏幕就按「1280×800 可用」摆：把窗口开到左上角，总比抛异常开不出来强。
      debugPrint('[nycdesk] screen work area unavailable: $error');
      return const Rect.fromLTWH(0, 0, 1280, 800);
    }
  }
}
