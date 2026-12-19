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

/// 视觉顺序：给定 Key 的中心 y 严格递增（上 → 下）。
///
/// 布局断言里「这几块从上到下按这个次序排」出现了好几处，各写一遍 `list.map(...).dy`
/// 再加同一个 for 循环，判据就被抄成了两份（dup 门禁会算成复制）。这里只钉住**次序**，
/// 具体是第几像素由布局测试自己决定。
void expectVerticalOrder(WidgetTester tester, List<String> keys) {
  final List<double> ys = keys
      .map((String key) => tester.getCenter(find.byKey(Key(key))).dy)
      .toList();
  for (int i = 1; i < ys.length; ++i) {
    expect(ys[i], greaterThan(ys[i - 1]), reason: '第 ${i + 1} 项必须在第 $i 项下面');
  }
}

/// 点一个 Key 再等这一帧落定。
///
/// `tap(find.byKey(...)); pumpAndSettle();` 这两句在桌面测试里出现了几十次，每次的意图
/// 都是同一句「点它，等动画/重建落定」。各写一遍时，"点完要 settle"这条经验只能靠每处作者
/// 自己记得（漏掉的那处会在下一帧断言上偶发红），而且两个长语句本身就是复制门禁的常客。
Future<void> tapKey(WidgetTester tester, String key) async {
  await tester.tap(find.byKey(Key(key)));
  await tester.pumpAndSettle();
}
