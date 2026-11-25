import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/native/desktop_native.dart';
import 'package:nycdesk_desktop_ui/src/session/input_pad_state.dart';

void main() {
  test('修饰键粘滞：第一次 down 并锁定，第二次 up 并解锁', () {
    final InputPadState state = InputPadState();

    final List<DesktopInputEvent> down = state.toggleModifier(0x1D);
    expect(down.single.down, isTrue);
    expect(down.single.scanCode, 0x1D);
    expect(state.isModifierLocked(0x1D), isTrue);
    expect(state.modifierMask, inputModifierCtrl);

    final List<DesktopInputEvent> up = state.toggleModifier(0x1D);
    expect(up.single.down, isFalse);
    expect(state.isModifierLocked(0x1D), isFalse);
    expect(state.modifierMask, 0);
  });

  test('多个修饰键可同时锁定，掩码按位叠加', () {
    final InputPadState state = InputPadState();
    state.toggleModifier(0x1D);
    state.toggleModifier(0x2A);

    expect(state.modifierMask, inputModifierCtrl | inputModifierShift);
  });

  test('修饰键不自动释放：普通键按下抬起后仍保持锁定', () {
    final InputPadState state = InputPadState();
    state.toggleModifier(0x1D);

    state.pressKey(1, 0x1E);
    state.releaseKey(1);

    expect(state.isModifierLocked(0x1D), isTrue);
    expect(state.lockedModifiers, <int>{0x1D});
  });

  test('普通键 down/up 严格成对，重复 down 不重复发', () {
    final InputPadState state = InputPadState();

    expect(state.pressKey(1, 0x0148).single.down, isTrue);
    expect(state.pressKey(1, 0x0148), isEmpty); // 同指针重复 down
    final List<DesktopInputEvent> up = state.releaseKey(1);
    expect(up.single.down, isFalse);
    expect(state.releaseKey(1), isEmpty); // 已抬起，再抬不重复发
  });

  test('多指按同一键：只在最后一根手指离开时发 up', () {
    final InputPadState state = InputPadState();
    state.pressKey(1, 0x1E);
    expect(state.pressKey(2, 0x1E), isEmpty);
    expect(state.releaseKey(1), isEmpty);
    expect(state.releaseKey(2).single.down, isFalse);
  });

  test('releaseAll 先抬普通键再抬修饰键，并清空全部状态', () {
    final InputPadState state = InputPadState();
    state.toggleModifier(0x1D);
    state.pressKey(1, 0x1E);

    final List<DesktopInputEvent> events = state.releaseAll();

    expect(events.map((DesktopInputEvent event) => event.scanCode), <int>[
      0x1E,
      0x1D,
    ]);
    expect(events.every((DesktopInputEvent event) => !event.down), isTrue);
    expect(state.hasLockedModifiers, isFalse);
    // 普通键的 up 仍带着修饰键掩码，等价于真实松手顺序。
    expect(events.first.modifiers, inputModifierCtrl);

    expect(state.releaseAll(), isEmpty);
  });
}
