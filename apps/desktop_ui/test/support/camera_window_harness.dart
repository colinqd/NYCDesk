// CameraWindow 的测试挂载夹具：把「建 controller → pumpWidget → toggle → settle」
// 这段 setup 收在一处。camera_entry_wiring_test 与 camera_occlusion_test 各写一遍
// 就是 dup 门禁数出来的重复块（NYCD-446）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/recording_controller.dart';

Future<CameraController> pumpCameraWindow(
  WidgetTester tester,
  CameraGateway gateway, {
  String? peer,
  RecordingController? recording,
}) async {
  final CameraController controller = CameraController(gateway: gateway);
  controller.bindPeer(peer);
  await tester.pumpWidget(MaterialApp(
    home: Scaffold(
      body: Stack(children: <Widget>[
        CameraWindow(controller: controller, recording: recording),
      ]),
    ),
  ));
  await controller.toggle();
  await tester.pumpAndSettle();
  return controller;
}
