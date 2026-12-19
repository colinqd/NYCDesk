// 信令服务器列表的规则单测（规格 §1 每条规则一个用例），以及真实文件 IO 的落盘/迁移。
//
// 这一层就是读写磁盘的那一层，所以这里不拿内存替身测它——替身会把被测对象短路。
// 每条用例都自带临时目录，结束即删（不留持久状态）。

import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers_controller.dart';

import 'support/fixtures.dart';

/// 一个合法 pin（测试自己造，不是仓库里的生产值）。
String pin() => hexPin('ab');

final DateTime t0 = DateTime.utc(2026, 12, 8, 5, 0);

SignalingServerEntry server(String addr, {String? pinText, String? name}) =>
    SignalingServerEntry(addr: addr, pin: pinText ?? pin(), name: name ?? '');

void main() {
  group('地址与 pin 的形状', () {
    test('host:port 合法，缺端口 / 端口越界 / 带 scheme 都不合法', () {
      expect(isValidSignalingAddress('signal.example.com:8443'), isTrue);
      expect(isValidSignalingAddress('1.2.3.4:1'), isTrue);
      expect(isValidSignalingAddress('1.2.3.4:65535'), isTrue);
      expect(isValidSignalingAddress('1.2.3.4'), isFalse);
      expect(isValidSignalingAddress('1.2.3.4:0'), isFalse);
      expect(isValidSignalingAddress('1.2.3.4:65536'), isFalse);
      expect(isValidSignalingAddress('https://1.2.3.4:8443'), isFalse);
      expect(isValidSignalingAddress(''), isFalse);
    });

    test('pin 只认 64 位十六进制，大小写都行', () {
      expect(isValidSignalingPin(pin()), isTrue);
      expect(isValidSignalingPin(hexPin('AB').toUpperCase()), isTrue);
      expect(isValidSignalingPin('abcd'), isFalse);
      expect(isValidSignalingPin('g' * 64), isFalse);
      expect(isValidSignalingPin(''), isFalse);
    });
  });

  group('探测结论的保存与往返（人审 NYCD-297）', () {
    test('upsert 覆盖一条时保留探测结论与时刻（逐字段抄写最容易漏）', () {
      final SignalingServerList list = SignalingServerList.empty.upsert(
        SignalingServerEntry(
          addr: 'a.example.com:1',
          lastProbe: SignalingProbeOutcome.unreachable,
          lastProbeAt: '2026-12-19T04:32:00.000Z',
        ),
        now: t0,
      );
      // 同名再存一次（比如用户改了个名字）不许把结论抹成空白。
      final SignalingServerList again = list.upsert(
        SignalingServerEntry(name: '生产', addr: 'a.example.com:1'),
        now: t0,
      );
      final SignalingServerEntry entry = again.servers.single;
      expect(entry.name, '生产');
      expect(entry.lastProbe, SignalingProbeOutcome.unreachable);
      expect(entry.lastProbeAt, '2026-12-19T04:32:00.000Z');
      expect(entry.pinStatus, contains('连不上这台服务器'));
    });

    test('toJson → decode 往返：结论与时刻都还在，文案不变', () {
      final SignalingServerList list = SignalingServerList.empty.upsert(
        SignalingServerEntry(
          addr: 'a.example.com:1',
          lastProbe: SignalingProbeOutcome.noIdentity,
          lastProbeAt: '2026-12-19T04:32:00.000Z',
        ),
        now: t0,
      );
      final SignalingServerList decoded = SignalingServerList.decode(list.encode()).list;
      final SignalingServerEntry entry = decoded.servers.single;
      expect(entry.lastProbe, SignalingProbeOutcome.noIdentity);
      expect(entry.lastProbeAt, '2026-12-19T04:32:00.000Z');
      expect(entry.pinStatus, list.servers.single.pinStatus);
    });
  });

  group('显示与可选性', () {
    test('name 为空时显示 addr；有 name 时显示 name，副标题仍是 addr + pin 状态', () {
      expect(server('a.example.com:1').title, 'a.example.com:1');
      expect(server('a.example.com:1', name: '  生产  ').title, '生产');
      expect(server('a.example.com:1').pinStatus, '已固定服务端身份');
      // 2026-12-19：一句「未确认身份」在三种失败面前长得一模一样，用户只能干看着。
      // 现在按探测结论分级，每条都带下一步。
      expect(const SignalingServerEntry(addr: 'a.example.com:1').pinStatus,
          '待确认：点编辑保存即可当面确认服务器身份');
    });

    test('身份状态按探测结论分级：连不上 / 没身份 / 待确认，三条人话各不相同', () {
      String statusOf(SignalingProbeOutcome outcome) => SignalingServerEntry(
            addr: 'a.example.com:1',
            lastProbe: outcome,
          ).pinStatus;

      expect(statusOf(SignalingProbeOutcome.unreachable),
          '连不上这台服务器：请检查地址/端口是否正确、服务器是否在线');
      expect(statusOf(SignalingProbeOutcome.noIdentity),
          '服务器未提供有效身份：请确认这是 NYCDesk 信令服务');
      expect(statusOf(SignalingProbeOutcome.unconfirmed),
          '待确认：点编辑保存即可当面确认服务器身份');
      // 有了身份之后，上面那些失败结论不再出现在副标题里。
      expect(
        SignalingServerEntry(
          addr: 'a.example.com:1',
          pin: hexPin('ab'),
          lastProbe: SignalingProbeOutcome.unreachable,
        ).pinStatus,
        '已固定服务端身份',
      );
    });

    test('没有 pin 的条目能被保存，但不能被选中，并给出明确理由', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(const SignalingServerEntry(addr: 'a.example.com:1'), now: t0);
      expect(list.length, 1, reason: '无 pin 也可以存下来（先记地址，pin 待补）');
      expect(list.selected, isNull);
      expect(list.canSelect('a.example.com:1'), isFalse);
      expect(list.refusalFor('a.example.com:1'), kSignalingMissingPinReason);
      // 拒绝理由与条目副标题同源同措辞：同一个状态在界面上只有一种说法。
      expect(list.refusalFor('a.example.com:1'), list.servers.single.pinStatus);
      // select 原样返回：不静默地"选中一个不校验身份的服务器"。
      expect(list.select('a.example.com:1', now: t0).selected, isNull);
    });

    test('选中一台有 pin 的：selected 存 addr（不是下标），并刷新最近使用', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('a.example.com:1'), now: t0)
          .upsert(server('b.example.com:2'), now: t0.add(const Duration(minutes: 1)))
          .select('a.example.com:1', now: t0.add(const Duration(minutes: 2)));
      expect(list.selected, 'a.example.com:1');
      expect(list.selectedEntry?.addr, 'a.example.com:1');
      expect(list.servers.first.addr, 'a.example.com:1', reason: '刚用过的那台在最上面');
    });
  });

  group('顺序与上限', () {
    test('按 last_used 降序；没有 last_used 的排在有过记录的后面', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('old.example.com:1'), now: t0)
          .upsert(server('new.example.com:2'), now: t0.add(const Duration(hours: 1)))
          .upsert(const SignalingServerEntry(addr: 'never.example.com:3', pin: ''), now: t0);
      expect(list.servers.map((SignalingServerEntry e) => e.addr).toList(), <String>[
        'new.example.com:2',
        'old.example.com:1',
        // 从没用过的 last_used 是 null，排在有过记录的后面。
        'never.example.com:3',
      ]);
    });

    test('最多 16 台：第 17 台进来时丢最久没用的那台', () {
      SignalingServerList list = SignalingServerList.empty;
      for (int index = 0; index < kMaxSignalingServers; ++index) {
        list = list.upsert(server('s$index.example.com:1'), now: t0.add(Duration(minutes: index)));
      }
      expect(list.length, kMaxSignalingServers);
      list = list.upsert(server('extra.example.com:1'), now: t0.add(const Duration(hours: 1)));
      expect(list.length, kMaxSignalingServers);
      expect(list.contains('s0.example.com:1'), isFalse, reason: '最久没用的那台被挤掉');
      expect(list.contains('extra.example.com:1'), isTrue);
    });
  });

  group('删除与选中回落', () {
    test('删掉当前选中项：选中落到表里最近使用的那台', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('older.example.com:1'), now: t0)
          .upsert(server('newer.example.com:2'), now: t0.add(const Duration(minutes: 5)))
          .select('newer.example.com:2', now: t0.add(const Duration(minutes: 6)))
          .remove('newer.example.com:2');
      expect(list.selected, 'older.example.com:1');
      expect(list.length, 1);
    });

    test('删掉非当前项：选中不变', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('a.example.com:1'), now: t0)
          .upsert(server('b.example.com:2'), now: t0.add(const Duration(minutes: 1)))
          .select('a.example.com:1', now: t0.add(const Duration(minutes: 2)))
          .remove('b.example.com:2');
      expect(list.selected, 'a.example.com:1');
    });

    test('删到空表：selected = null', () {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('a.example.com:1'), now: t0)
          .select('a.example.com:1', now: t0)
          .remove('a.example.com:1');
      expect(list.isEmpty, isTrue);
      expect(list.selected, isNull);
      expect(list.selectedEntry, isNull);
    });

    test('编辑把 pin 清空：那台立刻不再是选中项（选中的条目必须有 pin）', () {
      final SignalingServerList selected = SignalingServerList.empty
          .upsert(server('a.example.com:1'), now: t0)
          .select('a.example.com:1', now: t0);
      final SignalingServerList stripped = selected
          .upsert(const SignalingServerEntry(addr: 'a.example.com:1'), now: t0);
      expect(stripped.selected, isNull);
      expect(stripped.contains('a.example.com:1'), isTrue);
    });
  });

  group('坏文件当空表（读永不抛）', () {
    test('非 JSON / 未知 schema / servers 不是数组都回空表 + 一条原因', () {
      for (final String text in <String>[
        '{oops',
        '[]',
        '{"schema": 2, "servers": []}',
        '{"schema": 1, "servers": "nope"}',
        '{"servers": []}',
      ]) {
        final ({SignalingServerList list, String? warning}) decoded =
            SignalingServerList.decode(text);
        expect(decoded.list.isEmpty, isTrue, reason: text);
        expect(decoded.warning, isNotNull, reason: text);
      }
    });

    test('单条读不懂只丢那条；pin 写成非 64 hex 的整条丢弃（不静默降级成"没有 pin"）', () {
      final String text = jsonEncode(<String, Object?>{
        'schema': 1,
        'selected': 'good.example.com:1',
        'servers': <Object?>[
          <String, Object?>{'addr': 'good.example.com:1', 'pin': pin()},
          <String, Object?>{'addr': 'bad-addr', 'pin': pin()},
          <String, Object?>{'addr': 'bad-pin.example.com:2', 'pin': 'abcd'},
          'not-a-map',
        ],
      });
      final ({SignalingServerList list, String? warning}) decoded =
          SignalingServerList.decode(text);
      expect(decoded.list.length, 1);
      expect(decoded.list.selected, 'good.example.com:1');
      expect(decoded.warning, contains('3 条'));
    });

    test('selected 指向不在表里的 addr：视为没有选中', () {
      final String text = jsonEncode(<String, Object?>{
        'schema': 1,
        'selected': 'gone.example.com:9',
        'servers': <Object?>[
          <String, Object?>{'addr': 'a.example.com:1', 'pin': pin()},
        ],
      });
      expect(SignalingServerList.decode(text).list.selected, isNull);
    });

    test('selected 指向没有 pin 的那台：同样视为没有选中', () {
      final String text = jsonEncode(<String, Object?>{
        'schema': 1,
        'selected': 'a.example.com:1',
        'servers': <Object?>[
          <String, Object?>{'addr': 'a.example.com:1'},
        ],
      });
      expect(SignalingServerList.decode(text).list.selected, isNull);
    });
  });

  group('落盘（真实文件 IO）', () {
    late Directory dir;
    late SignalingServerListStore store;

    String pathOf() => '${dir.path}${Platform.pathSeparator}signaling-servers.json';

    setUp(() {
      dir = tempDirForTest('nycdesk-signaling-servers-');
      store = SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf()));
    });

    test('写出去再读回来是同一张表（含选中项，两个独立实例）', () async {
      final SignalingServerList list = SignalingServerList.empty
          .upsert(server('a.example.com:1', name: '生产'), now: t0)
          .select('a.example.com:1', now: t0);
      await store.save(list);

      final SignalingServerList restored =
          await SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf())).load();
      expect(restored.selected, 'a.example.com:1');
      expect(restored.servers.single.name, '生产');
      expect(restored.servers.single.pin, pin());
    });

    test('坏文件：按空表读 + 警告 + 原文件留一份 .bak', () async {
      File(pathOf()).writeAsStringSync('{oops');
      final SignalingServerList list = await store.load();
      expect(list.isEmpty, isTrue);
      expect(store.lastWarning, contains('不是合法 JSON'));
      expect(File('${pathOf()}.bak').readAsStringSync(), '{oops');
      // 原文件还在（读不覆盖用户数据）。
      expect(File(pathOf()).existsSync(), isTrue);
    });

    test('已有 .bak 时不拿新的坏内容盖掉更早那份', () async {
      File('${pathOf()}.bak').writeAsStringSync('{"schema":1,"servers":[]}');
      File(pathOf()).writeAsStringSync('{oops');
      await store.load();
      expect(File('${pathOf()}.bak').readAsStringSync(), '{"schema":1,"servers":[]}');
    });

    test('文件不存在 = 空表，不报错不留警告', () async {
      final SignalingServerList list = await store.load();
      expect(list.isEmpty, isTrue);
      expect(store.lastWarning, isNull);
      expect(store.fileExists, isFalse);
    });
  });

  group('迁移：旧 signaling-last.json 只导入一次', () {
    late Directory dir;
    late SignalingServerListStore store;

    String pathOf() => '${dir.path}${Platform.pathSeparator}signaling-servers.json';

    setUp(() {
      dir = tempDirForTest('nycdesk-signaling-migrate-');
      store = SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf()));
    });

    void writeLegacy(String address) {
      File('${dir.path}${Platform.pathSeparator}signaling-last.json').writeAsStringSync(
        SignalingServerMemory(address: address).encode(),
      );
    }

    test('① 旧地址 == 建议值地址：导入时带上建议值的 pin，并选为当前（升级后继续用）', () async {
      writeLegacy('signal.example.com:8443');
      await store.load();
      final SignalingLegacyImport? imported = await store.importLegacyAddress(
        suggestion: SignalingSuggestion(addr: 'signal.example.com:8443', pin: pin()),
      );
      expect(imported?.address, 'signal.example.com:8443');
      expect(imported?.pinned, isTrue);
      expect(imported?.selected, isTrue);

      final SignalingServerList migrated =
          await SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf())).load();
      expect(migrated.length, 1);
      expect(migrated.servers.single.pin, pin(), reason: 'pin 必须一起搬过来，否则升级即失效');
      expect(migrated.selected, 'signal.example.com:8443');
      expect(migrated.canSelect('signal.example.com:8443'), isTrue);
    });

    test('② 旧地址 != 建议值地址：pin 留空、不可选、没有选中，建议值仍是"还没保存"', () async {
      writeLegacy('legacy.example.com:9443');
      await store.load();
      final SignalingLegacyImport? imported = await store.importLegacyAddress(
        suggestion: SignalingSuggestion(addr: 'signal.example.com:8443', pin: pin()),
      );
      expect(imported?.pinned, isFalse);
      expect(imported?.selected, isFalse);

      final SignalingServerList migrated =
          await SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf())).load();
      expect(migrated.servers.single.hasPin, isFalse);
      expect(migrated.canSelect('legacy.example.com:9443'), isFalse);
      expect(migrated.selected, isNull);
    });

    test('③ 列表里已有该 addr：不再显示同地址的「建议值 · 还没保存」行', () async {
      final Directory dir2 = tempDirForTest('nycdesk-signaling-dedupe-');
      final SignalingServersController controller = SignalingServersController(
        store: SignalingServerListStore(
          paths: SignalingServerListPaths(
            path: '${dir2.path}${Platform.pathSeparator}signaling-servers.json',
          ),
        ),
        suggestion: SignalingSuggestion(addr: 'signal.example.com:8443', pin: pin()),
      );
      await controller.load();
      expect(controller.hasUnsavedSuggestion, isTrue, reason: '还没保存时那一行要在');

      await controller.upsert(SignalingServerEntry(
        addr: 'signal.example.com:8443',
        pin: pin(),
      ));
      expect(
        controller.hasUnsavedSuggestion,
        isFalse,
        reason: '同地址已经在表里：再显示建议值就会让用户存出两台同地址的服务器',
      );
      expect(controller.list.servers.where((SignalingServerEntry e) => e.addr == 'signal.example.com:8443').length, 1);
    });

    test('导过一次就不再导：用户删掉那台之后，重启不会把它塞回来', () async {
      writeLegacy('legacy.example.com:9443');
      await store.load();
      await store.importLegacyAddress();
      await store.save(SignalingServerList.empty); // 用户删空了

      final SignalingServerListStore next =
          SignalingServerListStore(paths: SignalingServerListPaths(path: pathOf()));
      await next.load();
      expect(await next.importLegacyAddress(), isNull);
      expect(next.current?.isEmpty, isTrue);
    });

    test('旧文件没有地址 / 地址不合法：不导入，也不写新文件', () async {
      File('${dir.path}${Platform.pathSeparator}signaling-last.json')
          .writeAsStringSync('{"schema": 1}');
      await store.load();
      expect(await store.importLegacyAddress(), isNull);
      expect(File(pathOf()).existsSync(), isFalse);
    });
  });

  group('路径：与服务器簿同目录（复用 sibling，不切字符串）', () {
    test('Windows 形态：%APPDATA%\\nycdesk\\signaling-servers.json', () {
      if (!Platform.isWindows) {
        return;
      }
      const String appData = r'C:\Users\DHL\AppData\Roaming';
      final SignalingServerListPaths paths =
          SignalingServerListPaths.forCurrentPlatform(<String, String>{'APPDATA': appData});
      expect(
        paths.path,
        '$appData${Platform.pathSeparator}nycdesk${Platform.pathSeparator}signaling-servers.json',
      );
    });

    test('与 servers.json 落在同一个目录（两份判据不许漂移）', () {
      final ServerBookPaths book = ServerBookPaths.forCurrentPlatform();
      final SignalingServerListPaths servers = SignalingServerListPaths.forCurrentPlatform();
      expect(File(servers.path).parent.path, File(book.path).parent.path);
      expect(File(servers.path).uri.pathSegments.last, 'signaling-servers.json');
    });
  });

  group('控制器：状态与建议值', () {
    test('建议值不入库：没保存时只多一行「建议值」，保存后不再依赖它', () async {
      final Directory dir = tempDirForTest('nycdesk-signaling-suggestion-');
      final SignalingServersController controller = SignalingServersController(
        store: SignalingServerListStore(
          paths: SignalingServerListPaths(
            path: '${dir.path}${Platform.pathSeparator}signaling-servers.json',
          ),
        ),
        suggestion: SignalingSuggestion(addr: 'suggested.example.com:1', pin: pin()),
      );
      await controller.load();
      expect(controller.list.isEmpty, isTrue);
      expect(controller.hasUnsavedSuggestion, isTrue);
      expect(controller.selectedAddress, isNull);

      await controller.saveSuggestion();
      expect(controller.list.contains('suggested.example.com:1'), isTrue);
      expect(controller.hasUnsavedSuggestion, isFalse);
      // 保存的是普通记录：能选中，且仍然必须带 pin。
      expect(controller.canSelect('suggested.example.com:1'), isTrue);
    });

    test('升级现场：旧 signaling-last.json 与 signaling.json 是同一台 → load 后直接可用且已选中', () async {
      // 2026-12-08 现场：升级前被控端注册到 signaling.json 那台（pin 也来自它），
      // 旧版只把地址记在 signaling-last.json 里。升级后的 controller.load() 必须
      // 直接产出"有 pin + 已选中"的一台，否则被控端不再注册、外网连不上。
      final Directory dir = tempDirForTest('nycdesk-signaling-upgrade-');
      const String addr = 'signal.example.com:8443';
      File('${dir.path}${Platform.pathSeparator}signaling-last.json').writeAsStringSync(
        SignalingServerMemory(address: addr).encode(),
      );
      final SignalingServersController controller = SignalingServersController(
        store: SignalingServerListStore(
          paths: SignalingServerListPaths(
            path: '${dir.path}${Platform.pathSeparator}signaling-servers.json',
          ),
        ),
        suggestion: SignalingSuggestion(addr: addr, pin: pin()),
      );
      await controller.load();

      expect(controller.selectedAddress, addr);
      expect(controller.list.entryFor(addr)?.pin, pin());
      expect(controller.hasUnsavedSuggestion, isFalse, reason: '同地址已在表里，不再出建议值行');
      expect(controller.warning, contains('已从旧的'));
      expect(controller.warning, contains('pin'));
    });

    test('选中无 pin 的服务器的请求被拒：返回 false、表不动、理由可读', () async {
      final Directory dir = tempDirForTest('nycdesk-signaling-select-');
      final SignalingServersController controller = SignalingServersController(
        store: SignalingServerListStore(
          paths: SignalingServerListPaths(
            path: '${dir.path}${Platform.pathSeparator}signaling-servers.json',
          ),
        ),
      );
      await controller.load();
      await controller.upsert(const SignalingServerEntry(addr: 'nopin.example.com:1'));
      expect(await controller.select('nopin.example.com:1'), isFalse);
      expect(controller.selectedAddress, isNull);
      expect(controller.refusalFor('nopin.example.com:1'), kSignalingMissingPinReason);
    });
  });
}
