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

/// 转发通道共用的修饰键状态（键盘转发 + 捕获释放）。
///
/// 为什么必须是**一份**状态：`Input.modifiers` 是「当前修饰键状态」的**全覆盖**声明 ——
/// 对端 `WinInput::Key` 会按它把真实修饰键同步成声明的样子（`SyncModifier` 在 want=false
/// 且系统仍按下时会主动注入 KEYUP）。同一个键有多个来源时（左右 Ctrl 各算一次、将来的
/// 第二条通道），按计数记账才能让「谁还按着」这件事不互相掐掉。
///
/// 捕获释放（Esc / 切窗口）必须把这份状态**清空**：远端已经收到 ReleaseAll，本地若还记着
/// 一个按住中的 Ctrl，下一条按键事件的掩码会声明一个并不存在的修饰键，远端会替它按下。
class SharedModifierState {
  /// 仍按着的修饰键扫描码 → 计数（多个来源可能同时持有同一个键）。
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
