// 用户 2026-12-14 明令：所有日志合并到左侧「日志」页，别的页面不留日志卡片。
//
// 为什么断言"节点不存在"而不是"默认收起"：收起仍然是一处呈现面——用户还看得见
// 「连接日志 · 3 行」和展开按钮，排障时就会在两处读同一批行、还得自己判断哪一份新。
// 要的是删掉，不是藏起来。
//
// 这里只断言呈现节点（卡片/标题/展开/复制）。日志数据本身仍由 LogBuffer 与
// ControlledSessionController 持有，「日志」页是唯一读它的界面。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_gateway.dart';
import 'package:nycdesk_desktop_ui/src/pairing/pairing_page.dart';

import 'support/controlled_fakes.dart';
import 'support/controlled_page_harness.dart';
import 'support/pairing_fakes.dart';

void main() {
  testWidgets('主控端没有日志卡片：日志只在「日志」页', (WidgetTester tester) async {
    await tester.pumpWidget(MaterialApp(
      home: PairingPage(
        gateway: FakePairingGateway(<Future<PairingResult> Function()>[
          () async => const PairingTimeout(),
        ]),
      ),
    ));
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('pairingLogCard')), findsNothing);
    expect(find.byKey(const Key('pairingLogTitle')), findsNothing);
    expect(find.byKey(const Key('pairingLogToggle')), findsNothing);
    expect(find.byKey(const Key('pairingLogCopy')), findsNothing);
    expect(find.text('连接日志'), findsNothing);
  });

  testWidgets('被控端没有宿主日志卡片：日志只在「日志」页', (WidgetTester tester) async {
    final FakeLauncher launcher = FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
    );
    addTearDown(controller.dispose);
    await controller.allow();
    await launcher.started.single.emit('port=52001');
    await pumpControlledPage(tester, controller);
    await tester.pumpAndSettle();

    expect(find.byKey(const Key('controlledLogCard')), findsNothing);
    expect(find.byKey(const Key('controlledLogTitle')), findsNothing);
    expect(find.byKey(const Key('controlledLogToggle')), findsNothing);
    expect(find.byKey(const Key('controlledLogOpen')), findsNothing);
    expect(find.text('宿主日志'), findsNothing);
  });
}
