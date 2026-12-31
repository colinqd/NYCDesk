import 'dart:async';
import 'dart:ffi';
import 'dart:typed_data';

import 'package:ffi/ffi.dart' show calloc;
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

/// 只记录调用的假 [NycdeskFfi]：不加载 DLL，验证 v1.37 录像绑定与事件 22 派发。
class _FakeFfi implements NycdeskFfi {
  bool recordSupported = true;
  int recordAvailableValue = 1;
  int startResult = nycdeskOk;
  int stopResult = nycdeskOk;
  final Map<int, RecordingStatusSnapshot> statusByKind =
      <int, RecordingStatusSnapshot>{};
  final Map<int, String> messageByKind = <int, String>{};
  final Map<int, String> pathByKind = <int, String>{};
  final List<Invocation> calls = <Invocation>[];

  @override
  bool get supportsRecording => recordSupported;

  @override
  dynamic noSuchMethod(Invocation invocation) {
    final Symbol name = invocation.memberName;
    calls.add(invocation);
    if (name == #create) {
      return Pointer<Void>.fromAddress(0x1000);
    }
    if (name == #setEventCallback || name == #inputEnable || name == #inputForwardRelative) {
      return 0;
    }
    if (name == #recordAvailable) {
      return recordAvailableValue;
    }
    if (name == #recordStart) {
      return startResult;
    }
    if (name == #recordStop) {
      return stopResult;
    }
    if (name == #recordStatus) {
      final int kind = invocation.positionalArguments[1] as int;
      return statusByKind[kind];
    }
    if (name == #recordMessage) {
      final int kind = invocation.positionalArguments[1] as int;
      return messageByKind[kind] ?? '';
    }
    if (name == #recordPath) {
      final int kind = invocation.positionalArguments[1] as int;
      return pathByKind[kind] ?? '';
    }
    if (name == #abiVersion) {
      return 0x00010025;
    }
    return null;
  }
}

void main() {
  test('NycdeskRecordingStatus 布局：sizeof=32，frames 是 uint64（偏移 8）', () {
    expect(sizeOf<NycdeskRecordingStatus>(), 32);
    final Pointer<NycdeskRecordingStatus> raw = calloc<NycdeskRecordingStatus>();
    try {
      raw.ref.frames = 0x1122334455667788;
      final Uint8List bytes = raw.cast<Uint8>().asTypedList(32);
      expect(
        bytes.sublist(8, 16),
        <int>[0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11],
        reason: 'Captain 任务书/NYCD-499 最终头文件：frames 是 uint64_t，位于偏移 8',
      );
    } finally {
      calloc.free(raw);
    }
  });

  test('录像导出转发：kind/目录原样到 FFI，快照/文案/路径从 FFI 取', () {
    final _FakeFfi ffi = _FakeFfi();
    ffi.statusByKind[0] = const RecordingStatusSnapshot(
      state: nycdeskRecordStateRecording,
      frames: 9,
      bytes: 8192,
      durationMs: 640,
    );
    ffi.messageByKind[0] = '';
    ffi.pathByKind[0] = 'C:/v/NYCDesk-screen-9.mp4';
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    addTearDown(native.dispose);

    expect(native.recordingSupported, isTrue);
    expect(native.recordingAvailable, isTrue);

    expect(native.recordStart(kind: RecordingKind.desktop, directory: 'C:/v/NYCDesk'),
        nycdeskOk);
    final Invocation start =
        ffi.calls.lastWhere((Invocation i) => i.memberName == #recordStart);
    expect(start.namedArguments[#kind], 0, reason: 'kind=desktop 走 wire 0');
    expect(start.namedArguments[#directory], 'C:/v/NYCDesk');

    expect(native.recordStop(RecordingKind.camera), nycdeskOk);
    final Invocation stop =
        ffi.calls.lastWhere((Invocation i) => i.memberName == #recordStop);
    expect(stop.positionalArguments[1], 1, reason: 'kind=camera 走 wire 1');

    final RecordingStatusSnapshot? snapshot = native.recordStatus(RecordingKind.desktop);
    expect(snapshot?.state, nycdeskRecordStateRecording);
    expect(snapshot?.frames, 9);
    expect(snapshot?.bytes, 8192);
    expect(snapshot?.durationMs, 640);
    expect(native.recordPath(RecordingKind.desktop), 'C:/v/NYCDesk-screen-9.mp4');
    expect(native.recordMessage(RecordingKind.desktop), '');
  });

  test('事件 22 派发：两路都按快照读真实值（不读已失效的 payload）', () async {
    final _FakeFfi ffi = _FakeFfi();
    ffi.statusByKind[0] = const RecordingStatusSnapshot(
        state: nycdeskRecordStateRecording, frames: 2, bytes: 100, durationMs: 80);
    ffi.statusByKind[1] = const RecordingStatusSnapshot(
        state: nycdeskRecordStateFailed, frames: 0, bytes: 0, durationMs: 0);
    ffi.messageByKind[1] = '未等到关键帧：请确认画面正在推流';
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    addTearDown(native.dispose);
    final List<RecordingStateEvent> events = <RecordingStateEvent>[];
    final StreamSubscription<RecordingStateEvent> sub =
        native.recordingStateEvents.listen(events.add);
    addTearDown(sub.cancel);

    native.debugOnNativeEvent(nycdeskEventRecordingState);
    await Future<void>.delayed(Duration.zero);

    expect(events, hasLength(2));
    final RecordingStateEvent desktop =
        events.firstWhere((e) => e.kind == RecordingKind.desktop);
    expect(desktop.snapshot.state, nycdeskRecordStateRecording);
    expect(desktop.snapshot.frames, 2);
    final RecordingStateEvent camera =
        events.firstWhere((e) => e.kind == RecordingKind.camera);
    expect(camera.snapshot.state, nycdeskRecordStateFailed);
    expect(camera.message, '未等到关键帧：请确认画面正在推流');
  });

  test('老 DLL 没有录像导出：supported/available=false，事件 22 不派发半真半假状态',
      () async {
    final _FakeFfi ffi = _FakeFfi()..recordSupported = false;
    final FfiDesktopNative native = FfiDesktopNative.forTesting(ffi);
    addTearDown(native.dispose);
    final List<RecordingStateEvent> events = <RecordingStateEvent>[];
    final StreamSubscription<RecordingStateEvent> sub =
        native.recordingStateEvents.listen(events.add);
    addTearDown(sub.cancel);

    expect(native.recordingSupported, isFalse);
    expect(native.recordingAvailable, isFalse);
    native.debugOnNativeEvent(nycdeskEventRecordingState);
    await Future<void>.delayed(Duration.zero);
    expect(events, isEmpty);
  });
}
