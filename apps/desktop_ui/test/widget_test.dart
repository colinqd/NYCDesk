import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/main.dart';

void main() {
  testWidgets('默认网关渲染连接页且不伪造成功', (WidgetTester tester) async {
    await tester.pumpWidget(const NycDeskApp());

    expect(find.byKey(const Key('pairingHostField')), findsOneWidget);
    expect(find.byKey(const Key('pairingCodeField')), findsOneWidget);
    expect(find.byKey(const Key('sessionShellPage')), findsNothing);
  });
}
