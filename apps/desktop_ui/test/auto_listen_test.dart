// 「监听自启」（设置页 →「启动」）：没开就什么都不做，开了就走 allow() 那条与按钮完全相同的链路。
//
// 用户 2026-12-18 的要求有两条硬话，这里各有一条用例：
//   1. 「自启后按钮应显示【等待连接】而不是假状态」→ 断言控制器的真实相位（waiting），
//      不是断言界面文字（界面的三态灯另有 widget 用例）；
//   2. 「默认自启信令服务器模式」→ 断言参数里真的有 `--via-signaling`，且方式来自设置。
//
// 第三件事是"不造凭证"：没有配对码时允许失败，但不许替用户编一个码。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/controlled/auto_listen.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';

import 'support/controlled_fakes.dart';

final SignalingServerEntry _server = SignalingServerEntry(
  name: '生产',
  addr: '100.27.204.28:8443',
  pin: 'ab' * 32,
);

void main() {
  late FakeLauncher launcher;

  ControlledSessionController controllerWith({String code = '246810'}) {
    launcher = FakeLauncher(
      settings: () => ControlledSettings(pairCode: code),
      signalingServer: () => _server,
    );
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => code,
      signalingServer: () => _server,
      adoptedProbeInterval: null,
      externalWatchInterval: null,
      signalingTickerInterval: null,
    );
    addTearDown(controller.dispose);
    return controller;
  }

  test('默认关闭：启动后什么都不做（不起宿主、不改方式、不留相位）', () async {
    final ControlledSessionController controller = controllerWith();
    final List<String> log = <String>[];

    final bool acted = await startAutoListen(controller: controller, settings: const DesktopSettings(), log: log.add);
    await pumpEventQueue();

    expect(acted, isFalse);
    expect(launcher.started, isEmpty);
    expect(controller.phase, ControlledPhase.idle);
    expect(controller.listenMode, LinkMode.direct, reason: '没开开关时不许改用户选的连接方式');
    expect(log, isEmpty);
  });

  test('打开且默认方式=信令：真的注册到选中那台（--via-signaling + --tls-pin）', () async {
    final ControlledSessionController controller = controllerWith();
    final List<String> log = <String>[];

    final bool acted = await startAutoListen(
      controller: controller,
      settings: const DesktopSettings(autoListen: true),
      log: log.add,
    );
    // 「等待连接」这个相位由宿主报出监听端口之后才成立（界面上的黄灯与红按钮读的也是它）。
    await launcher.started.single.emit('port=52001');
    await pumpEventQueue();

    expect(acted, isTrue);
    expect(controller.listenMode, LinkMode.signaling);
    expect(launcher.modes.single, LinkMode.signaling);
    expect(launcher.argSets.single, contains('--via-signaling'));
    expect(launcher.argSets.single, contains('--tls-pin'));
    // 用户要的那句「按钮显示【等待连接】」在控制器侧就是 waiting：界面按相位取文案。
    expect(controller.phase, ControlledPhase.waiting);
    expect(log, contains('auto_listen mode=signaling'));
  });

  test('打开且方式=直连：只开端口，不带信令参数', () async {
    final ControlledSessionController controller = controllerWith();

    await startAutoListen(
      controller: controller,
      settings: const DesktopSettings(autoListen: true, autoListenMode: LinkMode.direct),
    );
    await launcher.started.single.emit('port=52001');
    await pumpEventQueue();

    expect(launcher.modes.single, LinkMode.direct);
    expect(launcher.argSets.single, isNot(contains('--via-signaling')));
    expect(controller.phase, ControlledPhase.waiting);
  });

  test('打开但没设配对码：照实失败并给原因，绝不自己编一个码', () async {
    final ControlledSessionController controller = controllerWith(code: '');

    await startAutoListen(controller: controller, settings: const DesktopSettings(autoListen: true));
    await pumpEventQueue();

    expect(launcher.started, isEmpty, reason: '没有码就不许起宿主');
    expect(controller.phase, ControlledPhase.failed);
    expect(controller.failureMessage, contains('配对码'));
  });

  test('信令方式但没有可用服务器：不启动、不静默降级直连，界面上有原因', () async {
    // 人审 finding 3（NYCD-285）：自启入口不在页面里，页面那道「信令必须先选一台可用服务器」的闸门
    // 必须由 startAutoListen 自己补上。降级的代价是用户以为"开机就是信令可达"。
    launcher = FakeLauncher(
      settings: () => const ControlledSettings(pairCode: '246810'),
      signalingServer: () => null,
    );
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      signalingServer: () => null,
      adoptedProbeInterval: null,
      externalWatchInterval: null,
      signalingTickerInterval: null,
    );
    addTearDown(controller.dispose);
    final List<String> log = <String>[];

    final bool acted = await startAutoListen(
      controller: controller,
      settings: const DesktopSettings(autoListen: true),
      log: log.add,
    );
    await pumpEventQueue();

    expect(acted, isFalse);
    expect(launcher.started, isEmpty, reason: '不许静默降级成直连去起宿主');
    expect(controller.phase, ControlledPhase.failed);
    expect(controller.failureMessage, contains('信令服务器'));
    expect(log, contains('auto_listen skipped reason=no_signaling_server'));
  });

  test('宿主起不来（端口被占这类）：相位是 failed，不是"看起来在等待"', () async {
    launcher = FakeLauncher(
      settings: () => const ControlledSettings(pairCode: '246810'),
      error: const ControlledHostExecutableMissing(<String>['C:/a/nycdesk_host.exe']),
    );
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
      externalWatchInterval: null,
      signalingTickerInterval: null,
    );
    addTearDown(controller.dispose);

    await startAutoListen(controller: controller, settings: const DesktopSettings(autoListen: true));
    await pumpEventQueue();

    expect(controller.phase, ControlledPhase.failed);
    expect(controller.isListening, isFalse);
  });
}
