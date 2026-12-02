import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/main.dart';
import 'support/expect_keys.dart';

void main() {
  testWidgets('默认网关渲染连接页且不伪造成功', (WidgetTester tester) async {
    await tester.pumpWidget(const NycDeskApp());

    expectKey('pairingHostField');
    expectKey('pairingCodeField');
    expectNoKey('sessionShellPage');
  });
}
