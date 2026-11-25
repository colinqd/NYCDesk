import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/input_pad_state.dart'
    show
        SharedModifierState,
        inputModifierAlt,
        inputModifierCtrl,
        inputModifierShift,
        modifierBitFor,
        scancodeExtendedBit;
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

  group('两条通道共用修饰键状态（跨通道掩码必须与事实一致）', () {
    testWidgets('物理 Ctrl 按住期间，输入板应带上 ctrl 位而不是把它掐掉', (
      WidgetTester tester,
    ) async {
      final SharedModifierState shared = SharedModifierState();
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      int emit(DesktopInputEvent e) {
        events.add(e);
        return 0;
      }

      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: KeyboardForwarder(
              enabled: true,
              onInput: emit,
              modifiers: shared,
              child: SizedBox(
                width: 400,
                height: 440,
                child: SessionInputPad(
                  enabled: true,
                  onInput: emit,
                  modifiers: shared,
                ),
              ),
            ),
          ),
        ),
      );
      await tester.pump();

      // 1) 按住物理 Ctrl。
      await tester.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      await tester.pump();
      final DesktopInputEvent ctrlDown = events
          .lastWhere((DesktopInputEvent e) => e.down && e.scanCode == 0x1d);
      expect(ctrlDown.modifiers, inputModifierCtrl);

      // 2) 用输入板点 A。若两条通道各算各的掩码，这里的 modifiers 会是 0，
      //    远端 SyncModifier(false, ...) 就会给真实按着的 Ctrl 补一条 KEYUP ——
      //    用户的 Ctrl 被凭空松开，Ctrl+A 变成纯 A。
      events.clear();
      await tester.tap(find.text('A'));
      await tester.pump();

      final DesktopInputEvent aDown = events.firstWhere(
        (DesktopInputEvent e) => e.kind == desktopInputKey && e.scanCode == 0x1e,
      );
      expect(
        aDown.modifiers & inputModifierCtrl,
        inputModifierCtrl,
        reason: '输入板发出的 A 必须声明 ctrl 仍按着，否则远端会把 Ctrl 掐掉',
      );
    });

    testWidgets('输入板锁着 Shift 时，物理字母键也要带上 shift 位', (
      WidgetTester tester,
    ) async {
      final SharedModifierState shared = SharedModifierState();
      final List<DesktopInputEvent> events = <DesktopInputEvent>[];
      int emit(DesktopInputEvent e) {
        events.add(e);
        return 0;
      }

      await tester.pumpWidget(
        MaterialApp(
          home: Scaffold(
            body: KeyboardForwarder(
              enabled: true,
              onInput: emit,
              modifiers: shared,
              child: SizedBox(
                width: 400,
                height: 440,
                child: SessionInputPad(
                  enabled: true,
                  onInput: emit,
                  modifiers: shared,
                ),
              ),
            ),
          ),
        ),
      );
      await tester.pump();

      // 点一下 Shift 锁定（粘滞）。
      await tester.tap(find.text('Shift'));
      await tester.pump();

      events.clear();
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyW);
      await tester.pump();

      final DesktopInputEvent wDown = events.firstWhere(
        (DesktopInputEvent e) => e.kind == desktopInputKey && e.scanCode == 0x11,
      );
      expect(
        wDown.modifiers & inputModifierShift,
        inputModifierShift,
        reason: '物理键通道必须继承输入板的粘滞 Shift，否则远端收到小写 w',
      );
    });

    test('共享状态用计数区分「物理键盘与输入板同时持有同一个键」', () {
      final SharedModifierState shared = SharedModifierState();
      expect(shared.mask, 0);

      // 物理键盘按下 Ctrl，输入板也锁定 Ctrl：两个来源各持一份。
      expect(shared.hold(0x1d), isTrue, reason: '第一次 hold 是从无到有');
      expect(shared.hold(0x1d), isFalse, reason: '第二个来源不应触发重复 down');
      expect(shared.mask, inputModifierCtrl);

      // 物理键盘抬起：输入板那份还在，掩码不能归零。
      expect(shared.release(0x1d), isFalse, reason: '计数归零前不算彻底抬起');
      expect(shared.mask, inputModifierCtrl, reason: '输入板还锁着，Ctrl 仍按着');

      // 输入板解锁：此时才彻底抬起。
      expect(shared.release(0x1d), isTrue);
      expect(shared.mask, 0);
      expect(shared.release(0x1d), isFalse, reason: '重复 release 不能把计数打成负数');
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
}
