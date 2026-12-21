// 剪贴板（schema_rev 34，NYCD-328 阶段二）的界面用例。
//
// 三条断言对应三条设计约束：
// 1. 延迟渲染是**设计**，不是卡住 —— 对端有内容时按钮是「拉取」，拉到之后才变「粘贴到本机」；
// 2. 敏感内容必须让用户看见"这是密码"再决定 —— 按钮文案换掉，且不提供自动粘贴；
// 3. 本端没有剪贴板后端时只能看不能贴 —— 界面如实说明，而不是给一个按下去没反应的按钮。

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/clipboard/clipboard.dart';
import 'package:nycdesk_desktop_ui/src/clipboard/clipboard_ui.dart';

import 'support/clipboard_fakes.dart';

Future<void> _pump(WidgetTester tester, Widget child) async {
  await tester.pumpWidget(MaterialApp(home: Scaffold(body: SingleChildScrollView(child: child))));
  await tester.pump();
}

ClipboardController _controller(FakeClipboardGateway gateway) =>
    ClipboardController(gateway: gateway);

void main() {
  testWidgets('未接入时如实说明，不给必失败的按钮', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(available: false);
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    expect(find.byKey(const Key('clipboardUnavailable')), findsOneWidget);
    expect(find.byKey(const Key('clipboardFetchButton')), findsNothing);
    expect(find.byKey(const Key('clipboardApplyButton')), findsNothing);
  });

  testWidgets('对端有内容时先「拉取」，拉到之后才能「粘贴到本机」', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 3,
        formats: 0x1,
        hint: '文本 1.2 KB',
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    expect(find.text('远端：文本 1.2 KB'), findsOneWidget);
    // 内容还在对端：粘贴按钮必须是禁用的（延迟渲染的意义就是用户先看到再决定）。
    final FilledButton applyButton = tester.widget<FilledButton>(
      find.byKey(const Key('clipboardApplyButton')),
    );
    expect(applyButton.onPressed, isNull);

    await tester.tap(find.byKey(const Key('clipboardFetchButton')));
    await tester.pump();
    expect(gateway.fetched, <ClipboardFormat>[ClipboardFormat.text]);

    // 原生把内容拉完：pendingReady 变 true，粘贴按钮才可用。
    gateway.emit(const RemoteClipboard(
      hasContent: true,
      seq: 3,
      formats: 0x1,
      hint: '文本 1.2 KB',
      pendingReady: true,
    ));
    await tester.pump();

    final FilledButton ready = tester.widget<FilledButton>(
      find.byKey(const Key('clipboardApplyButton')),
    );
    expect(ready.onPressed, isNotNull);

    await tester.tap(find.byKey(const Key('clipboardApplyButton')));
    await tester.pump();
    expect(gateway.applied, 1);
  });

  testWidgets('敏感内容换文案，且不自动粘贴', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 9,
        formats: 0x1,
        hint: '文本 32 B',
        sensitive: true,
        pendingReady: true,
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    expect(find.byKey(const Key('clipboardSensitiveBadge')), findsOneWidget);
    expect(find.text('确认粘贴敏感内容'), findsOneWidget);
    // 拉完不等于贴了：用户没点之前 applied 必须是 0。
    expect(gateway.applied, 0);
  });

  testWidgets('本端没有剪贴板后端时只能看不能贴', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      localAvailable: false,
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 1,
        formats: 0x1,
        hint: '文本 8 B',
        pendingReady: true,
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    expect(find.byKey(const Key('clipboardNoLocalBackend')), findsOneWidget);
    final FilledButton applyButton = tester.widget<FilledButton>(
      find.byKey(const Key('clipboardApplyButton')),
    );
    expect(applyButton.onPressed, isNull);
    // 没有本端后端时也不显示"发送本机剪贴板"。
    expect(find.byKey(const Key('clipboardPushButton')), findsNothing);
  });

  testWidgets('图片优先于文本：拉取时选的是图片', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 5,
        formats: 0x1 | 0x2,
        hint: '图片 1920x1080',
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));
    await tester.tap(find.byKey(const Key('clipboardFetchButton')));
    await tester.pump();

    // 截图通常同时带一个文本格式（某些应用会附带文件名），先给文本会贴出一串文件名。
    expect(gateway.fetched, <ClipboardFormat>[ClipboardFormat.png]);
  });

  testWidgets('文件格式不能贴到剪贴板', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 2,
        formats: 0x8,
        hint: '3 个文件',
        pendingReady: true,
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    // 文件要逐条 file_get 落盘，不走剪贴板 —— 按钮必须禁用，而不是按下去报错。
    final FilledButton applyButton = tester.widget<FilledButton>(
      find.byKey(const Key('clipboardApplyButton')),
    );
    expect(applyButton.onPressed, isNull);
  });

  testWidgets('接收中显示进度', (WidgetTester tester) async {
    final FakeClipboardGateway gateway = FakeClipboardGateway(
      initial: const RemoteClipboard(
        hasContent: true,
        seq: 4,
        formats: 0x2,
        hint: '图片 800x600',
        assemblingTotal: 200,
        assemblingReceived: 50,
      ),
    );
    final ClipboardController controller = _controller(gateway);
    addTearDown(controller.dispose);
    addTearDown(gateway.dispose);

    await _pump(tester, ClipboardSection(controller: controller));

    final LinearProgressIndicator bar = tester.widget<LinearProgressIndicator>(
      find.byKey(const Key('clipboardAssembling')),
    );
    expect(bar.value, closeTo(0.25, 1e-9));
  });
}
