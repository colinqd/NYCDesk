// 连接页上的「成功连接过的设备」：记录时机、删除/清空的二次确认、与直连地址列表的边界。
//
// 只守用户 2026-12-19 02:28 明确要的那几条口径：连上才记、同名同址合并、按最近连接排序、
// 单条删除防误触、清空全部、以及**两张列表的删除互不越界**（地址列表的删除只删目标，
// 连接记录的删除只删记录）。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';

import 'support/device_history_fakes.dart';
import 'support/device_history_harness.dart';
import 'support/expect_keys.dart';
import 'support/pairing_fakes.dart';

Future<void> connectDirect(WidgetTester tester, {String host = '127.0.0.1', String code = '123456'}) async {
  await tester.enterText(
    find.byKey(const Key('pairingConnectField')),
    '$code@$host:3389',
  );
  await tester.pump();
  await tester.tap(find.byKey(const Key('pairingSubmitButton')));
  await tester.pumpAndSettle();
}

void main() {
  group('记录时机', () {
    testWidgets('直连连上之后记一条：设备名 / 地址 / 配对码 / 最近连接', (WidgetTester tester) async {
      final FakeDeviceHistoryStore store = FakeDeviceHistoryStore();
      await pumpControllerPage(
        tester,
        responses: <Future<PairingResult> Function()>[
          () async => const PairingSuccess(kRecordedDevice),
        ],
        historyStore: store,
      );
      await connectDirect(tester);

      expect(store.saves, 1, reason: '连上就要落盘一次，否则下次打开没有这条');
      final DeviceHistoryEntry entry = store.history.entries.single;
      expect(entry.deviceName, '书房台机');
      expect(entry.address, '127.0.0.1:3389');
      expect(entry.code, '123456');
      expect(entry.viaSignaling, isFalse);
    });

    testWidgets('连不上不记：这张表是"成功连接过的设备"，不是"试过的地址"',
        (WidgetTester tester) async {
      final FakeDeviceHistoryStore store = FakeDeviceHistoryStore();
      await pumpControllerPage(tester, historyStore: store);
      await connectDirect(tester);

      expect(store.saves, 0);
      expect(store.history.isEmpty, isTrue);
    });

    testWidgets('同名同址再连一次：还是那一行，时间与配对码更新', (WidgetTester tester) async {
      final DeviceHistory before = const DeviceHistory().record(
        deviceEntry(deviceName: '书房台机', host: '127.0.0.1', code: 'OLDOLD11',
            lastConnectedAt: DateTime(2026, 12, 18, 8)),
      );
      final FakeDeviceHistoryStore store = FakeDeviceHistoryStore(before);
      await pumpControllerPage(
        tester,
        responses: <Future<PairingResult> Function()>[
          () async => const PairingSuccess(kRecordedDevice),
        ],
        historyStore: store,
      );
      await connectDirect(tester, code: 'NEWNEW22');

      expect(store.history.entries, hasLength(1));
      expect(store.history.entries.single.code, 'NEWNEW22');
      expect(store.history.entries.single.lastConnectedAt.isAfter(DateTime(2026, 12, 18, 8)), isTrue);
    });
  });

  group('列表呈现与删除', () {
    testWidgets('没有接存储时不画这张卡（不留一张永远空的表）', (WidgetTester tester) async {
      await pumpControllerPage(
        tester,
        responses: <Future<PairingResult> Function()>[() async => const PairingTimeout()],
        withHistoryStore: false,
      );
      expectNoKey('deviceHistoryCard');
    });

    testWidgets('有记录时按最近连接排序，旧的那条在下面', (WidgetTester tester) async {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(deviceName: '旧机器', host: '10.0.0.1',
              lastConnectedAt: DateTime(2026, 12, 17, 9)))
          .record(deviceEntry(deviceName: '新机器', host: '10.0.0.2',
              lastConnectedAt: DateTime(2026, 12, 19, 9)));
      await pumpControllerPage(
        tester,
        responses: <Future<PairingResult> Function()>[() async => const PairingTimeout()],
        history: history,
      );

      expectKey('deviceHistoryCard');
      expect(tester.getTopLeft(find.text('新机器')).dy,
          lessThan(tester.getTopLeft(find.text('旧机器')).dy));
    });

    testWidgets('单条删除：先问一句，确认后只删那一条并落盘', (WidgetTester tester) async {
      final DeviceHistory history = const DeviceHistory()
          .record(deviceEntry(deviceName: '甲', host: '10.0.0.1'))
          .record(deviceEntry(deviceName: '乙', host: '10.0.0.2'));
      final FakeDeviceHistoryStore store = FakeDeviceHistoryStore(history);
      await pumpControllerPage(tester, historyStore: store);

      await tester.tap(find.byKey(const Key('deviceHistoryRemove-甲|10.0.0.1:3389')));
      await tester.pumpAndSettle();
      expectKey('deviceHistoryRemoveDialog');
      await tester.tap(find.byKey(const Key('deviceHistoryRemoveConfirm')));
      await tester.pumpAndSettle();

      expect(find.text('甲'), findsNothing);
      expect(find.text('乙'), findsOneWidget);
      expect(store.saves, 1);
      expect(store.history.entries.single.deviceName, '乙');
    });

    testWidgets('单条删除：取消就什么都不动（防误触）', (WidgetTester tester) async {
      final FakeDeviceHistoryStore store =
          FakeDeviceHistoryStore(const DeviceHistory().record(deviceEntry()));
      await pumpControllerPage(tester, historyStore: store);

      await tester.tap(find.byKey(const Key('deviceHistoryRemove-设备 A|127.0.0.1:3389')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('deviceHistoryRemoveCancel')));
      await tester.pumpAndSettle();

      expect(store.saves, 0);
      expect(find.text('设备 A'), findsOneWidget);
    });

    testWidgets('清空全部：确认后回到空态并落盘；取消不动', (WidgetTester tester) async {
      final FakeDeviceHistoryStore store = FakeDeviceHistoryStore(
        const DeviceHistory()
            .record(deviceEntry(deviceName: '甲', host: '10.0.0.1'))
            .record(deviceEntry(deviceName: '乙', host: '10.0.0.2')),
      );
      await pumpControllerPage(tester, historyStore: store);

      await tester.tap(find.byKey(const Key('deviceHistoryClear')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('deviceHistoryClearCancel')));
      await tester.pumpAndSettle();
      expect(store.saves, 0, reason: '取消清空不该写盘');
      expect(find.text('甲'), findsOneWidget);

      await tester.tap(find.byKey(const Key('deviceHistoryClear')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('deviceHistoryClearConfirm')));
      await tester.pumpAndSettle();

      expect(store.history.isEmpty, isTrue);
      expectKey('deviceHistoryEmpty');
      expectNoKey('deviceHistoryClear');
    });
  });

  group('直连地址列表（用户 03:49：这一列每行要有删除）', () {
    testWidgets('每行右侧都有删除按钮；删掉那一行后列表立刻少一行、且已落盘',
        (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812),
          ServerEntry(host: '10.0.0.2', port: 7812),
        ],
        selectedAddress: '10.0.0.1:7812',
      ));
      final FakeDeviceHistoryStore history = FakeDeviceHistoryStore(
        const DeviceHistory().record(deviceEntry(deviceName: '甲', host: '10.0.0.3')),
      );
      await pumpControllerPage(tester, books: books, historyStore: history);

      expectKey('pairingRemoveServer-10.0.0.1:7812');
      expectKey('pairingRemoveServer-10.0.0.2:7812');

      await tester.tap(find.byKey(const Key('pairingRemoveServer-10.0.0.1:7812')));
      await tester.pumpAndSettle();
      expectKey('pairingRemoveServerDialog');
      await tester.tap(find.byKey(const Key('pairingRemoveServerConfirm')));
      await tester.pumpAndSettle();

      expect(find.text('10.0.0.1:7812'), findsNothing);
      expect(find.text('10.0.0.2:7812'), findsOneWidget);
      expect(books.book.servers.map((ServerEntry e) => e.address).toList(), <String>['10.0.0.2:7812']);
      expect(books.saves, greaterThan(0), reason: '删了目标就要落盘，重开还得是删过的样子');
      // 两张表互不越界：删地址不是删记录。
      expect(history.history.entries, hasLength(1));
      expect(history.saves, 0);
    });

    testWidgets('删到一条不剩：出现空态并告诉用户怎么加回来', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[ServerEntry(host: '10.0.0.9', port: 7812)],
        selectedAddress: '10.0.0.9:7812',
      ));
      await pumpControllerPage(tester, books: books);

      await tester.tap(find.byKey(const Key('pairingRemoveServer-10.0.0.9:7812')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('pairingRemoveServerConfirm')));
      await tester.pumpAndSettle();

      expectKey('pairingServerEmpty');
      expect(find.textContaining('添加被控端'), findsWidgets);
    });

    testWidgets('取消删除：地址还在（误触不改任何东西）', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[ServerEntry(host: '10.0.0.9', port: 7812)],
        selectedAddress: '10.0.0.9:7812',
      ));
      await pumpControllerPage(tester, books: books);

      await tester.tap(find.byKey(const Key('pairingRemoveServer-10.0.0.9:7812')));
      await tester.pumpAndSettle();
      await tester.tap(find.byKey(const Key('pairingRemoveServerCancel')));
      await tester.pumpAndSettle();

      expect(find.text('10.0.0.9:7812'), findsOneWidget);
      expect(books.saves, 0);
    });
  });
}
