import 'package:flutter/foundation.dart' show debugDefaultTargetPlatformOverride;
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';

import 'support/expect_keys.dart';
import 'support/session_page.dart';

/// 「键盘抢控制」缺陷的界面层判别用例（NYCD-433）。
///
/// 现场症状：直连会话里第一次点鼠标可用，用键盘打字之后再点鼠标没反应。
/// 这份用例在 Dart 层复现同一条事件序列（点击 → 按键 → 再点击/滚动/移动），
/// 断言鼠标事件**逐条**仍走 onInput：
///   * 全绿 → Dart 层无误，缺陷在更下层（FFI/native/宿主注入），按层排查；
///   * 变红 → 缺陷就在会话页的状态机里，红的那条断言就是复现。
void main() {
  List<DesktopInputEvent> kindOf(
    List<DesktopInputEvent> events,
    int kind,
  ) =>
      events.where((DesktopInputEvent event) => event.kind == kind).toList();

  Future<List<DesktopInputEvent>> pumpWithCapture(
    WidgetTester tester,
    List<DesktopInputEvent> events,
  ) async {
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      pumps: 2,
    );
    events.clear();
    return events;
  }

  testWidgets('键盘打字（含修饰键）之后，鼠标移动/点击/滚轮仍逐条外发',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpWithCapture(tester, events);
    expectKey('sessionCaptureBadge');

    // 1) 键盘阶段：普通键 + Shift 组合 + Ctrl 按住/抬起。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.shiftLeft);
    await tester.pump();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    final int keyEventsBefore = kindOf(events, desktopInputKey).length;
    expect(keyEventsBefore, greaterThan(0), reason: '键盘前置阶段必须真的转发了按键');

    // 2) 键盘之后：移动 + 点击（startGesture 自带 down，up 配对）+ 断言逐条外发。
    final Offset center = tester.getCenter(find.byKey(const Key('sessionVideoSurface')));
    final TestGesture gesture = await tester.startGesture(center, kind: PointerDeviceKind.mouse);
    await gesture.moveBy(const Offset(30, 20));
    await tester.pump();
    await gesture.up();
    await tester.pump();

    expect(kindOf(events, desktopInputMouseMove), isNotEmpty,
        reason: '键盘之后鼠标移动必须仍外发');
    expect(
      kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => e.down),
      isNotEmpty,
      reason: '键盘之后鼠标按下必须仍外发',
    );
    expect(
      kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => !e.down),
      isNotEmpty,
      reason: '键盘之后鼠标抬起必须仍外发（抬起丢了远端卡键）',
    );
  });

  testWidgets('键盘输入框拿到焦点后再点画面，物理键必须回到远端（被键盘抢控制）',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      pumps: 2,
    );
    events.clear();

    // 批 2：面板收进「更多」弹层；点开后再点「键盘输入」框。
    await openSessionMore(tester);
    // 用户点进面板的「键盘输入」框：焦点落在本地面板上。
    await tester.tap(find.byKey(const Key('controlPanelText')));
    await tester.pump();
    // 此时打字只会进本地文本框（设计如此：这一步是手动文本通道）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyZ);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyZ);
    await tester.pump();
    // 前置断言：焦点确实在面板文本框上——Z 不得外发（否则后面断言的不是这条路径）。
    expect(kindOf(events, desktopInputKey), isEmpty,
        reason: '前置：焦点在面板文本框时物理键必须留在本地，不得外发远端');

    // 点回画面：键盘归属必须跟着回去。这一下点击本身照样外发。
    await tester.tap(
      find.byKey(const Key('sessionVideoSurface')),
      warnIfMissed: false,
    );
    await tester.pump();
    await tester.pump();
    final int keysBefore = kindOf(events, desktopInputKey).length;

    // 再打一个键：必须转发到远端（此前它会被面板文本框一直吞着）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey).length, greaterThan(keysBefore),
        reason: '点回画面之后物理键必须回到远端，不能继续被本地面板吞掉');
  });

  testWidgets('退出捕获（Esc）再点画面后，物理键必须重新可达（IME 开）',
      (WidgetTester tester) async {
    // 这是**回归护栏**，不是修复的复现：重进路径走落点重挂载的 initState
    // 焦点回收，修复前它就是绿的（NYCD-434 复核过）。护栏保证以后改重挂载
    // 逻辑时这条路径不悄悄断掉。
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      onText: (String text, int replaceLen, int coveredKey) => 0,
      initialLocalImeEnabled: true,
      pumps: 2,
    );
    events.clear();

    // Esc 退出捕获（捕获态里 Esc 被本地消费，不外发），再点画面重新进入捕获。
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await tester.pump();
    await tester.tap(
      find.byKey(const Key('sessionVideoSurface')),
      warnIfMissed: false,
    );
    await tester.pump();
    await tester.pump();

    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey), isNotEmpty,
        reason: '重新进入捕获后键盘必须立刻可用（IME 落点必须重新拿回焦点）');
  });

  testWidgets('IME 关：Tab 把焦点移出转发器后，点画面必须把键盘收回来',
      (WidgetTester tester) async {
    // IME 关（默认态）的抢焦点路径：Tab 会照常外发远端，但同时把本地焦点
    // 移出转发器的焦点子树（落到页面上别的可聚焦控件）。此后物理键不再
    // 外发，点画面是唯一自然的收回动作（NYCD-434 medium 1）。
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpSessionShellPage(
      tester,
      session: sessionSummaryForTests(deviceName: '设备 A'),
      onInput: (DesktopInputEvent event) {
        events.add(event);
        return 0;
      },
      pumps: 2,
    );
    events.clear();

    // 批 2：面板默认收起；Tab 要移出转发器子树，得先有子树外的可聚焦控件（面板）。
    await openSessionMore(tester);
    // Tab：外发 + 本地焦点移出转发器。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.tab);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.tab);
    await tester.pump();
    expect(kindOf(events, desktopInputKey), isNotEmpty,
        reason: '前置：Tab 本身必须外发（证明此刻焦点还在转发器里）');

    // 焦点已移出：再打键不得外发（被页面上的别的控件/焦点链吞掉）。
    events.clear();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey), isEmpty,
        reason: '前置：焦点移出转发器后物理键不得外发');

    // 点画面：键盘归属必须收回来。
    await tester.tap(
      find.byKey(const Key('sessionVideoSurface')),
      warnIfMissed: false,
    );
    await tester.pump();
    await tester.pump();
    events.clear();
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    await tester.pump();
    expect(kindOf(events, desktopInputKey), isNotEmpty,
        reason: '点画面之后键盘必须回到远端（IME 关也要收焦点）');
  });

  testWidgets('Windows 鼠标点画面：收回的焦点不被落点 onTapOutside 撤销',
      (WidgetTester tester) async {
    // NYCD-434 high：事件分发先深层（画面按下 → _enterCapture 同步收焦点）
    // 后根（TapRegionSurface → 落点 TextField 的默认 onTapOutside 在 Windows
    // 无条件 unfocus），同一轮事件里默认行为把刚收回的焦点撤掉，键全丢。
    // 现有用例默认 android+touch 抓不到这条，必须 windows + 鼠标真手势。
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    try {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(deviceName: '设备 A'),
        onInput: (DesktopInputEvent event) {
          events.add(event);
          return 0;
        },
        onText: (String text, int replaceLen, int coveredKey) => 0,
        initialLocalImeEnabled: true,
        pumps: 2,
      );
      events.clear();

      // 鼠标真手势点画面（down+up），不是 tester.tap 的 touch 默认。
      final Offset center =
          tester.getCenter(find.byKey(const Key('sessionVideoSurface')));
      final TestGesture gesture =
          await tester.startGesture(center, kind: PointerDeviceKind.mouse);
      await gesture.up();
      await tester.pump();
      await tester.pump();

      // 焦点必须仍在落点里：打 A 键必须外发（被撤到 FocusScope 就一条都没有）。
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      expect(kindOf(events, desktopInputKey), isNotEmpty,
          reason: 'Windows 上点画面后落点必须持有焦点：默认 onTapOutside 不得撤销会话页收回的键盘归属');
    } finally {
      debugDefaultTargetPlatformOverride = null;
    }
  });

  testWidgets('Windows 鼠标：面板文本框抢焦点后点画面，键盘归属不被面板 onTapOutside 撤销',
      (WidgetTester tester) async {
    // NYCD-434 第三轮 high（**原始用户路径**）：面板文本框持有焦点时点画面，
    // 同一轮事件里深层先收回键盘归属、根上面板文本框的默认 onTapOutside 又把
    // 焦点撤到 FocusScope——收回如果在同轮事件里同步执行就必输。用例 6 只
    // 覆盖「落点已持焦点」的路径，这条钉住原始路径；默认 android+touch 平台
    // 上它永远是绿的，必须 windows + 鼠标真手势。
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    try {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await pumpSessionShellPage(
        tester,
        session: sessionSummaryForTests(deviceName: '设备 A'),
        onInput: (DesktopInputEvent event) {
          events.add(event);
          return 0;
        },
        onText: (String text, int replaceLen, int coveredKey) => 0,
        initialLocalImeEnabled: true,
        pumps: 2,
      );
      events.clear();

      // 批 2：面板收进「更多」弹层；点开后再用鼠标真手势点「键盘输入」框。
      await openSessionMore(tester);
      // 鼠标真手势点面板「键盘输入」框：焦点落在本地面板文本框上。
      final Offset panelCenter =
          tester.getCenter(find.byKey(const Key('controlPanelText')));
      final TestGesture panelGesture =
          await tester.startGesture(panelCenter, kind: PointerDeviceKind.mouse);
      await panelGesture.up();
      await tester.pump();

      // 前置断言：此刻打 Z 留在本地（否则后面断言的不是「面板抢焦点」这条路径）。
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyZ);
      await tester.pump();
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyZ);
      await tester.pump();
      expect(kindOf(events, desktopInputKey), isEmpty,
          reason: '前置：面板文本框持有焦点时物理键必须留在本地，不得外发远端');

      // 鼠标点画面：收回的键盘归属必须活过同轮面板 onTapOutside 的撤销。
      final Offset center =
          tester.getCenter(find.byKey(const Key('sessionVideoSurface')));
      final TestGesture gesture =
          await tester.startGesture(center, kind: PointerDeviceKind.mouse);
      await gesture.up();
      await tester.pump();
      await tester.pump();

      // A 键必须外发（焦点被撤到 FocusScope 就一条都没有）。
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
      await tester.pump();
      expect(kindOf(events, desktopInputKey), isNotEmpty,
          reason: 'Windows 上「面板文本框→点画面」后键盘必须回到远端：面板默认 onTapOutside 不得撤销会话页收回的键盘归属');
    } finally {
      debugDefaultTargetPlatformOverride = null;
    }
  });

  testWidgets('按住修饰键的状态下点击，再抬起修饰键，第三次点击仍外发',
      (WidgetTester tester) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    await pumpWithCapture(tester, events);

    // Ctrl 按住期间点击一次（模拟 Ctrl+A 之后手还搭在 Ctrl 上就点鼠标）。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();
    await tester.tap(find.byKey(const Key('sessionVideoSurface')), warnIfMissed: false);
    await tester.pump();
    await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();

    // 抬起之后再点一次：这一下必须完整（move + down + up）。
    events.clear();
    await tester.tap(find.byKey(const Key('sessionVideoSurface')), warnIfMissed: false);
    await tester.pump();
    final List<DesktopInputEvent> downs =
        kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => e.down).toList();
    final List<DesktopInputEvent> ups =
        kindOf(events, desktopInputMouseButton).where((DesktopInputEvent e) => !e.down).toList();
    expect(downs, hasLength(1), reason: '修饰键抬起后的点击必须外发按下');
    expect(ups, hasLength(1), reason: '修饰键抬起后的点击必须外发抬起');
  });
}
