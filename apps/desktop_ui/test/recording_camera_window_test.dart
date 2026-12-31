import 'dart:io' show Platform;

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';
import 'package:nycdesk_desktop_ui/src/camera/camera_window.dart';
import 'package:nycdesk_desktop_ui/src/session/media_lanes.dart';
import 'package:nycdesk_desktop_ui/src/session/recording_controller.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/camera_fakes.dart';
import 'support/camera_window_harness.dart';
import 'support/expect_keys.dart';
import 'support/recording_fakes.dart';
import 'support/session_page.dart';

const String _dir = 'D:/tmp/NYCD-500/Videos/NYCDesk';

/// 只有状态、没有画面来源的网关：模拟 Linux 主控端（无摄像头共享纹理/取帧通道）。
class _StatusOnlyGateway implements CameraGateway {
  @override
  bool get available => true;

  @override
  Future<void> start({CameraStreamParams params = const CameraStreamParams()}) async {}

  @override
  Future<void> stop() async {}
}

/// 调用顺序日志：录像通道与摄像头网关是两个假实现，要证明「先停录、再停流」
/// 必须让它们把各自的调用记进同一份日志。
class _CallOrder {
  final List<String> calls = <String>[];
}

class _OrderRecordingChannel extends FakeRecordingChannel {
  _OrderRecordingChannel(this.order);

  final _CallOrder order;

  @override
  int recordStop(RecordingKind kind) {
    order.calls.add('recordStop:${kind.name}');
    return super.recordStop(kind);
  }
}

class _OrderCameraGateway extends FakeCameraGateway {
  _OrderCameraGateway(this.order);

  final _CallOrder order;

  @override
  Future<void> stop() async {
    order.calls.add('camera_stop');
    await super.stop();
  }
}

RecordingController _recording(FakeRecordingChannel channel) => RecordingController(
      channel: channel,
      directoryResolver: () => _dir,
    );

Finder _recordFinder() => find.byKey(const Key('cameraWindowRecord'));

Icon _recordIcon(WidgetTester tester) => tester.widget<Icon>(
      find.descendant(of: _recordFinder(), matching: find.byType(Icon)).first,
    );

IconButton _recordButton(WidgetTester tester) => tester.widget<IconButton>(_recordFinder());

Future<void> _drainSnackBars(WidgetTester tester) async {
  await tester.pump(const Duration(seconds: 5));
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('摄像头小窗：没有画面（纹理为空）不显示录制按钮，有画面才出现',
      (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController recording = _recording(channel);
    addTearDown(gateway.dispose);
    addTearDown(channel.close);
    addTearDown(recording.dispose);

    await pumpCameraWindow(tester, gateway, recording: recording);
    expectNoKey('cameraWindowRecord');

    gateway.texture.value = 77;
    await tester.pump();
    expectKey('cameraWindowRecord');
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(find.byTooltip('录制摄像头画面'), findsOneWidget);
  });

  testWidgets('摄像头录制：录制中红色停止方块→再点停止→封装中禁用→完成恢复',
      (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController recording = _recording(channel);
    addTearDown(gateway.dispose);
    addTearDown(channel.close);
    addTearDown(recording.dispose);

    await pumpCameraWindow(tester, gateway, recording: recording);
    gateway.texture.value = 77;
    await tester.pump();

    await tester.tap(_recordFinder());
    await tester.pump();
    expect(channel.startKinds, <RecordingKind>[RecordingKind.camera]);
    expect(channel.startDirectories, <String>[_dir]);
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record,
        reason: '只入队：等 native 事件回来才变红');

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateWaitingKeyframe);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);
    expect(find.byTooltip('停止录制摄像头画面'), findsOneWidget);

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateRecording, frames: 4, bytes: 1000, durationMs: 260);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);

    await tester.tap(_recordFinder());
    await tester.pump();
    expect(channel.stopKinds, <RecordingKind>[RecordingKind.camera]);

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateFinalizing);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordButton(tester).onPressed, isNull);
    expect(find.byTooltip('正在保存…'), findsOneWidget);

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateIdle, path: 'C:/v/NYCDesk-camera-1.mp4');
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.fiber_manual_record);
    expect(_recordButton(tester).onPressed, isNotNull);
    expect(find.byTooltip('录制摄像头画面'), findsOneWidget);
  });

  testWidgets('老 DLL 不支持录像：摄像头小窗不显示录制按钮', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    final FakeRecordingChannel channel =
        FakeRecordingChannel(recordingSupported: false);
    final RecordingController recording = _recording(channel);
    addTearDown(gateway.dispose);
    addTearDown(channel.close);
    addTearDown(recording.dispose);

    await pumpCameraWindow(tester, gateway, recording: recording);
    gateway.texture.value = 77;
    await tester.pump();
    expectNoKey('cameraWindowRecord');
  });

  testWidgets('网关没有画面来源（Linux 主控端）：摄像头小窗不显示录制按钮',
      (WidgetTester tester) async {
    final _StatusOnlyGateway gateway = _StatusOnlyGateway();
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController recording = _recording(channel);
    addTearDown(channel.close);
    addTearDown(recording.dispose);

    await pumpCameraWindow(tester, gateway, recording: recording);
    expect(controllerStateIsOn(tester), isTrue);
    expectNoKey('cameraWindowRecord');
  });

  testWidgets('摄像头没在推流（被拒绝）：不显示录制按钮', (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway(deny: true);
    final FakeRecordingChannel channel = FakeRecordingChannel();
    final RecordingController recording = _recording(channel);
    addTearDown(gateway.dispose);
    addTearDown(channel.close);
    addTearDown(recording.dispose);

    await pumpCameraWindow(tester, gateway, recording: recording);
    gateway.texture.value = 77;
    await tester.pump();
    expectKey('cameraWindowBanner');
    expectNoKey('cameraWindowRecord');
  });

  testWidgets('会话页接线：摄像头小窗录制按钮出现；关窗先停录制；保存提示走页面 SnackBar',
      (WidgetTester tester) async {
    final FakeCameraGateway gateway = FakeCameraGateway();
    final FakeRecordingChannel channel = FakeRecordingChannel();
    addTearDown(gateway.dispose);
    addTearDown(channel.close);

    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      recordingChannel: channel,
      enterCapture: false,
    );
    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();
    expectKey('cameraWindow');
    expectNoKey('cameraWindowRecord');

    gateway.texture.value = 5;
    await tester.pump();
    expectKey('cameraWindowRecord');

    await tester.tap(_recordFinder());
    await tester.pump();
    expect(channel.startsOf(RecordingKind.camera), 1);
    expect(
      channel.startDirectories.last,
      endsWith('${Platform.pathSeparator}Videos${Platform.pathSeparator}NYCDesk'),
    );

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateRecording);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);

    await tester.tap(find.byKey(const Key('cameraWindowClose')));
    await tester.pumpAndSettle();
    expect(channel.stopsOf(RecordingKind.camera), 1,
        reason: '关摄像头窗 = 先停摄像头录制再停流');
    expect(gateway.stops, 1);
    expectNoKey('cameraWindow');

    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateIdle, path: 'C:/v/NYCDesk-camera-2.mp4');
    await tester.pump();
    await tester.pump();
    expect(find.text('已保存：C:/v/NYCDesk-camera-2.mp4'), findsOneWidget);
    await _drainSnackBars(tester);
  });

  testWidgets('会话页接线：录制中点摄像头 lane 关闭，先 recordStop(camera) 再 camera_stop',
      (WidgetTester tester) async {
    final _CallOrder order = _CallOrder();
    final _OrderCameraGateway gateway = _OrderCameraGateway(order);
    final _OrderRecordingChannel channel = _OrderRecordingChannel(order);
    addTearDown(gateway.dispose);
    addTearDown(channel.close);

    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(),
      cameraGateway: gateway,
      recordingChannel: channel,
      enterCapture: false,
    );
    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();
    expectKey('cameraWindow');

    gateway.texture.value = 6;
    await tester.pump();
    expectKey('cameraWindowRecord');
    await tester.tap(_recordFinder());
    await tester.pump();
    expect(channel.startsOf(RecordingKind.camera), 1);
    channel.emitState(RecordingKind.camera,
        state: nycdeskRecordStateRecording);
    await tester.pump();
    expect(_recordIcon(tester).icon, Icons.stop);
    expect(_recordIcon(tester).color, kDanger);

    order.calls.clear();
    await tester.tap(find.byKey(const Key('sessionLaneCamera')));
    await tester.pumpAndSettle();

    expect(order.calls, <String>['recordStop:camera', 'camera_stop'],
        reason: '关摄像头 lane 必须先停录制封装已录部分，再发 camera_stop');
    expect(channel.stopsOf(RecordingKind.camera), 1,
        reason: '停流后 _syncCameraWithLanes 不得再补一次 stop');
    expect(gateway.stops, 1);
    expectNoKey('cameraWindow');
    expect(find.byTooltip('打开摄像头（看对端）'), findsOneWidget);
  });
}

/// 小窗在测试里只画状态机结果：state=on 时纹理/占位区在，这里以占位或纹理任一见得为准。
bool controllerStateIsOn(WidgetTester tester) {
  final Finder window = find.byType(CameraWindow);
  if (window.evaluate().isEmpty) {
    return false;
  }
  final CameraWindow widget = tester.widget<CameraWindow>(window.first);
  return widget.controller.state == CameraState.on;
}
