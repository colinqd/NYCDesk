import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

/// 按 Key 断言「在 / 不在」。
///
/// widget 测试里这两条占断言总数的绝大多数，而 `find.byKey(const Key('…'))` 的括号
/// 会把「哪几个 Key 该在」这层信息埋掉一半。断言本身没变：`expectKey` 就是
/// `findsOneWidget`、`expectNoKey` 就是 `findsNothing`。
void expectKey(String key) => expect(find.byKey(Key(key)), findsOneWidget);

void expectNoKey(String key) => expect(find.byKey(Key(key)), findsNothing);
