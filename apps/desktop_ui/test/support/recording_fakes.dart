// 录像通道的测试假实现（FFI v1.37 的 RecordingChannel）。
//
// 与 privacy_fakes.dart 同一条纪律：**不模拟任何状态机**。上游是 DLL，它只说"原生回了
// 什么"；假实现只提供 emitState / retained 快照，让测试自己决定回什么 —— 这样"按钮
// 等事件才变"这条判据才真的是在测产品代码，而不是在测一份与产品同构的假逻辑。

import 'dart:async';

import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/native/ffi.dart';

class FakeRecordingChannel implements RecordingChannel {
  FakeRecordingChannel({
    this.recordingSupported = true,
    this.recordingAvailable = true,
    Map<RecordingKind, RecordingStatusSnapshot>? retained,
    Map<RecordingKind, String>? retainedMessages,
    Map<RecordingKind, String>? retainedPaths,
  })  : _retained = retained ?? <RecordingKind, RecordingStatusSnapshot>{},
        _messages = retainedMessages ?? <RecordingKind, String>{},
        _paths = retainedPaths ?? <RecordingKind, String>{};

  @override
  bool recordingSupported;
  @override
  bool recordingAvailable;

  final Map<RecordingKind, RecordingStatusSnapshot> _retained;
  final Map<RecordingKind, String> _messages;
  final Map<RecordingKind, String> _paths;

  final List<RecordingKind> startKinds = <RecordingKind>[];
  final List<String> startDirectories = <String>[];
  final List<RecordingKind> stopKinds = <RecordingKind>[];
  int startResult = nycdeskOk;
  int stopResult = nycdeskOk;

  int startsOf(RecordingKind kind) => startKinds.where((k) => k == kind).length;
  int stopsOf(RecordingKind kind) => stopKinds.where((k) => k == kind).length;

  final StreamController<RecordingStateEvent> _states =
      StreamController<RecordingStateEvent>.broadcast();

  /// 模拟原生事件 22 后的快照 + 文案 + 路径（真实路径由 FfiDesktopNative 读快照后派发）。
  void emitState(
    RecordingKind kind, {
    int state = nycdeskRecordStateIdle,
    int frames = 0,
    int bytes = 0,
    int durationMs = 0,
    String message = '',
    String path = '',
  }) {
    final RecordingStatusSnapshot snapshot = RecordingStatusSnapshot(
      state: state,
      frames: frames,
      bytes: bytes,
      durationMs: durationMs,
    );
    _retained[kind] = snapshot;
    _messages[kind] = message;
    _paths[kind] = path;
    _states.add(RecordingStateEvent(
      kind: kind,
      snapshot: snapshot,
      message: message,
      path: path,
    ));
  }

  @override
  int recordStart({required RecordingKind kind, required String directory}) {
    startKinds.add(kind);
    startDirectories.add(directory);
    return startResult;
  }

  @override
  int recordStop(RecordingKind kind) {
    stopKinds.add(kind);
    return stopResult;
  }

  @override
  RecordingStatusSnapshot? recordStatus(RecordingKind kind) => _retained[kind];

  @override
  String recordMessage(RecordingKind kind) => _messages[kind] ?? '';

  @override
  String recordPath(RecordingKind kind) => _paths[kind] ?? '';

  @override
  Stream<RecordingStateEvent> get recordingStateEvents => _states.stream;

  Future<void> close() async {
    await _states.close();
  }
}
