// 连接记录与在线探测的测试夹具。
//
// 为什么集中放这里：连接记录卡（widget）与连接页（集成）用的是同一套替身，
// 而复制门禁会把每个文件里再贴一遍的骨架算成重复。夹具不含断言。
//
// 纪律与 pairing_fakes.dart 相同：替身只说"这次探测的答案是什么"，
// 不模拟轮询节奏——节奏归产品代码，测试只数调用次数。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_online.dart';

/// 内存版连接记录表：widget 测试跑在 FakeAsync 里，真实文件 IO 的 await 永远不会完成。
class FakeDeviceHistoryStore implements DeviceHistoryStore {
  FakeDeviceHistoryStore([this._history = const DeviceHistory()]);

  DeviceHistory _history;
  int saves = 0;
  String? lastWarning;

  DeviceHistory get history => _history;

  @override
  Future<DeviceHistory> load() async => _history;

  @override
  Future<void> save(DeviceHistory history) async {
    saves++;
    _history = history;
  }
}

/// 按调用顺序播报结论的假探测；[answers] 用完后重复最后一条。
class FakeDeviceProbe {
  FakeDeviceProbe([List<DeviceOnlineState>? answers])
      : _answers = answers ?? <DeviceOnlineState>[DeviceOnlineState.online];

  final List<DeviceOnlineState> _answers;
  final List<DeviceHistoryEntry> calls = <DeviceHistoryEntry>[];

  int get callsCount => calls.length;

  Future<DeviceOnlineState> call(DeviceHistoryEntry entry) async {
    final int index = calls.length < _answers.length ? calls.length : _answers.length - 1;
    calls.add(entry);
    return _answers[index];
  }
}

/// 一条测试记录：默认直连、刚连上。
DeviceHistoryEntry deviceEntry({
  String deviceName = '设备 A',
  String host = '127.0.0.1',
  int port = 3389,
  String code = 'A1B2C3D4',
  DateTime? lastConnectedAt,
  bool viaSignaling = false,
  String? signalingServer,
}) =>
    DeviceHistoryEntry(
      deviceName: deviceName,
      host: host,
      port: port,
      code: code,
      lastConnectedAt: lastConnectedAt ?? DateTime(2026, 12, 19, 9, 41),
      viaSignaling: viaSignaling,
      signalingServer: signalingServer,
    );
