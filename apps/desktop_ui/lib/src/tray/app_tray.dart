// 托盘：被控状态的常驻可见指示 + 最小化的落点 + 退出。
//
// 托盘图标本身就是「现在是不是能被别人操作」的最外层指示：未授权是灰盾，
// 等待/被控是红点。窗口可以最小化到托盘，但被控指示不会跟着一起消失。

import 'dart:async';
import 'dart:ui' show Size;

import 'package:flutter/foundation.dart';
import 'package:tray_manager/tray_manager.dart';
import 'package:window_manager/window_manager.dart';

import '../controlled/controlled_session_controller.dart';

const String kTrayIconIdle = 'assets/tray/tray_idle.ico';
const String kTrayIconControlled = 'assets/tray/tray_controlled.ico';

/// 托盘菜单的纯数据部分：只依赖状态机，不碰任何插件，因此可单测。
///
/// 菜单项与状态一一对应：未被控时可以「允许被控」，被控/等待时可以「断开」，
/// 两件事永远不会同时可点 —— 授权入口只有一个，断开入口也只有一个。
List<MenuItem> controlledTrayMenuItems(
  ControlledPhase phase, {
  required void Function() onShow,
  required void Function() onAllow,
  required void Function() onDeny,
  required void Function() onQuit,
}) {
  final bool active = phase == ControlledPhase.waiting || phase == ControlledPhase.controlling;
  return <MenuItem>[
    MenuItem(key: 'show', label: '显示主窗口', onClick: (_) => onShow()),
    MenuItem.separator(),
    MenuItem(
      key: 'state',
      label: _stateLabel(phase),
      disabled: true,
    ),
    MenuItem(
      key: 'allow',
      label: '允许被控…',
      disabled: active || phase == ControlledPhase.starting || phase == ControlledPhase.stopping,
      onClick: (_) => onAllow(),
    ),
    MenuItem(
      key: 'deny',
      label: '断开被控',
      disabled: !active,
      onClick: (_) => onDeny(),
    ),
    MenuItem.separator(),
    MenuItem(key: 'quit', label: '退出 NYCDesk', onClick: (_) => onQuit()),
  ];
}

String _stateLabel(ControlledPhase phase) {
  switch (phase) {
    case ControlledPhase.idle:
      return '当前状态：未被控';
    case ControlledPhase.starting:
      return '当前状态：正在启动被控';
    case ControlledPhase.waiting:
      return '当前状态：等待连接';
    case ControlledPhase.controlling:
      return '当前状态：正在被控制';
    case ControlledPhase.stopping:
      return '当前状态：正在断开';
    case ControlledPhase.failed:
      return '当前状态：被控未启动';
  }
}

class AppTrayController with TrayListener, WindowListener {
  AppTrayController({
    required this.session,
    this.openControlledPage,
  });

  final ControlledSessionController session;

  /// 「允许被控…」菜单项把窗口叫回来并跳到被控页：授权只在本机用户看着它的时候发生。
  final void Function()? openControlledPage;

  bool _initialized = false;
  bool _quitting = false;
  ControlledPhase? _lastPhase;

  /// 托盘/窗口管理器失败不应让 App 起不来（例如 Linux 上没有 AppIndicator 实现）。
  Future<void> init() async {
    await windowManager.ensureInitialized();
    const WindowOptions options = WindowOptions(
      size: Size(1280, 820),
      minimumSize: Size(900, 600),
      center: true,
      title: 'NYCDesk',
    );
    await windowManager.waitUntilReadyToShow(options, () async {
      await windowManager.show();
      await windowManager.focus();
    });
    // 关窗 = 最小化到托盘；只有菜单里的「退出」才真的退出。
    await windowManager.setPreventClose(true);
    windowManager.addListener(this);
    try {
      trayManager.addListener(this);
      await _syncTray();
      _initialized = true;
    } catch (error) {
      debugPrint('tray 不可用：$error');
    }
    session.addListener(_onSessionChanged);
  }

  void _onSessionChanged() {
    if (session.phase != _lastPhase) {
      unawaited(_syncTray());
    }
  }

  Future<void> _syncTray() async {
    if (!_initialized) {
      _lastPhase = session.phase;
      return;
    }
    _lastPhase = session.phase;
    final bool active = session.isListening || session.phase == ControlledPhase.starting;
    try {
      await trayManager.setIcon(active ? kTrayIconControlled : kTrayIconIdle);
      await trayManager.setToolTip(active ? 'NYCDesk · 本机可被远程控制' : 'NYCDesk · 未被控');
      await trayManager.setContextMenu(Menu(
        items: controlledTrayMenuItems(
          session.phase,
          onShow: () => unawaited(_showWindow()),
          onAllow: () {
            unawaited(_showWindow());
            openControlledPage?.call();
          },
          onDeny: () => unawaited(session.deny()),
          onQuit: () => unawaited(quit()),
        ),
      ));
    } catch (error) {
      debugPrint('tray 同步失败：$error');
    }
  }

  Future<void> _showWindow() async {
    await windowManager.show();
    await windowManager.focus();
  }

  /// 退出前先断开：否则宿主进程会留在后台继续监听，而 GUI 已经不在了。
  Future<void> quit() async {
    if (_quitting) {
      return;
    }
    _quitting = true;
    await session.deny();
    session.removeListener(_onSessionChanged);
    windowManager.removeListener(this);
    try {
      await trayManager.destroy();
    } catch (error) {
      debugPrint('tray 销毁失败：$error');
    }
    await windowManager.destroy();
  }

  @override
  void onWindowClose() {
    if (_quitting) {
      return;
    }
    unawaited(windowManager.hide());
  }

  @override
  void onTrayIconMouseDown() {
    unawaited(_showWindow());
  }

  @override
  void onTrayMenuItemClick(MenuItem menuItem) {
    // 菜单回调已经挂在 MenuItem.onClick 上；这里什么都不做，避免同一次点击跑两遍。
  }
}
