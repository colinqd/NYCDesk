// COL-254：两路开关的生命周期归连接控制器 —— 会话没了，按钮不能还亮着。
//
// 这里只测「断开」的两个入口（用户点断开 / 对端先断），因为它们是两段完全不同的
// 代码路径：前者走 [PairingController.disconnect]，后者走实时状态监听。只测其中一条
// 会让另一条在真机上表现为「重连之后摄像头按钮一进来就是开着的」。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';

import 'support/pairing_fakes.dart';
import 'support/session_page.dart';

PairingController _connectedController(LiveFakePairingGateway gateway) {
  final PairingController controller = PairingController(
    gateway: gateway,
    host: '127.0.0.1',
    port: '3389',
    code: '123456',
  );
  // D6 起对端断开会自动排重连定时器：用例结束必须收掉，否则定时器会在后续用例里拨号。
  addTearDown(controller.dispose);
  return controller;
}

void _turnOn(MediaLanes lanes, MediaLane lane) {
  expect(lanes.begin(lane), isTrue);
  expect(lanes.succeed(lane), isTrue);
}

bool _allOff(MediaLanes lanes) =>
    MediaLane.values.every((MediaLane lane) => lanes.statusOf(lane).isOff);

void main() {
  test('连上之后两路默认都是 off（连接只连接，不主动开画面）', () async {
    final LiveFakePairingGateway gateway = LiveFakePairingGateway(sessionSummaryForTests());
    final PairingController controller = _connectedController(gateway);
    await controller.submit();

    expect(controller.phase, PairingPhase.connected);
    expect(_allOff(controller.media), isTrue);
    expect(controller.media.anyOn, isFalse);
  });

  test('用户点断开：两路全部回 off', () async {
    final LiveFakePairingGateway gateway = LiveFakePairingGateway(sessionSummaryForTests());
    final PairingController controller = _connectedController(gateway);
    await controller.submit();
    _turnOn(controller.media, MediaLane.desktop);
    _turnOn(controller.media, MediaLane.camera);
    expect(controller.media.anyOn, isTrue);

    controller.disconnect();

    expect(_allOff(controller.media), isTrue, reason: '断开后下一次会话不能一进来就"已经在看"');
  });

  test('对端先断（sessionRunning 变 false）：两路全部回 off', () async {
    final LiveFakePairingGateway gateway = LiveFakePairingGateway(sessionSummaryForTests());
    final PairingController controller = _connectedController(gateway);
    await controller.submit();
    _turnOn(controller.media, MediaLane.desktop);
    _turnOn(controller.media, MediaLane.camera);

    gateway.live.value = const SessionLiveState(sessionRunning: false);

    expect(_allOff(controller.media), isTrue);
    expect(controller.media.anyOn, isFalse);
  });

  test('实时状态还在跑（sessionRunning true / null）时不清 lane', () async {
    final LiveFakePairingGateway gateway = LiveFakePairingGateway(sessionSummaryForTests());
    final PairingController controller = _connectedController(gateway);
    await controller.submit();
    _turnOn(controller.media, MediaLane.desktop);

    gateway.live.value = const SessionLiveState(sessionRunning: true);
    expect(controller.media.statusOf(MediaLane.desktop).isOn, isTrue);

    gateway.live.value = const SessionLiveState();
    expect(
      controller.media.statusOf(MediaLane.desktop).isOn,
      isTrue,
      reason: 'null = 这一拍没报会话状态（测试/老 DLL），不能当成断开',
    );
  });
}
