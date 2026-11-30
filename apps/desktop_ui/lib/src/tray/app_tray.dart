// 托盘：被控状态的常驻可见指示 + 最小化的落点 + 退出。
//
// 托盘图标本身就是「现在是不是能被别人操作」的最外层指示：未授权是灰盾，
// 等待/被控是红点。窗口可以最小化到托盘，但被控指示不会跟着一起消失。

import 'dart:async';
import 'dart:ui' show Size;

import 'package:flutter/foundation.dart';
import 'package:tray_manager/tray_manager.dart';
import 'package:window_manager/window_manager.dart';

import '../controlled/autostart.dart';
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
  void Function()? onOpenSettings,
  required void Function() onAllow,
  required void Function() onDeny,
  required void Function() onQuit,
  bool? autostartEnabled,
  void Function()? onToggleAutostart,
}) {
  final bool active = phase == ControlledPhase.waiting || phase == ControlledPhase.controlling;
  return <MenuItem>[
    MenuItem(key: 'show', label: '显示主页面', onClick: (_) => onShow()),
    if (onOpenSettings != null)
      MenuItem(key: 'settings', label: '设置', onClick: (_) => onOpenSettings()),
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
    if (autostartEnabled != null && onToggleAutostart != null)
      MenuItem(
        key: 'autostart',
        label: autostartEnabled ? '开机自启：已开启' : '开机自启：未开启',
        onClick: (_) => onToggleAutostart(),
      ),
    MenuItem.separator(),
    // 两个"离开"必须写清区别：关上窗口仍然在托盘里被控，退出才真的停了服务。
    MenuItem(key: 'quit', label: '退出 NYCDesk（停止被控）', onClick: (_) => onQuit()),
  ];
}

String _stateLabel(ControlledPhase phase) => '当前状态：${controlledPhaseLabel(phase)}';


class AppTrayController with TrayListener, WindowListener {
  AppTrayController({
    required this.session,
    this.openControlledPage,
    this.openSettingsPage,
    this.autostart,
    this.onCloseRequested,
    this.onFirstMinimize,
  });

  final ControlledSessionController session;

  /// 「允许被控…」菜单项把窗口叫回来并跳到被控页：授权只在本机用户看着它的时候发生。
  final void Function()? openControlledPage;

  /// 菜单「设置」：把窗口叫回来并切到设置页。
  final void Function()? openSettingsPage;

  /// 托盘里的「开机自启」开关。null = 托盘不显示这一项（测试/非 Windows）。
  final AutostartController? autostart;

  /// 点窗口关闭按钮时先问一句（首次）：关闭＝最小化到托盘，不是退出。
  ///
  /// null = 直接隐藏（测试/非 Windows）。壳负责弹提示、记"不再提示"，托盘只管转发。
  final Future<void> Function()? onCloseRequested;

  /// 第一次最小化到托盘时的系统通知（壳提供，失败不影响最小化）。
  final Future<void> Function()? onFirstMinimize;

  /// 通知只发一次：用户要的是一条"它去哪了"的提示，不是每次最小化都弹。
  bool _minimizeNotified = false;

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
    final AutostartController? autostart = this.autostart;
    AutostartStatus? autostartStatus;
    if (autostart != null) {
      try {
        autostartStatus = await autostart.query();
      } catch (error) {
        debugPrint('自启查询失败：$error');
      }
    }
    try {
      await trayManager.setIcon(active ? kTrayIconControlled : kTrayIconIdle);
      await trayManager.setToolTip(_toolTip());
      await trayManager.setContextMenu(Menu(
        items: controlledTrayMenuItems(
          session.phase,
          onShow: () => unawaited(_showWindow()),
          onOpenSettings: openSettingsPage == null
              ? null
              : () {
                  unawaited(_showWindow());
                  openSettingsPage!();
                },
          onAllow: () {
            unawaited(_showWindow());
            openControlledPage?.call();
          },
          onDeny: () => unawaited(session.deny()),
          onQuit: () => unawaited(quit()),
          autostartEnabled: autostartStatus?.enabled,
          onToggleAutostart: autostart == null
              ? null
              : () => unawaited(_toggleAutostart(autostart, autostartStatus?.enabled ?? false)),
        ),
      ));
    } catch (error) {
      debugPrint('tray 同步失败：$error');
    }
  }

  /// 悬停就能看到的状态：谁连着、配对码是多少、画面多少帧。
  ///
  /// 为什么把配对码放进 tooltip：用户要把它念给/贴给对方，而窗口可能躲在托盘里；
  /// 让他先「显示主窗口」再看一眼，等于把一步操作变成三步。
  String _toolTip() {
    final StringBuffer buffer = StringBuffer();
    switch (session.phase) {
      case ControlledPhase.idle:
        buffer.write('NYCDesk · 未启动（本机不监听端口）');
      case ControlledPhase.starting:
        buffer.write('NYCDesk · 注册中…');
      case ControlledPhase.waiting:
        buffer.write('NYCDesk · 在线（等待连接）');
      case ControlledPhase.controlling:
        buffer.write('NYCDesk · 正在被控制');
      case ControlledPhase.stopping:
        buffer.write('NYCDesk · 正在断开…');
      case ControlledPhase.failed:
        buffer.write('NYCDesk · 被控未启动');
    }
    final String? code = session.pairCode;
    if (code != null) {
      buffer.write(' · 配对码 $code');
    }
    if (session.isBeingControlled) {
      buffer.write(' · 对端 ${session.peerName ?? '未知设备'}');
      final double? fps = session.framesPerSecond;
      if (fps != null) {
        buffer.write(' · ${fps.toStringAsFixed(0)} fps');
      }
    }
    return buffer.toString();
  }

  /// 托盘里切换自启：开→关、关→开，结果下一次同步托盘时如实显示。
  Future<void> _toggleAutostart(AutostartController controller, bool enabled) async {
    final AutostartStatus status = enabled ? await controller.disable() : await controller.enable();
    debugPrint('[nycdesk] 开机自启：${status.owner.label}');
    await _syncTray();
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
  void onWindowMinimize() {
    final Future<void> Function()? notify = onFirstMinimize;
    if (notify == null || _minimizeNotified) {
      return;
    }
    _minimizeNotified = true;
    unawaited(notify());
  }

  @override
  void onWindowClose() {
    if (_quitting) {
      return;
    }
    final Future<void> Function()? ask = onCloseRequested;
    if (ask != null) {
      unawaited(ask());
      return;
    }
    unawaited(windowManager.hide());
  }

  /// 托盘图标**双击**＝显示主页面（Windows 的常规预期）；右键才出菜单。
  ///
  /// 插件只给 mouseUp/mouseDown，不区分双击，所以自己按时间窗判定：
  /// 两次抬起在 [kDoubleClickWindow] 内算双击。单击不做任何事——托盘图标是常驻指示，
  /// 点一下就弹出窗口会让"只想看一眼状态"变成打断手上的活。
  static const Duration kDoubleClickWindow = Duration(milliseconds: 400);
  DateTime? _lastTrayClick;

  @override
  void onTrayIconMouseUp() {
    final DateTime now = DateTime.now();
    final DateTime? last = _lastTrayClick;
    _lastTrayClick = now;
    if (last != null && now.difference(last) <= kDoubleClickWindow) {
      unawaited(_showWindow());
    }
  }

  @override
  void onTrayMenuItemClick(MenuItem menuItem) {
    // 菜单回调已经挂在 MenuItem.onClick 上；这里什么都不做，避免同一次点击跑两遍。
  }
}
