// 主控端「打开对端摄像头」这条线的界面契约（NYCD-140）。
//
// 这里测的不是 CameraWindow 自己（那个在 transfer_camera_diagnostics_test 里），
// 而是**接线**：会话页拿到一个真实网关之后，入口真的出现、点得动、点下去真的请求、
// 对面拒绝时说的是"对方未允许"、关窗真的停流。
//
// 为什么必须单独一条用例守「入口出现」：NYCD-140 之前的缺陷就是入口永远不出现
// —— session_shell_page 里 `widget.cameraGateway ?? UnavailableCameraGateway()`
// 在整仓库没有任何一处传值，于是 available=false、按钮被隐藏，而所有下层用例
// （网关、状态机、小窗）都各自绿着。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';

import 'support/camera_fakes.dart';
import 'support/expect_keys.dart';
import 'support/session_page.dart';

void main() {
  testWidgets('接入网关后控制面板出现摄像头入口', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
    );

    expectKey('controlPanelCamera');
    expect(find.text('打开摄像头'), findsOneWidget);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelCameraStatus'))).data,
      '打开对端摄像头',
    );
    expectNoKey('cameraWindow');
  });

  testWidgets('没有网关时如实说"未接入"，而不是留一个必失败的按钮', (WidgetTester tester) async {
    await pumpSessionShellPage(tester, session: sessionSummaryForTests());

    expectKey('controlPanelCamera');
    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelCameraStatus'))).data,
      '本版本未接入摄像头后端',
    );
    expect(
      tester.widget<TextButton>(find.byKey(const Key('controlPanelCamera'))).onPressed,
      isNull,
      reason: '没有后端时按钮必须是禁用的：可点但必然失败比没有按钮更误导',
    );
  });

  testWidgets('点「打开摄像头」触发 start，成功后小窗出现', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: 'DESKTOP-ABC'),
      cameraGateway: gateway,
    );

    await tester.tap(find.byKey(const Key('controlPanelCamera')));
    await tester.pumpAndSettle();

    expect(gateway.starts, 1, reason: '点了按钮就必须真的请求对端起流');
    expectKey('cameraWindow');
    expect(
      tester.widget<Text>(find.byKey(const Key('cameraWindowTitle'))).data,
      'DESKTOP-ABC 的摄像头',
      reason: '屏幕上同时有会话画面和小窗时，标题必须写清是哪一边的摄像头',
    );
  });

  testWidgets('对方拒绝时显示拒绝文案，且不会自己重试', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway(deny: true);
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
    );

    await tester.tap(find.byKey(const Key('controlPanelCamera')));
    await tester.pumpAndSettle();

    expect(gateway.starts, 1);
    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelCameraStatus'))).data,
      '对方未允许打开摄像头',
    );
    expect(
      tester.widget<Text>(
        find.descendant(
          of: find.byKey(const Key('cameraWindowBanner')),
          matching: find.byType(Text),
        ),
      ).data,
      '对方未允许打开摄像头',
      reason: '拒绝的说明要留在窗口里，用户看得见对面为什么没开',
    );
    expect(gateway.starts, 1, reason: 'denied 是终态：自动重试只会变成一个永远在转圈的窗口');
  });

  testWidgets('关窗触发 stop（否则用户以为关了，其实摄像头还开着）', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
    );

    await tester.tap(find.byKey(const Key('controlPanelCamera')));
    await tester.pumpAndSettle();
    expectKey('cameraWindow');

    await tester.tap(find.byKey(const Key('cameraWindowClose')));
    await tester.pumpAndSettle();

    expect(gateway.stops, 1);
    expectNoKey('cameraWindow');
    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelCameraStatus'))).data,
      '打开对端摄像头',
      reason: '关掉之后入口要回到"能再打开"的状态，而不是停在"正在看"',
    );
  });

  testWidgets('起流失败时状态行说的是失败，而不是一直"正在启动"', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway(fail: true);
    addTearDown(gateway.dispose);
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
    );

    await tester.tap(find.byKey(const Key('controlPanelCamera')));
    await tester.pumpAndSettle();

    expect(
      tester.widget<Text>(find.byKey(const Key('controlPanelCameraStatus'))).data,
      '打开失败，可以再试一次',
    );
    expect(find.text('重试打开摄像头'), findsOneWidget);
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
