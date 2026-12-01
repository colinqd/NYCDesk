// 托盘初始化：启动后**第一次**同步就必须装上图标。
//
// 用户实测过一次：从交付包起 App，最小化、关闭都没有托盘图标（溢出区也没有），
// 关掉之后进程还在跑——`init()` 里 `_initialized = true` 写在 `await _syncTray()`
// 之后，而 `_syncTray()` 首行就是 `if (!_initialized) return;`。于是启动那次同步
// 什么都没做，`setIcon` 从没被调用；只有 phase 变化（点「允许被控」）才会补上。
//
// 为什么这条测试必须存在：关闭窗口＝最小化到托盘（关≠退，进程按设计继续跑），
// 所以"没有托盘图标"不是少一个装饰，而是**用户既找不到窗口也找不到图标**的不可恢复状态。
// 没有 Windows shell 的 CI 里也得能断言"它到底调没调 setIcon"，所以托盘走可注入的缝。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/tray/app_tray.dart';
import 'package:tray_manager/tray_manager.dart';
import 'package:window_manager/window_manager.dart';

import 'support/controlled_fakes.dart';

/// 记录每一次托盘调用。真实插件在 CI 里不存在，这里既是替身也是观测点。
class RecordingTraySink implements TraySink {
  RecordingTraySink({this.iconError, this.menuError});

  /// 非 null 时对应调用抛异常，用来模拟"系统里放不了托盘图标/菜单"。
  final Object? iconError;
  final Object? menuError;

  final List<String> icons = <String>[];
  final List<String> toolTips = <String>[];
  final List<Menu> menus = <Menu>[];
  int listeners = 0;
  int popUps = 0;
  bool destroyed = false;

  @override
  void addListener(TrayListener listener) => listeners++;

  @override
  Future<void> setIcon(String iconPath) async {
    if (iconError != null) {
      throw iconError!;
    }
    icons.add(iconPath);
  }

  @override
  Future<void> setToolTip(String toolTip) async => toolTips.add(toolTip);

  @override
  Future<void> setContextMenu(Menu menu) async {
    if (menuError != null) {
      throw menuError!;
    }
    menus.add(menu);
  }

  @override
  Future<void> popUpContextMenu() async => popUps++;

  @override
  Future<void> destroy() async => destroyed = true;
}

class RecordingWindowSink implements TrayWindowSink {
  int prepares = 0;
  int shows = 0;
  int restores = 0;
  final List<String> events = <String>[];
  int destroys = 0;
  bool hidden = false;

  @override
  Future<void> prepare() async => prepares++;

  @override
  void addListener(WindowListener listener) {}

  @override
  void removeListener(WindowListener listener) {}

  @override
  Future<void> show() async {
    shows++;
    events.add('show');
  }

  @override
  Future<void> restore() async {
    restores++;
    events.add('restore');
  }

  @override
  Future<void> focus() async {}

  @override
  Future<void> hide() async => hidden = true;

  @override
  Future<void> destroy() async => destroys++;
}

void main() {
  late ControlledSessionController session;
  late RecordingTraySink tray;
  late RecordingWindowSink window;
  late AppTrayController controller;

  setUp(() {
    session = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
      launcher: FakeLauncher(),
      fixedPairCode: () => '246810',
    );
    tray = RecordingTraySink();
    window = RecordingWindowSink();
    controller = AppTrayController(
      session: session,
      tray: tray,
      window: window,
    );
  });

  tearDown(() {
    session.dispose();
  });

  test('init() 结束时第一次同步就装上闲置图标', () async {
    await controller.init();

    expect(tray.listeners, 1, reason: '托盘监听要挂上，否则点击事件全丢');
    expect(
      tray.icons,
      <String>[kTrayIconIdle],
      reason: '启动同步被 `if (!_initialized) return;` 吞掉时这里是空的——闲置态就永远没有图标',
    );
    expect(tray.toolTips.single, contains('未启动'));
    expect(
      tray.menus.single.items!.map((MenuItem item) => item.label ?? ''),
      containsAll(<String>['显示主页面', '退出 NYCDesk（停止被控）']),
    );
  });

  test('phase 变化后图标与菜单跟着变（不靠启动那次同步兜底）', () async {
    await controller.init();
    await session.allow();
    // 监听回调走 unawaited 的 _syncTray，让出一轮事件循环。
    await Future<void>.delayed(Duration.zero);
    await Future<void>.delayed(Duration.zero);

    expect(tray.icons.last, kTrayIconControlled);
    final List<String> labels =
        tray.menus.last.items!.map((MenuItem item) => item.label ?? '').toList();
    expect(labels, contains('断开被控'));
  });

  test('右键必须真的把菜单弹出来（插件不会自己弹）', () async {
    await controller.init();
    controller.onTrayIconRightMouseDown();
    await Future<void>.delayed(Duration.zero);

    expect(tray.popUps, 1, reason: '不调 popUpContextMenu，右键就是死的：窗口藏着时没有别的入口');
    expect(window.shows, 0, reason: '右键只出菜单，不该顺手把窗口抢到前台');
  });

  test('双击图标＝显示主页面；单击什么都不做', () async {
    await controller.init();

    controller.onTrayIconMouseDown();
    await Future<void>.delayed(const Duration(milliseconds: 150));
    controller.onTrayIconMouseDown();
    await Future<void>.delayed(Duration.zero);
    expect(window.shows, 1, reason: 'Windows 只在抬起时发一条 MouseDown，双击判定必须建在它上面');

    // 一次点击被插件拆成 down + up（macOS 行为）：不许被自己配成双击。
    await Future<void>.delayed(AppTrayController.kDoubleClickWindow + const Duration(milliseconds: 100));
    controller.onTrayIconMouseDown();
    controller.onTrayIconMouseUp();
    await Future<void>.delayed(Duration.zero);
    expect(window.shows, 1);
  });

  group('托盘坏掉时不许把窗口藏起来', () {
    late RecordingWindowSink badWindow;
    late AppTrayController bad;
    late int unavailableNotices;
    late int minimizeNotices;

    Future<void> initWithBadTray(RecordingTraySink sink) async {
      badWindow = RecordingWindowSink();
      unavailableNotices = 0;
      minimizeNotices = 0;
      bad = AppTrayController(
        session: session,
        tray: sink,
        window: badWindow,
        onTrayUnavailable: () async => unavailableNotices++,
        onFirstMinimize: () async => minimizeNotices++,
      );
      await bad.init();
    }

    test('setIcon 失败 → trayReady=false', () async {
      await initWithBadTray(RecordingTraySink(iconError: StateError('no shell')));

      expect(bad.trayReady, isFalse);
      await bad.quit();
    });

    test('setContextMenu 失败 → trayReady=false（有图标没菜单等于点不开）', () async {
      await initWithBadTray(RecordingTraySink(menuError: StateError('no menu')));

      expect(bad.trayReady, isFalse);
      await bad.quit();
    });

    test('trayReady=false 时关窗必须 quit，不许 hide', () async {
      await initWithBadTray(RecordingTraySink(iconError: StateError('no shell')));
      expect(bad.trayReady, isFalse);

      bad.onWindowClose();
      await Future<void>.delayed(const Duration(milliseconds: 50));

      // hide 之后用户没有任何入口回来 —— 那不是最小化，是程序消失，比退出更糟。
      expect(badWindow.hidden, isFalse, reason: '托盘坏掉还 hide，窗口就再也回不来了');
      expect(badWindow.destroys, 1, reason: '必须走真正的退出路径');
      expect(unavailableNotices, 1, reason: '用户点的是关闭，得到的是退出：必须当面说清');
    });

    test('trayReady=false 时不许发"已最小化到托盘"', () async {
      await initWithBadTray(RecordingTraySink(iconError: StateError('no shell')));

      bad.onWindowMinimize();
      await Future<void>.delayed(Duration.zero);

      expect(minimizeNotices, 0, reason: '托盘坏掉时这句提示是假话，用户会照着它去找图标');
      await bad.quit();
    });

    test('托盘正常时关窗仍然是隐藏到托盘（对照组）', () async {
      await controller.init();
      expect(controller.trayReady, isTrue);

      controller.onWindowClose();
      await Future<void>.delayed(Duration.zero);

      expect(window.hidden, isTrue);
      expect(window.destroys, 0);
    });
  });
}
