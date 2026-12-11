// PR #5 review（medium）：跨会话复用的 MediaLanes 会被**上一条会话**的迟到摄像头回调改掉。
//
// 时序（review 给的原话）：开摄像头 → 确认前断开 → 重连并再次成功开摄像头（在原 12 秒超时
// 到期之前）→ 旧超时到点，旧页面那段 await 回流到 `!mounted` 分支，把**新会话**的 lane 关掉。
//
// 这条用例精确复刻上面五步，断言「旧会话的迟到结论不得改变新会话的 lane」；只断言不崩
// 是不够的——bug 的表现恰恰是"界面正常、lane 被关了"。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

/// 起流一直悬着的网关：模拟「请求已发出、对端还没回话」的 12 秒窗口。
class _HangingCameraGateway implements CameraGateway {
  _HangingCameraGateway(this.pending);

  final Completer<void> pending;
  int starts = 0;
  int stops = 0;

  @override
  bool get available => true;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) {
    starts++;
    return pending.future;
  }

  @override
  Future<void> stop() async => stops++;
}

/// 立即成功的网关：新会话开摄像头。
class _InstantCameraGateway implements CameraGateway {
  int starts = 0;
  int stops = 0;

  @override
  bool get available => true;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async => starts++;

  @override
  Future<void> stop() async => stops++;
}

void main() {
  testWidgets('旧会话的摄像头超时回调不得改变新会话的 lane', (WidgetTester tester) async {
    tester.view.devicePixelRatio = 1.0;
    tester.view.physicalSize = const Size(1280, 2000);
    addTearDown(tester.view.reset);

    // PairingController 跨会话复用同一份 media（这正是 bug 的前提，不是测试为了方便）。
    final MediaLanes lanes = MediaLanes();
    final Completer<void> hanging = Completer<void>();
    final _HangingCameraGateway first = _HangingCameraGateway(hanging);

    Future<void> pumpSession(PairingGateway _, CameraGateway camera) async {
      await tester.pumpWidget(MaterialApp(
        home: SessionShellPage(
          session: sessionSummaryForTests(),
          onDisconnect: () {},
          media: lanes,
          cameraGateway: camera,
        ),
      ));
      await tester.pump();
    }

    // 1. 旧会话：开摄像头（请求悬着）。
    await pumpSession(const NativeUnavailablePairingGateway(), first);
    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pump();
    expect(lanes.statusOf(MediaLane.camera).isStarting, isTrue);
    expect(first.starts, 1);

    // 2. 确认前断开：控制器把四路归零，会话页卸载（旧页面从此是 unmounted）。
    lanes.resetAll();
    await tester.pumpWidget(const MaterialApp(home: SizedBox.shrink()));
    await tester.pump();

    // 3. 重连：同一份 lanes，新会话开摄像头成功。
    final _InstantCameraGateway second = _InstantCameraGateway();
    await pumpSession(const NativeUnavailablePairingGateway(), second);
    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pump();
    expect(lanes.statusOf(MediaLane.camera).isOn, isTrue);
    expectKey('cameraWindow');

    // 4. 旧请求在 12 秒超时到点后回来（以超时结束）。
    hanging.completeError(TimeoutException('对端没有在 12 秒内回报摄像头状态'));
    await tester.pump();
    await tester.pump();

    // 5. 新会话的 lane 与窗口都不许被旧回调动。
    expect(
      lanes.statusOf(MediaLane.camera).isOn,
      isTrue,
      reason: '旧会话的迟到结论改了新会话的 lane（PR #5 review medium）',
    );
    expectKey('cameraWindow');
    expect(second.stops, 0, reason: '旧会话回调更不该去停新会话的摄像头');
  });
}
