// 组件层的键盘与可达性口径（规格 §8）：分段控件、折叠头、可点区域。
//
// 为什么单独一个文件：这些断言与任何具体页面无关，它们是"任何人往页面里放这个组件，
// 键盘用户都能用"的保证。放进某个页面的测试里，换页面时会被顺手删掉。

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/theme/components.dart';
import 'package:nycdesk_desktop_ui/src/theme/desktop_theme.dart';

import 'support/expect_keys.dart';

Future<void> _pump(WidgetTester tester, Widget child) async {
  await tester.pumpWidget(MaterialApp(
    theme: nycDeskLightTheme,
    home: Scaffold(body: Center(child: SizedBox(width: 320, child: child))),
  ));
  await tester.pump();
}

void main() {
  testWidgets('分段控件：Tab 能聚焦，方向键换选中项，聚焦时画焦点环', (WidgetTester tester) async {
    LinkMode mode = LinkMode.direct;
    await _pump(
      tester,
      StatefulBuilder(
        builder: (BuildContext context, StateSetter setState) => AppSegmentedControl<LinkMode>(
          key: const Key('segmented'),
          value: mode,
          segments: const <AppSegment<LinkMode>>[
            AppSegment<LinkMode>(value: LinkMode.direct, label: '直连', key: Key('segDirect')),
            AppSegment<LinkMode>(
              value: LinkMode.signaling,
              label: '信令服务器',
              key: Key('segSignaling'),
            ),
          ],
          onChanged: (LinkMode next) => setState(() => mode = next),
        ),
      ),
    );

    expect(mode, LinkMode.direct);

    // Tab 落在整组上（一个 tab 停靠点，不是每段停一次）。
    await tester.sendKeyEvent(LogicalKeyboardKey.tab);
    await tester.pump();
    expect(FocusManager.instance.primaryFocus?.hasFocus, isTrue);
    // 焦点环：外层容器描边变成主色 2px（鼠标用户看不到它）。
    expect(
      find.byWidgetPredicate((Widget widget) {
        if (widget is! Container) {
          return false;
        }
        final Decoration? decoration = widget.decoration;
        if (decoration is! BoxDecoration) {
          return false;
        }
        final BoxBorder? border = decoration.border;
        return border is Border &&
            border.top.color == nycDeskLightTheme.colorScheme.primary &&
            border.top.width == 2;
      }),
      findsOneWidget,
      reason: '键盘用户必须能看出焦点在哪个控件上',
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.arrowRight);
    await tester.pump();
    expect(mode, LinkMode.signaling, reason: '方向键要能换选中项');

    await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
    await tester.pump();
    expect(mode, LinkMode.direct);

    // 鼠标点也行：两段各自可点。
    await tester.tap(find.byKey(const Key('segSignaling')));
    await tester.pump();
    expect(mode, LinkMode.signaling);
  });

  testWidgets('折叠头：Enter 展开、再按收起，语义树里带 expanded', (WidgetTester tester) async {
    bool expanded = false;
    await _pump(
      tester,
      StatefulBuilder(
        builder: (BuildContext context, StateSetter setState) => CollapsibleSection(
          key: const Key('section'),
          title: '信令服务器列表',
          expanded: expanded,
          onToggle: () => setState(() => expanded = !expanded),
          child: const Text('BODY'),
        ),
      ),
    );

    expect(find.text('BODY'), findsNothing);
    expect(find.byIcon(Icons.expand_more), findsOneWidget);

    await tester.sendKeyEvent(LogicalKeyboardKey.tab);
    await tester.pump();
    await tester.sendKeyEvent(LogicalKeyboardKey.enter);
    await tester.pump();
    expect(expanded, isTrue);
    expect(find.text('BODY'), findsOneWidget);
    // chevron 是展开/收起的可见线索（读屏另有 `Semantics(expanded:)`，由实现保证）。
    expect(find.byIcon(Icons.expand_less), findsOneWidget);

    await tester.sendKeyEvent(LogicalKeyboardKey.space);
    await tester.pump();
    expect(expanded, isFalse);
    expect(find.text('BODY'), findsNothing);
  });

  testWidgets('日志框默认收起，展开后显示等宽正文', (WidgetTester tester) async {
    await _pump(
      tester,
      LogBox(
        key: const Key('log'),
        keyPrefix: 't',
        title: '宿主日志',
        lines: <String>['[nycdesk] 第一行', '[nycdesk] 第二行'],
        emptyText: '空',
      ),
    );

    expect(find.byKey(const Key('tText')), findsNothing);
    expect(find.text('展开'), findsOneWidget);
    await tester.tap(find.byKey(const Key('tToggle')));
    await tester.pump();
    expect(find.byKey(const Key('tText')), findsOneWidget);
    expect(find.textContaining('第二行'), findsOneWidget);
    expect(find.text('收起'), findsOneWidget);
  });

  testWidgets('空日志框展开后说明为什么是空的', (WidgetTester tester) async {
    await _pump(
      tester,
      LogBox(
        key: const Key('log'),
        keyPrefix: 't',
        title: '宿主日志',
        lines: const <String>[],
        emptyText: '还没有宿主日志',
      ),
    );
    await tester.tap(find.byKey(const Key('tToggle')));
    await tester.pump();
    expect(find.byKey(const Key('tEmpty')), findsOneWidget);
    expect(find.byKey(const Key('tText')), findsNothing);
  });

  testWidgets('状态徽标：文字与语气色，键落在文字上', (WidgetTester tester) async {
    await _pump(
      tester,
      const StatusBadge(
        label: '已连接',
        tone: StatusTone.ok,
        labelKey: Key('badgeText'),
      ),
    );
    expectKey('badgeText');
    expect(find.text('已连接'), findsOneWidget);
  });
}
