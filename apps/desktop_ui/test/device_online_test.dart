// 在线探测的结论层：第三种答案（查不到）与结论表的过期清理。
//
// 这两条都是"看起来对、变异之后仍然绿"的高发区（人审 NYCD-306 ⑤ 就是用它当例子）：
// 把 `retainOnly` 的实现注掉，界面级的断言照样通过，因为被删的那一行已经不在树上了。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_online.dart';

import 'support/device_history_fakes.dart';

void main() {
  group('probeDeviceOnline：信令条目查不到，不许画成离线', () {
    test('直连条目：连得上=在线，连不上=离线（真的调用了探测）', () async {
      final List<DeviceHistoryEntry> asked = <DeviceHistoryEntry>[];
      Future<bool> reach(String host, int port, {Duration? timeout}) async {
        asked.add(deviceEntry(host: host, port: port));
        return host == '10.0.0.1';
      }

      final DeviceOnlineState online =
          await probeDeviceOnline(deviceEntry(host: '10.0.0.1'), reachable: reach);
      final DeviceOnlineState offline =
          await probeDeviceOnline(deviceEntry(host: '10.0.0.2'), reachable: reach);

      expect(online, DeviceOnlineState.online);
      expect(offline, DeviceOnlineState.offline);
      expect(asked.map((DeviceHistoryEntry e) => e.host).toList(), <String>['10.0.0.1', '10.0.0.2']);
    });

    test('经信令的条目：一次都不连，答案是 unknown（不是 offline）', () async {
      int dials = 0;
      Future<bool> reach(String host, int port, {Duration? timeout}) async {
        dials++;
        return false;
      }

      final DeviceOnlineState state = await probeDeviceOnline(
        deviceEntry(viaSignaling: true, signalingServer: 'sig.example.com:9443'),
        reachable: reach,
      );

      expect(state, DeviceOnlineState.unknown,
          reason: '"查不到"是第三种答案：画成离线等于说一件没有观测过的事');
      expect(dials, 0, reason: '信令条目本机没有在线查询能力，别去连被控端地址（那条路它本来就不通）');
    });
  });

  group('DeviceOnlineTable：删掉的记录不能留着结论', () {
    DeviceProbeResult result(DeviceOnlineState state) =>
        DeviceProbeResult(state: state, checkedAt: DateTime(2026, 12, 19, 9, 41));

    test('retainOnly 丢掉已经不存在的记录', () {
      final DeviceOnlineTable table = DeviceOnlineTable();
      table.put('甲|10.0.0.1:3389', result(DeviceOnlineState.online));
      table.put('乙|10.0.0.2:3389', result(DeviceOnlineState.offline));

      table.retainOnly(<DeviceHistoryEntry>[
        deviceEntry(deviceName: '乙', host: '10.0.0.2'),
      ]);

      expect(table['甲|10.0.0.1:3389'], isNull,
          reason: '删掉的那条必须连同结论一起丢：否则同一个地址重新加回来时，'
              '界面会先拿旧结论冒充这一次的探测结果');
      expect(table['乙|10.0.0.2:3389']?.state, DeviceOnlineState.offline);
      expect(table.length, 1);
    });

    test('put 覆盖同一条的结论（轮询每次都以最新一次为准）', () {
      final DeviceOnlineTable table = DeviceOnlineTable();
      table.put('甲|10.0.0.1:3389', result(DeviceOnlineState.online));
      table.put('甲|10.0.0.1:3389', result(DeviceOnlineState.offline));
      expect(table['甲|10.0.0.1:3389']?.state, DeviceOnlineState.offline);
    });
  });
}
