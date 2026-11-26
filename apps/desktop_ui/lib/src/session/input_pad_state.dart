import '../../native/desktop_native.dart';
import '../../protocol/gen/messages_gen.dart' show ProtocolConstants;

/// `Input.modifiers` 的位定义，与 `native/common/include/nycdesk/input/input_pipeline.hpp`
/// 的 `kInputModifier*` 一字不差地对应（协议层不做枚举校验，值错就是修饰键状态错）。
const int inputModifierCtrl = 0x0001;
const int inputModifierAlt = 0x0002;
const int inputModifierShift = 0x0004;
const int inputModifierMeta = 0x0008;

/// `ScanCode` 的 E0 扩展位（`docs/contracts.md` §4：bit8，**不是** 0xE000 记法）。
///
/// 方向键在 set-1 里是 E0 前缀键，漏掉这一位会被对端注入成小键盘 4/6/8/2 ——
/// 光标不动、反而在数字键盘上乱敲，是「长按方向键没反应」最隐蔽的一种成因。
///
/// 值直接取生成物，不在这里写 0x0100：协议常量手写一份就等于给漂移留了个入口。
const int scancodeExtendedBit = ProtocolConstants.scancodeExtendedBit;

/// 扫描码 → `Input.modifiers` 位。
///
/// 只收**修饰键本身**的扫描码：0x1D 左 Ctrl、0x2A 左 Shift、0x38 左 Alt、
/// 0x1D|E0 右 Ctrl、0x36 右 Shift、0x38|E0 右 Alt、0x5B/0x5C Win。
/// 左右不分到同一位：协议位宽只有一个 ctrl/shift/alt/meta，远端也只关心
/// 「有没有按着」，不区分左右（左侧注入 VK_LCONTROL 就足够触发系统快捷键）。
int modifierBitFor(int scanCode) {
  // 不用 switch：Dart 的 case 模式不支持 `|` 组合常量，写成一串 if 更直白。
  if (scanCode == 0x1D || scanCode == (0x1D | scancodeExtendedBit)) {
    return inputModifierCtrl;
  }
  if (scanCode == 0x2A || scanCode == 0x36) {
    return inputModifierShift;
  }
  if (scanCode == 0x38 || scanCode == (0x38 | scancodeExtendedBit)) {
    return inputModifierAlt;
  }
  if (scanCode == (0x5B | scancodeExtendedBit) ||
      scanCode == (0x5C | scancodeExtendedBit)) {
    return inputModifierMeta;
  }
  return 0;
}

/// 物理键盘与输入板**共用**的修饰键状态。
///
/// 为什么必须共用：两条通道都会产生按键事件，而 `Input.modifiers` 是「当前修饰键
/// 状态」的**全覆盖**声明 —— 对端 `WinInput::Key` 会按它把真实修饰键同步成声明的样子
/// （`SyncModifier` 在 want=false 且系统仍按下时会主动注入 KEYUP）。
///
/// 如果两条通道各算各的掩码：
///   * 用户按住物理 Ctrl（转发也发了 0x1D down），再用输入板点 A —— 输入板算出的掩码
///     是 0，远端会把刚按下的 Ctrl 掐掉，用户看到「Ctrl 松手了」；
///   * 反方向同理：输入板锁着 Ctrl，用户按物理 A —— 物理通道掩码为 0，Ctrl 又被掐。
///
/// 共用一份状态后，任何一条通道发出的掩码都等于「两条通道合起来真实按着哪些修饰键」，
/// 与被注入到远端的实际状态一致，声明和事实不再互相打架。
class SharedModifierState {
  /// 仍按着的修饰键扫描码 → 计数（物理键盘与粘滞锁定可能同时持有同一个键）。
  final Map<int, int> _held = <int, int>{};

  int get mask {
    int mask = 0;
    for (final int scanCode in _held.keys) {
      mask |= modifierBitFor(scanCode);
    }
    return mask;
  }

  bool get isEmpty => _held.isEmpty;

  bool isHeld(int scanCode) => _held.containsKey(scanCode);

  /// 记一次修饰键按下；返回 true 表示这是「从无到有」，调用方据此决定要不要发 down。
  bool hold(int scanCode) {
    final int count = (_held[scanCode] ?? 0) + 1;
    _held[scanCode] = count;
    return count == 1;
  }

  /// 记一次修饰键抬起；返回 true 表示这个键**彻底**抬起了（计数归零）。
  bool release(int scanCode) {
    final int count = _held[scanCode] ?? 0;
    if (count <= 0) {
      return false;
    }
    if (count == 1) {
      _held.remove(scanCode);
      return true;
    }
    _held[scanCode] = count - 1;
    return false;
  }

  /// 清空并返回此前按着的扫描码（调用方负责补发 up）。
  Set<int> clear() {
    final Set<int> was = _held.keys.toSet();
    _held.clear();
    return was;
  }
}


/// 输入板的按键状态机：粘滞修饰键 + 按住中的键，纯逻辑不依赖 Flutter，可直接单测。
///
/// 所有方法返回**应当发出的**事件列表，由 widget 原样转发给 [onInput]；
/// 这样「什么时候该发 down/up」这件事只有一处实现，不会在 UI 里散落成条件分支。
class InputPadState {
  InputPadState({SharedModifierState? sharedModifiers})
    : _shared = sharedModifiers ?? SharedModifierState();

  /// 与全键盘通道共用的修饰键状态（见 [SharedModifierState] 的类注释）。
  final SharedModifierState _shared;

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
  /// 取的是**两条通道合并后**的状态：对端 `WinInput::Key` 在注入按键前会按这个掩码
  /// 把真实修饰键同步成声明的样子，若这里只算输入板自己的锁定态，用户按住物理 Ctrl
  /// 时输入板任何一次点击都会把远端的 Ctrl 掐掉。
  int get modifierMask => _shared.mask;

  /// 粘滞修饰键切换：未锁定 → 发 down 并锁定；已锁定 → 发 up 并解锁。
  List<DesktopInputEvent> toggleModifier(int scanCode) {
    if (_lockedModifiers.remove(scanCode)) {
      // 先解锁再算掩码，up 事件才不带「自己还按着」的位。
      // 若物理键盘也按着同一个键，_shared 里的计数不会归零，掩码仍是「按着」——
      // 这正是想要的结果：远端确实还按着（物理键盘发的 down 还没抬）。
      _shared.release(scanCode);
      // R-03：别的通道仍持有这个修饰键时，原始 up 必须留给最后一个持有者。
      // 宿主收到修饰键 up 会按原始事件同步自己的 held 标志，但系统层的释放已经发生；
      // 提前发 up 会让远端后续 Ctrl+A 失效（held 仍为 true，不再重新按下）。
      if (_shared.isHeld(scanCode)) {
        return const <DesktopInputEvent>[];
      }
      return <DesktopInputEvent>[_keyEvent(scanCode, down: false)];
    }
    _lockedModifiers.add(scanCode);
    _shared.hold(scanCode);
    return <DesktopInputEvent>[_keyEvent(scanCode, down: true)];
  }

  /// 普通键按下。同一指针重复 down（Flutter 不会，但兜底）或同一键已有别的指针按着时不重发。
  List<DesktopInputEvent> pressKey(int pointer, int scanCode) {
    _pointerKeys[pointer] = scanCode;
    if (_heldKeys.contains(scanCode)) {
      return const <DesktopInputEvent>[]; // 多指同键：第一个 down 已经生效
    }
    _heldKeys.add(scanCode);
    if (modifierBitFor(scanCode) != 0) {
      _shared.hold(scanCode);
    }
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
    // 修饰键必须从共享状态里退出，否则掩码永久带着这一位（远端以为 Ctrl 一直按着）。
    _shared.release(scanCode);
    // R-03：物理键盘也按着同一个修饰键时，原始 up 留给最后一个持有者——
    // 提前发 up 会让宿主注入 KEYUP，而它的 ctrl_held 仍为 true，之后带 Ctrl 的键不再补按下。
    if (modifierBitFor(scanCode) != 0 && _shared.isHeld(scanCode)) {
      return const <DesktopInputEvent>[];
    }
    return <DesktopInputEvent>[_keyEvent(scanCode, down: false)];
  }

  /// 断开/禁用时的兜底：把锁定的修饰键和仍按着的键全部抬起并清空状态。
  ///
  /// 对端虽然有 ReleaseAll，但本地状态如果不清，重连后第一次点 Ctrl 会变成「解锁」
  /// 而不是「按下」，用户看到的是「键盘反了」。
  ///
  /// 只清**输入板自己的**修饰键锁定记录，不碰物理键盘那一路（物理键的抬起由
  /// [KeyboardForwarder] 自己负责补发），但掩码要一起算——因为 up 事件也要带
  /// 正确掩码，否则远端收到「带 Ctrl 位的 Ctrl up」会先按 Ctrl 再抬，产生抖动。
  List<DesktopInputEvent> releaseAll() {
    final List<DesktopInputEvent> events = <DesktopInputEvent>[];
    for (final int scanCode in _heldKeys) {
      events.add(_keyEvent(scanCode, down: false));
      _shared.release(scanCode);
    }
    _heldKeys.clear();
    _pointerKeys.clear();
    // 修饰键最后释放：上面的 up 事件还带着修饰键掩码，语义与真实松手顺序一致。
    for (final int scanCode in _lockedModifiers) {
      events.add(_keyEvent(scanCode, down: false));
      _shared.release(scanCode);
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
