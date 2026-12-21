// 主控端「打开对端摄像头」这条线的界面契约（NYCD-140 / COL-254）。
//
// 这里测的不是 CameraWindow 自己（那个在 transfer_camera_diagnostics_test 里），
// 而是**接线**：会话页拿到一个真实网关之后，入口真的出现、点得动、点下去真的请求、
// 对面拒绝时说的是"摄像头被拒绝"（不断言成因，见 F3）、关窗真的停流。
//
// COL-254 起入口从浮动控制面板挪到了画面右上角的会话工具栏：同一件事（看对端摄像头）
// 在界面上只能有一个按钮。入口的灰/亮只看 lane 状态。

import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/protocol/gen/errors_gen.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';

import 'support/camera_fakes.dart';
import 'support/expect_keys.dart';
import 'support/session_page.dart';

bool _enabled(WidgetTester tester, String key) =>
    tester.widget<IconButton>(find.byKey(Key(key))).onPressed != null;

void main() {
  testWidgets('工具栏出现摄像头入口；没连上时是灰的', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(running: false),
      cameraGateway: gateway,
      enterCapture: false,
    );

    expectKey('sessionLaneCamera');
    expect(
      _enabled(tester, 'sessionLaneCamera'),
      isFalse,
      reason: '会话没连上时四个按钮都必须不可点（用户原始要求的第一条）',
    );
    expectNoKey('cameraWindow');
  });

  testWidgets('连接后点「摄像头」触发 start，成功后小窗出现', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: 'DESKTOP-ABC'),
      cameraGateway: gateway,
      enterCapture: false,
    );

    expect(_enabled(tester, 'sessionLaneCamera'), isTrue, reason: '连上之后才可点');
    expectNoKey('cameraWindow');
    expect(gateway.starts, 0, reason: '连接本身不许主动打开摄像头');

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();

    expect(gateway.starts, 1, reason: '点了按钮就必须真的请求对端起流');
    expect(gateway.lastParams?.width, 640);
    expect(gateway.lastParams?.height, 480);
    expect(gateway.lastParams?.fps, 15);
    expectKey('cameraWindow');
    expect(
      tester.widget<Text>(find.byKey(const Key('cameraWindowTitle'))).data,
      'DESKTOP-ABC 的摄像头',
      reason: '屏幕上同时有会话画面和小窗时，标题必须写清是哪一边的摄像头',
    );
  });

  testWidgets('没有网关时点下去有明确结局，而不是假装能用', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      enterCapture: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();

    expectNoKey('cameraWindow');
    expect(
      find.byTooltip('本版本未接入摄像头后端'),
      findsOneWidget,
      reason: '失败原因挂在按钮气泡上：点过之后必须看得到为什么没开成',
    );
    expectKey('sessionLaneErrorDot');
  });

  testWidgets('对方拒绝时显示拒绝文案，且不会自己重试', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway(deny: true);
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      enterCapture: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();

    expect(gateway.starts, 1);
    expect(
      tester.widget<Text>(
        find.descendant(
          of: find.byKey(const Key('cameraWindowBanner')),
          matching: find.byType(Text),
        ),
      ).data,
      '摄像头被拒绝',
      reason: '拒绝的说明要留在窗口里，用户看得见对面为什么没开',
    );
    expect(
      find.byTooltip(mediaErrorText(ProtocolErrorCode.cameraDenied)),
      findsOneWidget,
      reason: '原因气泡的文案取 errors.toml 生成的中文，不自造',
    );
    expect(gateway.starts, 1, reason: 'denied 是终态：自动重试只会变成一个永远在转圈的窗口');
  });

  testWidgets('关窗触发 stop，且 lane 回到「可再打开」', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      enterCapture: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();
    expectKey('cameraWindow');

    await tester.tap(find.byKey(const Key('cameraWindowClose')));
    await tester.pumpAndSettle();

    expect(gateway.stops, 1);
    expectNoKey('cameraWindow');
    expect(
      find.byTooltip('打开摄像头（看对端）'),
      findsOneWidget,
      reason: '关掉之后入口要回到"能再打开"的状态，而不是停在"正在看"',
    );
    expect(_enabled(tester, 'sessionLaneCamera'), isTrue);
  });

  testWidgets('起流失败时按钮挂原因，而不是一直"正在启动"', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway(fail: true);
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      enterCapture: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();

    expect(find.byTooltip('摄像头打不开：Bad state: 对端摄像头打不开'), findsOneWidget);
    expect(_enabled(tester, 'sessionLaneCamera'), isTrue, reason: '失败后允许再点一次（重试）');
    expectKey('sessionLaneErrorDot');
  });

  testWidgets('关闭摄像头 lane 会关窗（关 lane 即关窗）', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    final MediaLanes lanes = MediaLanes();
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      media: lanes,
      enterCapture: false,
    );

    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();
    expectKey('cameraWindow');

    lanes.turnOff(MediaLane.camera);
    await tester.pumpAndSettle();

    expectNoKey('cameraWindow');
    expect(gateway.stops, greaterThanOrEqualTo(1), reason: 'lane 关了却还开着摄像头＝骗用户');
  });

  test('关窗（stop）之后迟到的 start 结果不再改状态', () async {
    final FakeCameraGateway gateway = FakeCameraGateway()..gate = Completer<void>();
    addTearDown(gateway.dispose);
    final CameraController controller = CameraController(gateway: gateway);

    final Future<void> started = controller.start();
    expect(controller.state, CameraState.starting);

    await controller.stop();
    expect(controller.state, CameraState.off);
    gateway.gate!.complete();
    await started;

    expect(
      controller.state,
      CameraState.off,
      reason: '在途 start 的结论不得把已经关掉的窗口改回 starting/on/failed',
    );
    expect(controller.message, isNull);
  });

  test('dispose 之后迟到的 start 结果不崩（不 notify 已销毁的 controller）', () async {
    final FakeCameraGateway gateway = FakeCameraGateway()..gate = Completer<void>();
    addTearDown(gateway.dispose);
    final CameraController controller = CameraController(gateway: gateway);

    final Future<void> started = controller.start();
    controller.dispose();
    gateway.gate!.complete();

    // 旧实现在这里会抛 "A CameraController was used after being disposed"（PR #5 review）。
    await started;
  });

  testWidgets('控制器没有纹理时小窗显示占位说明，不摆假画面', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    final CameraController controller = CameraController(gateway: gateway);
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(body: Stack(children: <Widget>[CameraWindow(controller: controller)])),
    ));

    await controller.toggle();
    await tester.pumpAndSettle();

    expectKey('cameraWindowPlaceholder');
    expectNoKey('cameraWindowTexture');
  });

  testWidgets('网关给出纹理后小窗画 Texture', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    final CameraController controller = CameraController(gateway: gateway);
    await tester.pumpWidget(MaterialApp(
      home: Scaffold(body: Stack(children: <Widget>[CameraWindow(controller: controller)])),
    ));
    await controller.toggle();
    await tester.pumpAndSettle();
    expectKey('cameraWindowPlaceholder');

    gateway.texture.value = 7;
    await tester.pump();

    expectKey('cameraWindowTexture');
    expectNoKey('cameraWindowPlaceholder');
  });
}
