import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/shared_modifier_state.dart'
    show
        SharedModifierState,
        inputModifierAlt,
        inputModifierCtrl,
        inputModifierShift,
        modifierBitFor,
        scancodeExtendedBit;
import 'package:nycdesk_desktop_ui/src/session/key_repeat.dart'
    show kKeyRepeatInitialDelay, kKeyRepeatInterval;
import 'package:nycdesk_desktop_ui/src/session/session_shell_page.dart';

/// 挂一个 [KeyboardForwarder]，用一个可获得焦点的输入框承接按键。
///
/// 为什么不是直接用 `Focus(autofocus: true)`：`tester.sendKeyEvent` 要求当前
/// 有 primary focus 的节点接收事件；放一个 `TextField` 最贴近真实使用（用户
/// 在会话页确实可能点进某个输入框），同时能顺便验证「不拦截系统输入」。
Future<List<DesktopInputEvent>> pumpForwarder(
  WidgetTester tester, {
  required bool enabled,
  bool withCallback = true,
}) async {
  final List<DesktopInputEvent> events = <DesktopInputEvent>[];
  await tester.pumpWidget(
    MaterialApp(
      home: Scaffold(
        body: KeyboardForwarder(
          enabled: enabled,
          onInput: withCallback
              ? (DesktopInputEvent event) {
                  events.add(event);
                  return 0;
                }
              : null,
          child: const Padding(
            padding: EdgeInsets.all(24),
            child: TextField(key: Key('probeField')),
          ),
        ),
      ),
    ),
  );
  await tester.pump();
  return events;
}

/// 「转发器 + 外面的输入框」：点输入框就能把焦点从转发器上抢走。
///
/// 为什么输入框要放在转发器**外面**：`pumpForwarder` 把输入框放在转发器的子树里，
/// 焦点还在转发器这一支（`hasFocus` 仍为真），模拟不出「焦点被别的控件抢走」。
Widget forwarderAndElsewhere({
  required bool enabled,
  required List<DesktopInputEvent> events,
}) {
  return MaterialApp(
    home: Scaffold(
      body: Column(
        children: <Widget>[
          Expanded(
            child: KeyboardForwarder(
              enabled: enabled,
              onInput: (DesktopInputEvent event) {
                events.add(event);
                return 0;
              },
              child: const SizedBox.expand(),
            ),
          ),
          const TextField(key: Key('elsewhere')),
        ],
      ),
    ),
  );
}

/// 把一条生命周期消息从平台通道送进 Flutter，模拟系统窗口状态变化。
///
/// 不走 `WidgetsBinding.handleAppLifecycleStateChanged`：那是 `@protected`，测试里直接
/// 调用会被分析器判为越界访问；走平台通道与真机上的路径完全一致。
Future<void> sendLifecycle(WidgetTester tester, AppLifecycleState state) async {
  await tester.binding.defaultBinaryMessenger.handlePlatformMessage(
    SystemChannels.lifecycle.name,
    SystemChannels.lifecycle.codec.encodeMessage(state.toString()),
    null,
  );
  await tester.pump();
}

void main() {
  testWidgets('按下与抬起各转发一次，扫描码取 A 键 0x1E', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.pump();

    expect(events.length, 2, reason: '一次完整击键 = down + up，不能多也不能少');
    expect(events[0].kind, desktopInputKey);
    expect(events[0].scanCode, 0x1e);
    expect(events[0].down, isTrue);
    expect(events[1].kind, desktopInputKey);
    expect(events[1].scanCode, 0x1e);
    expect(events[1].down, isFalse);
  });

  testWidgets('方向键转发时带上 E0 扩展位', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
    await tester.pump();

    expect(events.length, 2);
    expect(
      events[0].scanCode,
      0x4b | scancodeExtendedBit,
      reason: '漏掉 E0 位会被注入成小键盘 4',
    );
    expect(events[0].scanCode & scancodeExtendedBit, isNonZero);
  });

  testWidgets('物理 Ctrl 按下时 events 带上 ctrl 位，抬起后掩码归零', (
    WidgetTester tester,
  ) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.controlLeft);
    await tester.pump();

    expect(events.length, 2);
    expect(events[0].scanCode, 0x1d, reason: '左 Ctrl 是 0x1D，不带扩展位');
    // 掩码必须随事件下发：远端 WinInput 按它同步真实修饰键状态。Ctrl 的 down
    // 事件本身带 ctrl 位是幂等的（远端本来就要按下它）；关键是后续字母键若也
    // 带这个位，远端才知道「这次是 Ctrl+A 而不是 A」。
    expect(events[0].modifiers, inputModifierCtrl);
    // 抬起后必须归零，否则远端会永久以为 Ctrl 按着（后续所有字母都成了快捷键）。
    expect(events[1].modifiers, 0);
  });

  testWidgets('禁用时不转发任何按键', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: false,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
    await tester.pump();

    expect(events, isEmpty);
  });

  testWidgets('没有回调时不抛异常', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
      withCallback: false,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
    await tester.pump();

    expect(events, isEmpty);
    expect(tester.takeException(), isNull);
  });

  testWidgets('未收录的媒体键不猜、不转发', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.audioVolumeUp);
    await tester.pump();

    expect(events, isEmpty, reason: '猜错会往远端注入无关按键，比不响应更糟');
  });

  testWidgets('跑完不残留按键状态：再次点击仍只产生一对事件', (WidgetTester tester) async {
    final List<DesktopInputEvent> events = await pumpForwarder(
      tester,
      enabled: true,
    );

    await tester.sendKeyEvent(LogicalKeyboardKey.keyB);
    await tester.pump();
    events.clear();

    await tester.sendKeyEvent(LogicalKeyboardKey.keyB);
    await tester.pump();

    expect(events.length, 2);
    expect(events[0].down, isTrue);
    expect(events[1].down, isFalse);
  });

  testWidgets('会话断开（enabled 由真变假）时补发按住的 up，防远端卡键', (
    WidgetTester tester,
  ) async {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    Widget build(bool enabled) => MaterialApp(
      home: Scaffold(
        body: KeyboardForwarder(
          enabled: enabled,
          onInput: (DesktopInputEvent event) {
            events.add(event);
            return 0;
          },
          child: const Padding(
            padding: EdgeInsets.all(24),
            child: TextField(key: Key('probeField')),
          ),
        ),
      ),
    );

    await tester.pumpWidget(build(true));
    await tester.pump();

    // 只发 down，不收 up：模拟「用户按住键时连接断了」。
    await tester.sendKeyDownEvent(LogicalKeyboardKey.keyC);
    await tester.pump();
    expect(events.where((DesktopInputEvent e) => e.down).length, 1);

    await tester.pumpWidget(build(false));
    await tester.pump();

    final List<DesktopInputEvent> ups = events
        .where((DesktopInputEvent e) => !e.down)
        .toList();
    expect(ups.length, 1, reason: '断开时必须把本地按住的键抬起');
    expect(ups.first.scanCode, 0x2e, reason: 'C 键是 0x2E');
  });

  group('修饰键状态：多个来源共用一个键时按计数记账', () {
    test('两个来源各持有一次 Ctrl：先抬一个不算彻底抬起', () {
      final SharedModifierState shared = SharedModifierState();
      expect(shared.mask, 0);

      // 两个来源各持一份（键盘转发 + 将来任何第二条通道）。
      expect(shared.hold(0x1d), isTrue, reason: '第一次 hold 是从无到有');
      expect(shared.hold(0x1d), isFalse, reason: '第二个来源不应触发重复 down');
      expect(shared.mask, inputModifierCtrl);

      // 一个来源抬起：另一个还在，掩码不能归零。
      expect(shared.release(0x1d), isFalse, reason: '计数归零前不算彻底抬起');
      expect(shared.mask, inputModifierCtrl, reason: '另一个来源还按着，Ctrl 仍按着');

      // 最后一个来源抬起：此时才彻底抬起。
      expect(shared.release(0x1d), isTrue);
      expect(shared.mask, 0);
      expect(shared.release(0x1d), isFalse, reason: '重复 release 不能把计数打成负数');
    });

    test('clear 交回此前按着的键，掩码随之归零', () {
      final SharedModifierState shared = SharedModifierState();
      shared.hold(0x1d);
      shared.hold(0x2a);
      expect(shared.clear(), <int>{0x1d, 0x2a});
      expect(shared.mask, 0);
      expect(shared.isEmpty, isTrue);
    });

    test('左右修饰键归到同一位，右侧 Ctrl 也算 ctrl', () {
      expect(modifierBitFor(0x1d), inputModifierCtrl);
      expect(modifierBitFor(0x1d | scancodeExtendedBit), inputModifierCtrl);
      expect(modifierBitFor(0x2a), inputModifierShift, reason: '左 Shift');
      expect(modifierBitFor(0x36), inputModifierShift, reason: '右 Shift');
      expect(modifierBitFor(0x38), inputModifierAlt);
      expect(modifierBitFor(0x38 | scancodeExtendedBit), inputModifierAlt);
      expect(modifierBitFor(0x1e), 0, reason: '字母键不是修饰键');
    });
  });

  group('R-03 修饰键的原始 up 只在最后一个持有者手上发', () {
    testWidgets('另一条通道还按着 Ctrl 时，物理抬起不转发原始 up', (WidgetTester tester) async {
      final SharedModifierState shared = SharedModifierState();
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: KeyboardForwarder(
              enabled: true,
              modifiers: shared,
              onInput: (DesktopInputEvent event) {
                events.add(event);
                return 0;
              },
              child: const SizedBox.expand(),
            ),
          ),
        ),
      );
      await tester.pump();

      await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      expect(events.single.down, isTrue);
      expect(shared.isHeld(0x1d), isTrue);

      // 第二个来源也持有同一个 Ctrl：共享状态里变成两份。
      // 这里直接用状态层制造第二个持有者，模拟将来任何第二条转发通道。
      expect(shared.hold(0x1d), isFalse, reason: '物理键盘已经持有，这里只是加计数');
      events.clear();

      await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      expect(
        events,
        isEmpty,
        reason: '宿主收到 Ctrl up 会同步自己的 held 标志，提前发会让远端后续 Ctrl+A 失效',
      );
      expect(shared.isHeld(0x1d), isTrue, reason: '另一份还持有，共享状态不能清空');
      expect(shared.mask, inputModifierCtrl);
    });
  });

  group('R-04 失焦/切后台时补发按住的 up', () {
    testWidgets('焦点被别的控件抢走时补发 up', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await tester.pumpWidget(
        forwarderAndElsewhere(enabled: true, events: events),
      );
      await tester.pump();

      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      expect(events.single.down, isTrue);

      // 用户点了外面的输入框：Alt+Tab 切到别的窗口时走的是同一条焦点丢失路径。
      await tester.tap(find.byKey(const Key('elsewhere')));
      await tester.pump();

      expect(events.length, 2);
      expect(events.last.down, isFalse, reason: '不补 up 远端就卡键');
      expect(events.last.scanCode, 0x1e);

      // 失焦后重复定时器也要停掉，否则远端会一直收到按下。
      await tester.pump(kKeyRepeatInitialDelay + kKeyRepeatInterval * 2);
      expect(events.length, 2, reason: '失焦后不该再有补发');
    });

    testWidgets('应用切到后台时补发 up', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await tester.pumpWidget(
        forwarderAndElsewhere(enabled: true, events: events),
      );
      await tester.pump();

      await tester.sendKeyDownEvent(LogicalKeyboardKey.arrowLeft);
      events.clear();

      await sendLifecycle(tester, AppLifecycleState.inactive);

      expect(events.single.down, isFalse, reason: '切到后台后窗口收不到 KeyUp，必须自己补');
      expect(events.single.scanCode, 0x4b | scancodeExtendedBit);

      // 还原生命周期，避免影响后面的用例。
      await sendLifecycle(tester, AppLifecycleState.resumed);
    });
  });

  group('R-05 长按重复', () {
    testWidgets('按住普通键：首次延迟后本地补发按下，抬起后停止', (
      WidgetTester tester,
    ) async {
      final List<DesktopInputEvent> events = await pumpForwarder(
        tester,
        enabled: true,
      );

      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      expect(events.length, 1, reason: '按下先转发一条');

      await tester.pump(kKeyRepeatInitialDelay);
      expect(events.length, 2, reason: '首次延迟到点补发一条按下');
      expect(events.last.down, isTrue);
      expect(events.last.scanCode, 0x1e);

      await tester.pump(kKeyRepeatInterval);
      expect(events.length, 3, reason: '之后按固定间隔补发');

      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
      expect(events.last.down, isFalse);
      final int afterUp = events.length;
      await tester.pump(kKeyRepeatInterval * 5);
      expect(events.length, afterUp, reason: '抬起之后不再补发');
    });

    testWidgets('系统报的重复事件不转发（重复由本地补发）', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpForwarder(
        tester,
        enabled: true,
      );

      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      expect(events.length, 1);

      await tester.sendKeyRepeatEvent(LogicalKeyboardKey.keyA);
      expect(
        events.length,
        1,
        reason: '系统重复再转发一次，远端就会看到两套节奏叠加',
      );

      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
    });

    testWidgets('按住修饰键不补发（按住 Ctrl 不需要连发）', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = await pumpForwarder(
        tester,
        enabled: true,
      );

      await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      expect(events.length, 1);

      await tester.pump(kKeyRepeatInitialDelay + kKeyRepeatInterval * 3);
      expect(events.length, 1, reason: '修饰键不排重复');

      await tester.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      expect(events.last.down, isFalse);
    });
  });

  group('R-06 重连后重新取回焦点', () {
    testWidgets('断开后重连时重新取焦点，物理键盘无需点击即可打字', (WidgetTester tester) async {
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      await tester.pumpWidget(
        forwarderAndElsewhere(enabled: true, events: events),
      );
      await tester.pump();

      // 用户点了别处，焦点离开转发器；autofocus 只在第一次挂载时生效，不会自己回来。
      await tester.tap(find.byKey(const Key('elsewhere')));
      await tester.pump();

      await tester.pumpWidget(
        forwarderAndElsewhere(enabled: false, events: events),
      );
      await tester.pump();
      await tester.pumpWidget(
        forwarderAndElsewhere(enabled: true, events: events),
      );
      await tester.pump(); // post-frame 回调里请求焦点
      await tester.pump(); // 焦点变更在微任务里落地

      events.clear();
      await tester.sendKeyEvent(LogicalKeyboardKey.keyA);
      expect(
        events.map((DesktopInputEvent event) => event.down).toList(),
        <bool>[true, false],
        reason: '重连后不重新取焦点，物理键盘就完全没反应',
      );
    });
  });
}
