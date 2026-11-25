import '../../native/desktop_native.dart';

/// `Input.modifiers` 的位定义，与 `native/common/include/nycdesk/input/input_pipeline.hpp`
/// 的 `kInputModifier*` 一字不差地对应（协议层不做枚举校验，值错就是修饰键状态错）。
const int inputModifierCtrl = 0x0001;
const int inputModifierAlt = 0x0002;
const int inputModifierShift = 0x0004;

/// `ScanCode` 的 E0 扩展位（`docs/contracts.md` §4：bit8，**不是** 0xE000 记法）。
///
/// 方向键在 set-1 里是 E0 前缀键，漏掉这一位会被对端注入成小键盘 4/6/8/2 ——
/// 光标不动、反而在数字键盘上乱敲，是「长按方向键没反应」最隐蔽的一种成因。
const int scancodeExtendedBit = 0x0100;

/// 输入板的按键状态机：粘滞修饰键 + 按住中的键，纯逻辑不依赖 Flutter，可直接单测。
///
/// 所有方法返回**应当发出的**事件列表，由 widget 原样转发给 [onInput]；
/// 这样「什么时候该发 down/up」这件事只有一处实现，不会在 UI 里散落成条件分支。
class InputPadState {
  /// 已锁定的修饰键扫描码（粘滞：点一下锁定、再点一下解锁）。
  final Set<int> _lockedModifiers = <int>{};

  /// 指针 id → 该指针正按住/按过的键扫描码；多指同时按同一个键时靠它去重。
  final Map<int, int> _pointerKeys = <int, int>{};

  /// 当前仍有指针按着的键扫描码（up 只在最后一个指针离开时发一次）。
  final Set<int> _heldKeys = <int>{};

  bool get hasLockedModifiers => _lockedModifiers.isNotEmpty;

  Set<int> get lockedModifiers => Set<int>.unmodifiable(_lockedModifiers);

  bool isModifierLocked(int scanCode) => _lockedModifiers.contains(scanCode);

  /// 当前修饰键状态的位掩码，随每条按键事件一起下发。
  ///
  /// 对端 `WinInput::Key` 在注入按键前会按这个掩码同步真实的修饰键状态，
  /// 所以「Ctrl 粘滞 + 点 A」必须让 A 的 down 事件带上 ctrl 位，远端才是 Ctrl+A。
  int get modifierMask {
    int mask = 0;
    if (_lockedModifiers.contains(0x1D)) {
      mask |= inputModifierCtrl;
    }
    if (_lockedModifiers.contains(0x38)) {
      mask |= inputModifierAlt;
    }
    if (_lockedModifiers.contains(0x2A)) {
      mask |= inputModifierShift;
    }
    return mask;
  }

  /// 粘滞修饰键切换：未锁定 → 发 down 并锁定；已锁定 → 发 up 并解锁。
  List<DesktopInputEvent> toggleModifier(int scanCode) {
    if (_lockedModifiers.remove(scanCode)) {
      // 先解锁再算掩码，up 事件才不带「自己还按着」的位。
      return <DesktopInputEvent>[_keyEvent(scanCode, down: false)];
    }
    _lockedModifiers.add(scanCode);
    return <DesktopInputEvent>[_keyEvent(scanCode, down: true)];
  }

  /// 普通键按下。同一指针重复 down（Flutter 不会，但兜底）或同一键已有别的指针按着时不重发。
  List<DesktopInputEvent> pressKey(int pointer, int scanCode) {
    _pointerKeys[pointer] = scanCode;
    if (_heldKeys.contains(scanCode)) {
      return const <DesktopInputEvent>[]; // 多指同键：第一个 down 已经生效
    }
    _heldKeys.add(scanCode);
    return <DesktopInputEvent>[_keyEvent(scanCode, down: true)];
  }

  /// 指针抬起/取消：只有该键上的最后一个指针离开才发 up，保证 down/up 严格成对。
  List<DesktopInputEvent> releaseKey(int pointer) {
    final int? scanCode = _pointerKeys.remove(pointer);
    if (scanCode == null) {
      return const <DesktopInputEvent>[];
    }
    if (_pointerKeys.containsValue(scanCode)) {
      return const <DesktopInputEvent>[]; // 还有另一根手指按着同一个键
    }
    if (!_heldKeys.remove(scanCode)) {
      return const <DesktopInputEvent>[];
    }
    return <DesktopInputEvent>[_keyEvent(scanCode, down: false)];
  }

  /// 断开/禁用时的兜底：把锁定的修饰键和仍按着的键全部抬起并清空状态。
  ///
  /// 对端虽然有 ReleaseAll，但本地状态如果不清，重连后第一次点 Ctrl 会变成「解锁」
  /// 而不是「按下」，用户看到的是「键盘反了」。
  List<DesktopInputEvent> releaseAll() {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    for (final int scanCode in _heldKeys) {
      events.add(_keyEvent(scanCode, down: false));
    }
    _heldKeys.clear();
    _pointerKeys.clear();
    // 修饰键最后释放：上面的 up 事件还带着修饰键掩码，语义与真实松手顺序一致。
    for (final int scanCode in _lockedModifiers) {
      events.add(_keyEvent(scanCode, down: false));
    }
    _lockedModifiers.clear();
    return events;
  }

  DesktopInputEvent _keyEvent(int scanCode, {required bool down}) =>
      DesktopInputEvent(
        kind: desktopInputKey,
        scanCode: scanCode,
        down: down,
        modifiers: modifierMask,
      );
}
