// 主控端「被控端地址」列表：每行删除（用户 03:49）与每行编辑（用户 04:54）。
//
// 这两件事是同一张表的行内操作，放在一个文件里：删除与编辑共用同一条"只动这一条、
// 不动别的"的判据，分开写会让哪天某一边悄悄改了行为而另一边没有对照。
//
// 编辑的口径（写进 PR 与报告）：地址就是这条记录的身份（模型里只有 host:port，没有名字
// 字段），所以改地址等于改身份——**旧的 pin 不跟着走**；撞上已有地址时拒绝并提示，
// 不静默合并两条身份不同的记录。设备连接历史按连接事实记录，不跟随这次改名。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/device_history.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

import 'support/device_history_fakes.dart';
import 'support/expect_keys.dart';
import 'support/pairing_fakes.dart';
import 'support/pairing_page_harness.dart';

void main() {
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

      await tapKey(tester, 'pairingRemoveServer-10.0.0.1:7812');
      expectKey('pairingRemoveServerDialog');
      await tapKey(tester, 'pairingRemoveServerConfirm');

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

      await tapKey(tester, 'pairingRemoveServer-10.0.0.9:7812');
      await tapKey(tester, 'pairingRemoveServerConfirm');

      expectKey('pairingServerEmpty');
      expect(find.textContaining('添加被控端'), findsWidgets);
    });

    testWidgets('取消删除：地址还在（误触不改任何东西）', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[ServerEntry(host: '10.0.0.9', port: 7812)],
        selectedAddress: '10.0.0.9:7812',
      ));
      await pumpControllerPage(tester, books: books);

      await tapKey(tester, 'pairingRemoveServer-10.0.0.9:7812');
      await tapKey(tester, 'pairingRemoveServerCancel');

      expect(find.text('10.0.0.9:7812'), findsOneWidget);
      expect(books.saves, 0);
    });
  });

  group('编辑一条地址（用户 04:54：直连列表缺编辑）', () {
    Future<FakeServerBookStore> pumpWithTwo(WidgetTester tester,
        {FakeDeviceHistoryStore? history}) async {
      final FakeServerBookStore books = FakeServerBookStore(const ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812),
          ServerEntry(host: '10.0.0.2', port: 7812),
        ],
        selectedAddress: '10.0.0.1:7812',
      ));
      // 历史里先记一条：编辑地址簿不该动它（它是连接事实，不是地址簿的投影）。
      final FakeDeviceHistoryStore store = history ??
          FakeDeviceHistoryStore(
            const DeviceHistory().record(deviceEntry(deviceName: '甲', host: '10.0.0.3')),
          );
      await pumpControllerPage(tester, books: books, historyStore: store);
      return books;
    }

    testWidgets('每行都有编辑按钮，就在删除左边（与被控端服务器列表同位置）',
        (WidgetTester tester) async {
      await pumpWithTwo(tester);
      expectKey('pairingEditServer-10.0.0.1:7812');
      expectKey('pairingEditServer-10.0.0.2:7812');

      final Rect edit =
          tester.getRect(find.byKey(const Key('pairingEditServer-10.0.0.1:7812')));
      final Rect remove =
          tester.getRect(find.byKey(const Key('pairingRemoveServer-10.0.0.1:7812')));
      expect(edit.right, lessThanOrEqualTo(remove.left + 1),
          reason: '编辑在删除左侧：顺序与信令服务器列表一致');
    });

    testWidgets('点编辑：同一个输入框、预填当前地址', (WidgetTester tester) async {
      await pumpWithTwo(tester);
      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');

      expectKey('pairingEditServerDialog');
      final TextField field =
          tester.widget<TextField>(find.byKey(const Key('pairingEditServerField')));
      expect(field.controller!.text, '10.0.0.1:7812', reason: '预填现有值，用户只改要改的那一段');
    });

    testWidgets('保存：地址改了、立即刷新、选中跟着走、落盘、旧身份丢掉',
        (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812, identitySpki: 'a' * 64),
          const ServerEntry(host: '10.0.0.2', port: 7812),
        ],
        selectedAddress: '10.0.0.1:7812',
      ));
      await pumpControllerPage(tester, books: books);

      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tester.enterText(find.byKey(const Key('pairingEditServerField')), '10.0.0.9:7999');
      await tapKey(tester, 'pairingEditServerConfirm');

      expect(find.text('10.0.0.9:7999'), findsOneWidget);
      expect(find.text('10.0.0.1:7812'), findsNothing, reason: '旧地址必须消失，不是并存');
      expect(books.saves, greaterThan(0), reason: '改完就要落盘：重开还得是改过的样子');
      expect(books.book.entryFor('10.0.0.9:7999')!.hasIdentity, isFalse,
          reason: 'pin 是那台机器证书公钥的指纹：换地址就不许把 A 的身份贴到 B 上');
      expect(books.book.selectedAddress, '10.0.0.9:7999',
          reason: '改的是"现在要连的那台"，选中要跟着走');
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingServerRow-10.0.0.9:7999')),
          matching: find.text('待确认：首次连上后自动记住对端身份'),
        ),
        findsOneWidget,
        reason: '换地址之后这一条要回到"待确认"：旧 pin 不跟着走',
      );
    });

    testWidgets('取消：什么都不改、不写盘', (WidgetTester tester) async {
      final FakeServerBookStore books = await pumpWithTwo(tester);
      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tester.enterText(find.byKey(const Key('pairingEditServerField')), '10.0.0.9:7999');
      await tapKey(tester, 'pairingEditServerCancel');

      expect(books.saves, 0);
      expect(find.text('10.0.0.1:7812'), findsOneWidget);
      expect(find.text('10.0.0.9:7999'), findsNothing);
    });

    testWidgets('地址没改：不写盘、不丢身份', (WidgetTester tester) async {
      final FakeServerBookStore books = FakeServerBookStore(ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812, identitySpki: 'b' * 64),
        ],
        selectedAddress: '10.0.0.1:7812',
      ));
      await pumpControllerPage(tester, books: books);
      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tapKey(tester, 'pairingEditServerConfirm');

      expect(books.saves, 0, reason: '改了个寂寞不该写盘，更不该顺手把 pin 抹掉');
      expect(books.book.entryFor('10.0.0.1:7812')?.hasIdentity, isTrue);
    });

    testWidgets('撞上已有地址：拒绝、提示、不写盘、两条都还在', (WidgetTester tester) async {
      final FakeServerBookStore books = await pumpWithTwo(tester);
      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tester.enterText(find.byKey(const Key('pairingEditServerField')), '10.0.0.2:7812');
      await tapKey(tester, 'pairingEditServerConfirm');

      expect(find.textContaining('列表里已经有 10.0.0.2:7812 了'), findsOneWidget);
      expect(books.saves, 0, reason: '合并两条身份不同的记录是信任决定，不静默做');
      expect(books.book.servers.map((ServerEntry e) => e.address).toList(),
          <String>['10.0.0.1:7812', '10.0.0.2:7812']);
    });

    testWidgets('格式不合法：与「添加」同一套校验，错误落在那一格上、不写盘',
        (WidgetTester tester) async {
      final FakeServerBookStore books = await pumpWithTwo(tester);
      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tester.enterText(find.byKey(const Key('pairingEditServerField')), '只有主机没有端口');
      await tapKey(tester, 'pairingEditServerConfirm');

      // 错误挂在输入格的 errorText 上（与被控端信令对话框同一个位置）：对话框不关，
      // 用户改一个字就能再存，不用重开。
      expectKey('pairingEditServerDialog');
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('pairingEditServerField')))
            .decoration
            ?.errorText,
        contains('要带端口'),
      );
      expect(books.saves, 0);
      expect(books.book.servers, hasLength(2));
      expect(find.text('10.0.0.1:7812'), findsOneWidget, reason: '解析失败不改任何一条');
    });

    testWidgets('添加/编辑两处与「编辑信令服务器」同一套语言：地址一格 + 取消/保存',
        (WidgetTester tester) async {
      final FakeServerBookStore books = await pumpWithTwo(tester);

      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      // 标题是「编辑 + 对象」，与被控端「编辑信令服务器」同一个句式（两端说的是一件事）。
      expect(find.text('编辑被控端'), findsOneWidget);
      final TextField field =
          tester.widget<TextField>(find.byKey(const Key('pairingEditServerField')));
      expect(field.decoration?.labelText, '地址');
      expect(field.decoration?.hintText, '例如 192.168.1.10:7812');
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingEditServerConfirm')),
          matching: find.text('保存'),
        ),
        findsOneWidget,
      );
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingEditServerCancel')),
          matching: find.text('取消'),
        ),
        findsOneWidget,
      );
      // 添加与编辑是同一份对话框：按钮不得一处叫「添加」一处叫「保存」。
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingEditServerDialog')),
          matching: find.text('添加'),
        ),
        findsNothing,
      );
      await tapKey(tester, 'pairingEditServerCancel');

      await tapKey(tester, 'pairingAddServerButton');
      expect(find.text('添加被控端'), findsWidgets);
      expectKey('pairingAddServerField');
      expect(
        tester
            .widget<TextField>(find.byKey(const Key('pairingAddServerField')))
            .decoration
            ?.labelText,
        '地址',
      );
      expect(
        find.descendant(
          of: find.byKey(const Key('pairingAddServerConfirm')),
          matching: find.text('保存'),
        ),
        findsOneWidget,
        reason: '两端、两处（添加/编辑）只有一种确认措辞',
      );
      expect(books.saves, 0);
    });

    testWidgets('编辑地址簿不动连接记录（历史按连接事实记录）', (WidgetTester tester) async {
      final FakeDeviceHistoryStore history = FakeDeviceHistoryStore(
        const DeviceHistory().record(deviceEntry(deviceName: '甲', host: '10.0.0.3')),
      );
      final FakeServerBookStore books = await pumpWithTwo(tester, history: history);

      await tapKey(tester, 'pairingEditServer-10.0.0.1:7812');
      await tester.enterText(find.byKey(const Key('pairingEditServerField')), '10.0.0.9:7999');
      await tapKey(tester, 'pairingEditServerConfirm');

      expect(books.saves, 1);
      expect(history.saves, 0, reason: '地址簿改名不该改写"连过谁"这张表');
      expect(history.history.entries.single.host, '10.0.0.3');
    });
  });

  group('ServerBook.editAddress（纯模型）', () {
    test('改地址：位置不变、旧身份丢掉、选中跟着走', () {
      final ServerBook book = ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812, identitySpki: 'c' * 64),
          const ServerEntry(host: '10.0.0.2', port: 7812),
        ],
        selectedAddress: '10.0.0.1:7812',
      ).editAddress('10.0.0.1:7812', host: '10.0.0.9', port: 7999);

      expect(book.servers.map((ServerEntry e) => e.address).toList(),
          <String>['10.0.0.9:7999', '10.0.0.2:7812']);
      expect(book.servers.first.hasIdentity, isFalse);
      expect(book.selectedAddress, '10.0.0.9:7999');
    });

    test('没选中的那条：选中态不动', () {
      final ServerBook book = const ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812),
          ServerEntry(host: '10.0.0.2', port: 7812),
        ],
        selectedAddress: '10.0.0.1:7812',
      ).editAddress('10.0.0.2:7812', host: '10.0.0.9', port: 7999);
      expect(book.selectedAddress, '10.0.0.1:7812');
    });

    test('撞上已有地址 / 找不到 / 没变：原样返回', () {
      const ServerBook book = ServerBook(
        servers: <ServerEntry>[
          ServerEntry(host: '10.0.0.1', port: 7812),
          ServerEntry(host: '10.0.0.2', port: 7812),
        ],
      );
      expect(book.editAddress('10.0.0.1:7812', host: '10.0.0.2', port: 7812).servers, book.servers);
      expect(book.editAddress('9.9.9.9:1', host: '10.0.0.9', port: 7999).servers, book.servers);
      expect(book.editAddress('10.0.0.1:7812', host: '10.0.0.1', port: 7812).servers, book.servers);
    });
  });

  group('截图 define 的解析（发布包里为空）', () {
    test('open / apply 两种写法；认不出的返回 null', () {
      final ServerEditScript? open = parseServerEditScript('open:10.0.0.1:7812');
      expect(open, isA<OpenServerEdit>());
      expect((open! as OpenServerEdit).address, '10.0.0.1:7812');

      // 逗号分隔（不是箭头）：Windows 构建链过 cmd.exe，`>` 会被当重定向。
      final ServerEditScript? apply = parseServerEditScript('apply:10.0.0.1:7812,10.0.0.9:7999');
      expect(apply, isA<ApplyServerEdit>());
      final ApplyServerEdit typed = apply! as ApplyServerEdit;
      expect(typed.from, '10.0.0.1:7812');
      expect(typed.to, '10.0.0.9:7999');

      expect(parseServerEditScript(''), isNull);
      expect(parseServerEditScript('open:'), isNull);
      expect(parseServerEditScript('apply:only-old'), isNull);
      expect(parseServerEditScript('apply:10.0.0.1:7812>10.0.0.9:7999'), isNull,
          reason: '箭头写法在 cmd 里会被吃掉，认不出来就什么都不做');
      expect(parseServerEditScript('nope:1'), isNull);
    });
  });
}
