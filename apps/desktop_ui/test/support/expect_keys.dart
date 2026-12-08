import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

/// 按 Key 断言「在 / 不在」。
///
/// widget 测试里这两条占断言总数的绝大多数，而 `find.byKey(const Key('…'))` 的括号
/// 会把「哪几个 Key 该在」这层信息埋掉一半。断言本身没变：`expectKey` 就是
/// `findsOneWidget`、`expectNoKey` 就是 `findsNothing`。
void expectKey(String key) => expect(find.byKey(Key(key)), findsOneWidget);

void expectNoKey(String key) => expect(find.byKey(Key(key)), findsNothing);

/// 滚到可见再点，并等动画落定。
///
/// 「ensureVisible + pumpAndSettle + tap + pumpAndSettle」这四个动作在桌面测试里出现了
/// 十几处：目标停在折叠线以下时直接 `tap` 会打空，而打空的报错只说「没点到」，看不出是哪一步。
/// 统一走这里，顺便让「换了布局之后哪里点不到」只剩一个地方要改。
Future<void> tapVisible(WidgetTester tester, String key) async {
  final Finder finder = find.byKey(Key(key));
  await tester.ensureVisible(finder);
  await tester.pumpAndSettle();
  await tester.tap(finder);
  await tester.pumpAndSettle();
}
