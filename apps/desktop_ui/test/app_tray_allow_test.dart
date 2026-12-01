// 托盘「允许被控…」＝真的开始被控。
//
// 用户实测：右键托盘 → 点「允许被控」→ 无效。原来的实现只把窗口叫回来并切页，
// 不启动监听，菜单上写"允许被控"做的却是"打开被控页"——菜单在骗人。
// 还有一层：窗口最小化后 `show()` 是空操作（iconic 不还原），所以连"回来"都没做到。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/tray/app_tray.dart';
import 'package:tray_manager/tray_manager.dart';
import 'package:window_manager/window_manager.dart';

import 'support/controlled_fakes.dart';

class _Tray implements TraySink {
  final List<Menu> menus = <Menu>[];

  @override
  void addListener(TrayListener listener) {}

  @override
  Future<void> setIcon(String iconPath) async {}

  @override
  Future<void> setToolTip(String toolTip) async {}

  @override
  Future<void> setContextMenu(Menu menu) async => menus.add(menu);

  @override
  Future<void> popUpContextMenu() async {}

  @override
  Future<void> destroy() async {}
}

class _Window implements TrayWindowSink {
  final List<String> events = <String>[];

  @override
  Future<void> prepare() async {}

  @override
  void addListener(WindowListener listener) {}

  @override
  void removeListener(WindowListener listener) {}

  @override
  Future<void> restore() async => events.add('restore');

  @override
  Future<void> show() async => events.add('show');

  @override
  Future<void> focus() async => events.add('focus');

  @override
  Future<void> hide() async => events.add('hide');

  @override
  Future<void> destroy() async {}
}

void main() {
  late FakeLauncher launcher;
  late _Tray tray;
  late _Window window;
  late List<String> pageOpens;
  late int missingCodeNotices;

  Future<AppTrayController> build({
    String pairCode = '246810',
    ControlledRestartPolicy restart = ControlledRestartPolicy.off,
  }) async {
    launcher = FakeLauncher();
    tray = _Tray();
    window = _Window();
    pageOpens = <String>[];
    missingCodeNotices = 0;
    final ControlledSessionController session = ControlledSessionController(hostInstances: FakeHostInstanceService(), 
      launcher: launcher,
      fixedPairCode: () => pairCode,
      restart: restart,
    );
    addTearDown(session.dispose);
    final AppTrayController controller = AppTrayController(
      session: session,
      tray: tray,
      window: window,
      openControlledPage: () => pageOpens.add('page'),
      onMissingPairCode: () async => missingCodeNotices++,
    );
    await controller.init();
    return controller;
  }

  MenuItem allowItem(Menu menu) =>
      menu.items!.firstWhere((MenuItem item) => item.key == 'allow');

  test('码已设：点了就回窗口、切页、直接开始监听', () async {
    final AppTrayController controller = await build();

    final MenuItem allow = allowItem(tray.menus.last);
    expect(allow.disabled, isFalse);
    // 最小化之后再点：必须先 restore，否则窗口还是 iconic，用户看到的还是"没反应"。
    allow.onClick!(allow);
    await Future<void>.delayed(const Duration(milliseconds: 50));

    expect(window.events.take(3).toList(), <String>['restore', 'show', 'focus']);
    expect(pageOpens, <String>['page'], reason: '窗口回来了还要切到被控页，用户得看见状态');
    expect(launcher.started, hasLength(1), reason: '菜单写的是"允许被控"，就必须真的开始监听');
    expect(controller.session.phase, isNot(ControlledPhase.idle));
    expect(missingCodeNotices, 0);

    await controller.quit();
  });

  test('码未设：不启动监听，且必须明确说一声', () async {
    final AppTrayController controller = await build(pairCode: '');

    final MenuItem allow = allowItem(tray.menus.last);
    allow.onClick!(allow);
    await Future<void>.delayed(const Duration(milliseconds: 50));

    expect(window.events.take(3).toList(), <String>['restore', 'show', 'focus']);
    expect(pageOpens, <String>['page']);
    expect(missingCodeNotices, 1, reason: '被控页的红字在窗口回来之前看不见，必须当面说');
    expect(launcher.started, isEmpty, reason: '没码就起宿主只会得到一个服务端错误');
    expect(controller.session.phase, ControlledPhase.idle);

    await controller.quit();
  });

  test('已经在线时再点：不重启宿主（同一条授权只服务一条会话）', () async {
    final AppTrayController controller = await build();
    controller.session.allow();
    await Future<void>.delayed(const Duration(milliseconds: 50));
    expect(launcher.started, hasLength(1));

    await controller.session.allow();
    final MenuItem allow = allowItem(tray.menus.last);
    allow.onClick!(allow);
    await Future<void>.delayed(const Duration(milliseconds: 50));

    expect(launcher.started, hasLength(1), reason: '重复点不该把在跑的宿主顶掉');
    await controller.quit();
  });
}
