// 摄像头遮挡提示（NYCD-446）：camera lane 收到 occluded=true 时显示覆盖层，解除后消失。
//
// 判据直接盯界面上的两件事：提示文案出现（用户知道去开被控端机身的隐私开关/挡板），
// 以及 occluded 变回 false 后覆盖层消失（遮挡解除自动消失）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

import 'support/camera_fakes.dart';
import 'support/camera_window_harness.dart';
import 'support/expect_keys.dart';

void main() {
  testWidgets('遮挡时显示提示，解除后自动消失', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    addTearDown(gateway.dispose);
    await pumpCameraWindow(tester, gateway, peer: 'DESKTOP-ABC');
    expectKey('cameraWindow');
    expectNoKey('cameraOcclusionOverlay');

    gateway.occludedNotifier.value = true;
    await tester.pump();
    expectKey('cameraOcclusionOverlay');
    expect(
      tester.widget<Text>(find.byKey(const Key('cameraOcclusionText'))).data,
      '摄像头画面被遮挡：请打开被控端机身的摄像头隐私开关/挡板',
    );

    gateway.occludedNotifier.value = false;
    await tester.pump();
    expectNoKey('cameraOcclusionOverlay');
  });
}
