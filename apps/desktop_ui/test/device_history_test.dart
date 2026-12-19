// 「成功连接过的设备」的存储层：去重、排序、上限、坏文件回落。
//
// 这些是纯值逻辑，能在没有窗口的情况下断言——而它们恰恰是最容易悄悄错的地方
// （同名同址不合并 = 列表越来越长；排序写在界面 = 两处判据分叉）。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';

import 'support/device_history_fakes.dart';

void main() {
  group('去重与合并', () {
    test('同名同址：更新最近连接时间与配对码，不新增行', () {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(lastConnectedAt: DateTime(2026, 12, 18, 10)))
          .record(deviceEntry(code: 'ZZZZ9999', lastConnectedAt: DateTime(2026, 12, 19, 11)));

      expect(history.entries, hasLength(1));
      expect(history.entries.single.code, 'ZZZZ9999');
      expect(history.entries.single.lastConnectedAt, DateTime(2026, 12, 19, 11));
    });

    test('同址不同名：按"同名同址"的口径保留两条', () {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(deviceName: '书房台机'))
          .record(deviceEntry(deviceName: 'Office-PC'));
      expect(history.entries, hasLength(2),
          reason: '用户口径是"同名同址"：名字不同就是两台，哪怕地址一样');
    });

    test('对端没报名字：同址只留一条，且不把已有名字擦掉', () {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(deviceName: '书房台机'))
          .record(deviceEntry(deviceName: '', lastConnectedAt: DateTime(2026, 12, 19, 12)));

      expect(history.entries, hasLength(1));
      expect(history.entries.single.deviceName, '书房台机');
      expect(history.entries.single.lastConnectedAt, DateTime(2026, 12, 19, 12));
    });

    test('最近连接在前：新记录插到最上面，旧记录保持原有顺序', () {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(host: '10.0.0.1', lastConnectedAt: DateTime(2026, 12, 17, 9)))
          .record(deviceEntry(host: '10.0.0.2', lastConnectedAt: DateTime(2026, 12, 18, 9)))
          .record(deviceEntry(host: '10.0.0.3', lastConnectedAt: DateTime(2026, 12, 19, 9)));

      expect(
        history.entries.map((DeviceHistoryEntry e) => e.host).toList(),
        <String>['10.0.0.3', '10.0.0.2', '10.0.0.1'],
      );
    });

    test('上限：超过 32 条丢最久没连的那条', () {
      DeviceHistory history = const DeviceHistory();
      for (int i = 0; i < kDeviceHistoryMaxEntries + 3; ++i) {
        history = history.record(
          deviceEntry(host: '10.0.0.$i', lastConnectedAt: DateTime(2026, 12, 19, 9, i)),
        );
      }
      expect(history.entries, hasLength(kDeviceHistoryMaxEntries));
      expect(history.entries.first.host, '10.0.0.${kDeviceHistoryMaxEntries + 2}',
          reason: '最新的在最前');
      expect(history.entries.last.host, '10.0.0.3', reason: '三条最旧的被挤掉了');
    });

    test('删一条只删那一条；清空后为空', () {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(host: '10.0.0.1'))
          .record(deviceEntry(host: '10.0.0.2'));
      final DeviceHistory afterRemove = history.remove('设备 A|10.0.0.1:3389');
      expect(afterRemove.entries.single.host, '10.0.0.2');
      expect(history.cleared().isEmpty, isTrue);
    });
  });

  group('落盘格式', () {
    test('往返：字段全保留（含是否经信令、服务器、配对码）', () {
      final DeviceHistory history = const DeviceHistory().record(
        deviceEntry(
          deviceName: '书房台机',
          code: 'A1B2C3D4',
          viaSignaling: true,
          signalingServer: 'sig.example.com:9443',
          lastConnectedAt: DateTime(2026, 12, 19, 9, 41),
        ),
      );
      final DeviceHistory back = DeviceHistory.decode(history.encode());
      final DeviceHistoryEntry entry = back.entries.single;
      expect(entry.deviceName, '书房台机');
      expect(entry.address, '127.0.0.1:3389');
      expect(entry.code, 'A1B2C3D4');
      expect(entry.viaSignaling, isTrue);
      expect(entry.signalingServer, 'sig.example.com:9443');
      expect(entry.lastConnectedAt, DateTime(2026, 12, 19, 9, 41));
    });

    test('坏 JSON：回落成空表', () {
      expect(DeviceHistory.decode('{not json').isEmpty, isTrue);
    });

    test('一条坏记录被丢掉，其余照读', () {
      const String text = '''
{
  "schema": 1,
  "devices": [
    {"device_name": "好设备", "host": "10.0.0.1", "port": 3389, "code": "ABCD1234",
     "last_connected_at": "2026-12-19T01:41:00Z", "via_signaling": false},
    {"device_name": "坏端口", "host": "10.0.0.2", "port": 0, "code": "X",
     "last_connected_at": "2026-12-19T01:41:00Z"},
    {"device_name": "坏时间", "host": "10.0.0.3", "port": 3389, "last_connected_at": "不是时间"}
  ]
}
''';
      expect(DeviceHistory.decode(text).entries.single.deviceName, '好设备');
    });
  });

  group('文件存储', () {
    late Directory dir;

    setUp(() async {
      dir = await Directory.systemTemp.createTemp('nycdesk-device-history-');
    });

    tearDown(() async {
      if (await dir.exists()) {
        await dir.delete(recursive: true);
      }
    });

    test('写进文件、再读回来是同一条；文件不存在时是空表', () async {
      final FileDeviceHistoryStore store = FileDeviceHistoryStore(
        paths: DeviceHistoryPaths(path: '${dir.path}${Platform.pathSeparator}device-history.json'),
      );
      expect((await store.load()).isEmpty, isTrue);

      final DeviceHistory history =
          const DeviceHistory().record(deviceEntry(lastConnectedAt: DateTime(2026, 12, 19, 9, 41)));
      await store.save(history);
      expect(File(store.paths.path).existsSync(), isTrue);

      final DeviceHistory back = await store.load();
      expect(back.entries.single.address, '127.0.0.1:3389');
      expect(store.lastWarning, isNull);
    });

    test('坏文件：读成空表并留下警告，不抛异常', () async {
      final String path = '${dir.path}${Platform.pathSeparator}device-history.json';
      await File(path).writeAsString('{oops');
      final FileDeviceHistoryStore store = FileDeviceHistoryStore(paths: DeviceHistoryPaths(path: path));
      expect((await store.load()).isEmpty, isTrue);
      expect(store.lastWarning, contains('不是合法 JSON'));
    });

    test('未知 schema：读成空表并说明只认哪一版（不猜新格式）', () async {
      final String path = '${dir.path}${Platform.pathSeparator}device-history.json';
      await File(path).writeAsString('{"schema": 99, "devices": []}');
      final FileDeviceHistoryStore store = FileDeviceHistoryStore(paths: DeviceHistoryPaths(path: path));
      expect((await store.load()).isEmpty, isTrue);
      expect(store.lastWarning, contains('schema=99'));
    });
  });

  test('时刻写成 12-19 09:41（本地时区）', () {
    expect(deviceHistoryTimestamp(DateTime(2026, 12, 19, 9, 41)), '12-19 09:41');
  });
}
