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
  /// 本机此刻谁在服务（见 [HostServingStatus]）。只影响"状态"那一项：
  /// 外部宿主在服务时菜单不能再写「未启动」。
  HostServingStatus? serving,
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
      label: controlledStateLine(phase, serving: serving),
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
      label: kControlledStopLabel,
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
    // 名字与文字都取自同一份常量（见 kControlledQuitLabel），被控页说的是同一句话。
    MenuItem(key: 'quit', label: kControlledQuitLabel, onClick: (_) => onQuit()),
  ];
}

/// 托盘插件的可注入缝。产品实现只转发给 tray_manager（见 [PluginTraySink]）。
///
/// 为什么要这层：App 关窗＝最小化到托盘、进程继续跑，所以「有没有真的装上图标」
/// 决定用户还能不能找回程序 —— 少了图标就是不可恢复状态。这个事实必须能在
/// 没有 Windows shell 的 CI 里断言，否则顺序写错也一路绿。
abstract class TraySink {
  void addListener(TrayListener listener);

  Future<void> setIcon(String iconPath);

  Future<void> setToolTip(String toolTip);

  Future<void> setContextMenu(Menu menu);

  /// 右键时把菜单弹出来（插件不会自动弹，必须显式调用）。
  Future<void> popUpContextMenu();

  Future<void> destroy();
}

class PluginTraySink implements TraySink {
  const PluginTraySink();

  @override
  void addListener(TrayListener listener) => trayManager.addListener(listener);

  @override
  Future<void> setIcon(String iconPath) => trayManager.setIcon(iconPath);

  @override
  Future<void> setToolTip(String toolTip) => trayManager.setToolTip(toolTip);

  @override
  Future<void> setContextMenu(Menu menu) => trayManager.setContextMenu(menu);

  @override
  Future<void> popUpContextMenu() => trayManager.popUpContextMenu();

  @override
  Future<void> destroy() => trayManager.destroy();
}

/// 窗口侧的可注入缝（建窗、进出托盘、退出）。CI 没有真实窗口，同样要能在测试里断言。
abstract class TrayWindowSink {
  /// 建窗 + 显示 + 拦住关闭按钮（关闭＝隐藏到托盘）。
  Future<void> prepare();

  void addListener(WindowListener listener);

  void removeListener(WindowListener listener);

  Future<void> show();

  /// 最小化（iconic）状态下 `show()` 不会把它拉回来 —— 必须先 restore。
  Future<void> restore();

  Future<void> focus();

  Future<void> hide();

  Future<void> destroy();
}

class PluginWindowSink implements TrayWindowSink {
  const PluginWindowSink();

  @override
  Future<void> prepare() async {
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
    await windowManager.setPreventClose(true);
  }

  @override
  void addListener(WindowListener listener) => windowManager.addListener(listener);

  @override
  void removeListener(WindowListener listener) => windowManager.removeListener(listener);

  @override
  Future<void> show() => windowManager.show();

  @override
  Future<void> restore() => windowManager.restore();

  @override
  Future<void> focus() => windowManager.focus();

  @override
  Future<void> hide() => windowManager.hide();

  @override
  Future<void> destroy() => windowManager.destroy();
}


class AppTrayController with TrayListener, WindowListener {
  AppTrayController({
    required this.session,
    this.openControlledPage,
    this.openSettingsPage,
    this.autostart,
    this.onCloseRequested,
    this.onFirstMinimize,
    this.onTrayUnavailable,
    this.onMissingPairCode,
    TraySink? tray,
    TrayWindowSink? window,
  })  : _tray = tray ?? const PluginTraySink(),
        _window = window ?? const PluginWindowSink();

  final TraySink _tray;
  final TrayWindowSink _window;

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

  /// 托盘里点了「允许被控」但设置里还没有合法配对码：壳负责当面说清。
  ///
  /// 被控页上那行红字只有在窗口回来之后才看得见；用户是从托盘点进来的，
  /// 不说一声他会以为"点了没反应"。
  final Future<void> Function()? onMissingPairCode;

  /// 托盘不可用时关窗会退出程序 —— 退出前用这个告诉用户一声。
  ///
  /// 为什么必须有这句话：用户点的是"关闭窗口"，得到的是"程序没了"。
  /// 不说一声，下一次他会以为程序崩了。
  final Future<void> Function()? onTrayUnavailable;

  /// 通知只发一次：用户要的是一条"它去哪了"的提示，不是每次最小化都弹。
  bool _minimizeNotified = false;

  bool _initialized = false;
  bool _quitting = false;

  bool _trayReady = false;
  bool _trayReadyLogged = false;

  /// 托盘是否**真的**能用：图标装上、菜单也装上，两件都成功才算。
  ///
  /// 只有图标没有菜单时，右键什么都不发生 —— 用户看得见图标却点不开，
  /// 窗口一关就再也回不来。所以这是"能不能把窗口藏起来"的前提，不是装饰信息。
  bool get trayReady => _trayReady;
  ControlledPhase? _lastPhase;

  /// 托盘/窗口管理器失败不应让 App 起不来（例如 Linux 上没有 AppIndicator 实现）。
  Future<void> init() async {
    // 关窗 = 最小化到托盘；只有菜单里的「退出」才真的退出（拦住关闭是 prepare 的活）。
    await _window.prepare();
    _window.addListener(this);
    try {
      _tray.addListener(this);
      // 顺序在这里是语义的一部分：_syncTray 首行 `if (!_initialized) return;`，
      // 标志位晚于它设置，启动那次同步就整条被吞掉 —— setIcon 从没被调用，
      // 闲置态永远没有托盘图标（只有 phase 变化才补上）。而关窗只是隐藏窗口，
      // 于是用户既找不到窗口也找不到图标。
      _initialized = true;
      await _syncTray();
    } catch (error) {
      debugPrint('tray 不可用：$error');
      _setTrayReady(false);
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
    // 三项分开记：图标装上但菜单没装上，等于"看得见点不开"，必须算不可用。
    bool iconOk = false;
    bool menuOk = false;
    try {
      await _tray.setIcon(active ? kTrayIconControlled : kTrayIconIdle);
      iconOk = true;
    } catch (error) {
      debugPrint('tray 装图标失败：$error');
    }
    try {
      await _tray.setToolTip(_toolTip());
    } catch (error) {
      debugPrint('tray 悬停提示失败：$error');
    }
    try {
      await _tray.setContextMenu(Menu(
        items: controlledTrayMenuItems(
          session.phase,
          serving: session.serving,
          onShow: () => unawaited(_showWindow()),
          onOpenSettings: openSettingsPage == null
              ? null
              : () {
                  unawaited(_showWindow());
                  openSettingsPage!();
                },
          onAllow: () => unawaited(_allowFromTray()),
          onDeny: () => unawaited(session.deny()),
          onQuit: () => unawaited(quit()),
          autostartEnabled: autostartStatus?.enabled,
          onToggleAutostart: autostart == null
              ? null
              : () => unawaited(_toggleAutostart(autostart, autostartStatus?.enabled ?? false)),
        ),
      ));
      menuOk = true;
    } catch (error) {
      debugPrint('tray 装菜单失败：$error');
    }
    _setTrayReady(iconOk && menuOk);
  }

  /// 只在状态翻转时打日志：这条日志是「图标在但点不动」时唯一能看出被判成不可用的地方。
  void _setTrayReady(bool ready) {
    if (_trayReady == ready && _trayReadyLogged) {
      return;
    }
    _trayReadyLogged = true;
    _trayReady = ready;
    debugPrint('[nycdesk] 托盘可用=$ready');
  }

  /// 悬停就能看到的状态：谁连着、配对码是多少、画面多少帧。
  ///
  /// 为什么把配对码放进 tooltip：用户要把它念给/贴给对方，而窗口可能躲在托盘里；
  /// 让他先「显示主窗口」再看一眼，等于把一步操作变成三步。
  String _toolTip() {
    final StringBuffer buffer = StringBuffer();
    // 词只从 `controlledPhaseLabel()` 取：这里原来另有一套（「在线（等待连接）」/「正在被控制」），
    // 于是同一时刻托盘 tooltip、托盘菜单项、状态栏三处说三个词（2026-12-13 合并）。
    buffer.write('NYCDesk · ${controlledPhaseLabel(session.phase, serving: session.serving)}');
    switch (session.phase) {
      case ControlledPhase.idle:
        if (session.serving.source == HostServingSource.external) {
          // 外部宿主在服务时必须点名端口：用户悬停看到的第一个词就是这个，而手机此刻
          // 可能正连着（2026-12-11 现场）。
          buffer.write('（端口 ${session.serving.port ?? '未知'}）');
        } else {
          buffer.write('（本机不监听端口）');
        }
      case ControlledPhase.conflict:
        buffer.write('（可一键重启）');
      case ControlledPhase.starting:
      case ControlledPhase.waiting:
      case ControlledPhase.controlling:
      case ControlledPhase.stopping:
      case ControlledPhase.failed:
        break;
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

  /// 托盘「允许被控…」＝真的开始被控：窗口回来 → 切到被控页 → 直接进入监听。
  ///
  /// 只把窗口叫回来、让用户再点一次页面上的按钮，等于菜单项在骗人
  /// （菜单上写的是"允许被控"，做的是"打开被控页"）。码没设时不能静默：
  /// 先给出明确说法，再让用户去设置里设。
  Future<void> _allowFromTray() async {
    await _showWindow();
    openControlledPage?.call();
    if (!session.hasPairCode) {
      final Future<void> Function()? notify = onMissingPairCode;
      if (notify != null) {
        await notify();
      }
      return;
    }
    await session.allow();
  }

  Future<void> _showWindow() async {
    // 最小化之后 `show()` 是空操作：窗口仍是 iconic，用户看到的还是"点了没反应"。
    await _window.restore();
    await _window.show();
    await _window.focus();
  }

  /// 退出前先断开：否则宿主进程会留在后台继续监听，而 GUI 已经不在了。
  Future<void> quit() async {
    if (_quitting) {
      return;
    }
    _quitting = true;
    await session.deny();
    session.removeListener(_onSessionChanged);
    _window.removeListener(this);
    try {
      await _tray.destroy();
    } catch (error) {
      debugPrint('tray 销毁失败：$error');
    }
    await _window.destroy();
  }

  @override
  void onWindowMinimize() {
    final Future<void> Function()? notify = onFirstMinimize;
    // 托盘不可用还发"已最小化到托盘"就是假话：用户会照着提示去找托盘图标。
    if (notify == null || _minimizeNotified || !_trayReady) {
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
    // 托盘是唯一的回家路径。它坏掉时把窗口藏起来不是"最小化"，是"程序消失"：
    // 没有图标可点、没有菜单可开，用户只能去任务管理器。所以这种时候宁可退出。
    if (!_trayReady) {
      unawaited(_quitBecauseTrayUnavailable());
      return;
    }
    final Future<void> Function()? ask = onCloseRequested;
    if (ask != null) {
      unawaited(ask());
      return;
    }
    unawaited(_window.hide());
  }

  Future<void> _quitBecauseTrayUnavailable() async {
    final Future<void> Function()? notify = onTrayUnavailable;
    if (notify != null) {
      try {
        await notify();
      } catch (error) {
        debugPrint('托盘不可用提示失败：$error');
      }
    }
    await quit();
  }

  /// 托盘图标**双击**＝显示主页面（Windows 的常规预期）；右键才出菜单。
  ///
  /// 插件不区分单击/双击，只把点击回调上来，所以自己按时间窗判定：
  /// 两次点击在 [kDoubleClickWindow] 内算双击。单击不做任何事——托盘图标是常驻指示，
  /// 点一下就弹出窗口会让"只想看一眼状态"变成打断手上的活。
  static const Duration kDoubleClickWindow = Duration(milliseconds: 400);

  /// 一次点击在插件里可能拆成两条回调：macOS 分 mouseDown + mouseUp，
  /// Windows 只在抬起时发一条（名字却叫 MouseDown）。不去重的话 macOS 上
  /// 每次单击都会被自己配成"双击"，窗口被点一下就弹出来。
  static const Duration kSameClickWindow = Duration(milliseconds: 60);
  DateTime? _lastTrayClick;

  void _trayClicked() {
    final DateTime now = DateTime.now();
    final DateTime? last = _lastTrayClick;
    if (last != null && now.difference(last) < kSameClickWindow) {
      return;
    }
    _lastTrayClick = now;
    if (last != null && now.difference(last) <= kDoubleClickWindow) {
      unawaited(_showWindow());
    }
  }

  @override
  void onTrayIconMouseDown() => _trayClicked();

  @override
  void onTrayIconMouseUp() => _trayClicked();

  /// 右键＝菜单。插件只负责告诉我们"右键了"，弹菜单要自己调 ——
  /// 不调的话右键什么都不发生，而窗口此时可能已经藏在托盘里，
  /// 用户没有别的入口去"显示主页面"或"退出"。
  @override
  void onTrayIconRightMouseDown() => unawaited(_tray.popUpContextMenu());

  @override
  void onTrayMenuItemClick(MenuItem menuItem) {
    // 菜单回调已经挂在 MenuItem.onClick 上；这里什么都不做，避免同一次点击跑两遍。
  }
}
