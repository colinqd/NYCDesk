import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

import 'support/session_page.dart';

/// 输入捕获（键盘归属）与「没有输入板」这两件事的界面契约。
///
/// 为什么单独一份：会话页其余的用例在测自己的主题，而这两条是**用户可感知的承诺**——
/// 「键盘什么时候归远端」「怎么退出来」「会话页里没有第二块输入区」。它们坏了不会让
/// 别的用例变红，所以必须单独钉住。
void main() {
  int Function(DesktopInputEvent) collect(List<DesktopInputEvent> events) {
    return (DesktopInputEvent event) {
      events.add(event);
      return 0;
    };
  }

  Future<List<DesktopInputEvent>> pumpLive(
    WidgetTester tester, {
    bool capture = false,
  }) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: collect(events),
      pumps: 2,
      enterCapture: capture,
    );
    events.clear();
    return events;
  }

  testWidgets('会话页里不存在输入板，也没有「显示按键板」开关', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: collect(<DesktopInputEvent>[]),
      pumps: 2,
    );

    expect(find.byKey(const Key('sessionInputPad')), findsNothing,
        reason: '用户明确要求：像 Android 那样直接用真实鼠标键盘，不要输入板');
    expect(find.byKey(const Key('sessionMouseArea')), findsNothing,
        reason: '输入板里的触摸板也一起删掉（画面本身就是唯一的输入区）');
    expect(find.byKey(const Key('controlPanelInputPad')), findsNothing,
        reason: '留一个「默认隐藏」的开关仍然是一块要维护的 UI');

    // 反方向：画面与状态条还在（否则上面三条可以被「页面什么都没渲染」满足）。
    expect(find.byKey(const Key('sessionVideoSurface')), findsOneWidget);
    expect(find.byKey(const Key('sessionStatusChip')), findsOneWidget);
  });

  testWidgets('没捕获时键盘一个键都不外发，点画面之后才开始外发', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpLive(tester);

    expect(find.byKey(const Key('sessionCaptureHint')), findsOneWidget,
        reason: '界面必须告诉用户「键盘还在本机、点画面开始控制」');

    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey),
      isEmpty,
      reason: '没点画面就把按键发过去，等于用户在别处打字也会落到远端',
    );

    await enterInputCapture(tester, events: events);
    expect(find.byKey(const Key('sessionCaptureBadge')), findsOneWidget,
        reason: '捕获态必须可见，且写明退出方式');

    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey && e.scanCode == 0x1e),
      isNotEmpty,
      reason: '捕获之后按键必须真的走到远端（A = 0x1E）',
    );
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
  });

  testWidgets('Esc 退出捕获：发一条 ReleaseAll，且不把 Esc 本身转发给远端', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpLive(tester, capture: true);
    expect(find.byKey(const Key('sessionCaptureBadge')), findsOneWidget);

    await tester.sendKeyDownEvent(LogicalKeyboardKey.escape);
    await tester.pump();

    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputReleaseAll),
      hasLength(1),
      reason: '退出捕获必须发 ReleaseAll（宿主 release_all 计数就是验收口径）',
    );
    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputKey && e.scanCode == 0x01),
      isEmpty,
      reason: 'Esc 被本地消费掉了，远端不该收到一个它没被要求处理的 Esc',
    );
    expect(find.byKey(const Key('sessionCaptureHint')), findsOneWidget,
        reason: '退出之后提示要回到「点一下画面」');
  });

  testWidgets('切窗口（生命周期离开 resumed）退出捕获并补 ReleaseAll', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpLive(tester, capture: true);

    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await tester.pump();

    expect(
      events.where((DesktopInputEvent e) => e.kind == desktopInputReleaseAll),
      hasLength(1),
      reason: '切窗口时远端可能还按着用户按下的 Ctrl，必须补一条 ReleaseAll',
    );
    expect(find.byKey(const Key('sessionCaptureHint')), findsOneWidget);

    // 收尾：把生命周期还回 resumed，别把状态漏给后面的用例。
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await tester.pump();
  });

  testWidgets('会话结束（输入通道消失）时不显示捕获提示', (WidgetTester tester) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A', running: false),
      onInput: collect(<DesktopInputEvent>[]),
      pumps: 2,
    );

    expect(find.byKey(const Key('sessionCaptureHint')), findsNothing,
        reason: '会话已经不收输入了，还给一个「点一下就能控制」的提示等于骗人');
    expect(find.byKey(const Key('sessionCaptureBadge')), findsNothing);
  });
}
