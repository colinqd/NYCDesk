// PC/AT Set-1 扫描码表（物理键 → 扫描码）。
//
// 为什么需要这张表而不是用 KeyEvent.character：
//   字符（'a' / '你' / '!'）与物理键不是一一对应——'a' 和 'A' 是同一个物理键，
//   '!' 在美式键盘上是 Shift+1，中文更是根本不对应任何物理键。远端注入需要的是
//   「哪个物理键按下/抬起」，由被控端按**它自己的**键盘布局解释。给字符就变成
//   「主控端布局决定远端输入」，跨布局必然错。所以这里只做物理键 → 扫描码。
//
// 为什么必须区分 E0 扩展键：
//   Set-1 里有一批键和主键区共用同一个扫描码字节，靠 E0 前缀字节区分：
//     0x4B 既是小键盘 4，也是方向左（E0 4B）
//     0x1C 既是主键盘 Enter，也是小键盘 Enter（E0 1C）
//     0x1D 既是左 Ctrl，也是右 Ctrl（E0 1D）
//   协议把 E0 折叠成一位标志（scancodeExtendedBit = 0x0100，见 protocol.toml
//   scancode_extended_bit），所以方向左要编码成 0x014B 而不是 0x4B。
//   漏掉这一位，远端会把「方向左」注入成「小键盘 4」——用户看到的是光标乱跳或
//   输入框里出现数字，而且很难联想到是扫描码问题。
//
// 未收录的键一律返回 null，不猜：
//   猜错的后果是往远端注入一个完全无关的键（例如把媒体键当成字母），
//   比「不响应」严重得多。

import 'package:flutter/foundation.dart' show visibleForTesting;
import 'package:flutter/services.dart';

import 'shared_modifier_state.dart' show scancodeExtendedBit;

/// 物理键 → PC/AT Set-1 扫描码；未收录返回 null。
///
/// E0 区键已按协议约定折叠好扩展位（`| scancodeExtendedBit`）。
int? scanCodeFor(PhysicalKeyboardKey key) => _scanCodes[key];

/// 判断某物理键是否属于 E0 扩展区（用于测试与诊断，不参与转发逻辑）。
bool isExtendedKey(PhysicalKeyboardKey key) {
  final int? code = _scanCodes[key];
  return code != null && (code & scancodeExtendedBit) != 0;
}

/// 只读暴露整张表，供单测做唯一性/覆盖度断言。
///
/// 用 `@visibleForTesting` 而不是把它变成公开 API：这张表是实现细节，
/// 产品代码只应通过 [scanCodeFor] / [isExtendedKey] 访问，
/// 直接遍历表会让调用方依赖「表里有什么」这个易变事实。
@visibleForTesting
Map<PhysicalKeyboardKey, int> scanCodeEntriesForTest() => _scanCodes;

/// 映射表本体。
///
/// 键位来源：微软 "Keyboard Scan Code Specification" 的 Set-1 make code。
/// 只收录**能可靠跨布局对应到同一个物理位置**的键——功能键区、主键区、方向键、
/// 编辑键区、小键盘。刻意不收录：
///   * 各国键盘特有键（如日文 変換/無変換）——不同布局位置不同，强行映射只会更乱；
///   * 媒体键/浏览器键——Set-1 无稳定编码，各家驱动不同；
///   * PrintScreen/SysRq——它的历史行为特殊（E0 2A E0 37 三字节序列），
///     单字节模型表达不准确，宁可不支持。
///
/// 为什么是 final 而不是 const：`PhysicalKeyboardKey` 重写了 `==`/`hashCode`
/// （它的相等性是按 usbHidUsage 判定的），Dart 不允许这类对象作为 const map 的键。
final Map<PhysicalKeyboardKey, int> _scanCodes = <PhysicalKeyboardKey, int>{
  // ---- 字母区（Set-1 主键区）----
  PhysicalKeyboardKey.keyA: 0x1E,
  PhysicalKeyboardKey.keyB: 0x30,
  PhysicalKeyboardKey.keyC: 0x2E,
  PhysicalKeyboardKey.keyD: 0x20,
  PhysicalKeyboardKey.keyE: 0x12,
  PhysicalKeyboardKey.keyF: 0x21,
  PhysicalKeyboardKey.keyG: 0x22,
  PhysicalKeyboardKey.keyH: 0x23,
  PhysicalKeyboardKey.keyI: 0x17,
  PhysicalKeyboardKey.keyJ: 0x24,
  PhysicalKeyboardKey.keyK: 0x25,
  PhysicalKeyboardKey.keyL: 0x26,
  PhysicalKeyboardKey.keyM: 0x32,
  PhysicalKeyboardKey.keyN: 0x31,
  PhysicalKeyboardKey.keyO: 0x18,
  PhysicalKeyboardKey.keyP: 0x19,
  PhysicalKeyboardKey.keyQ: 0x10,
  PhysicalKeyboardKey.keyR: 0x13,
  PhysicalKeyboardKey.keyS: 0x1F,
  PhysicalKeyboardKey.keyT: 0x14,
  PhysicalKeyboardKey.keyU: 0x16,
  PhysicalKeyboardKey.keyV: 0x2F,
  PhysicalKeyboardKey.keyW: 0x11,
  PhysicalKeyboardKey.keyX: 0x2D,
  PhysicalKeyboardKey.keyY: 0x15,
  PhysicalKeyboardKey.keyZ: 0x2C,

  // ---- 数字行 ----
  PhysicalKeyboardKey.digit1: 0x02,
  PhysicalKeyboardKey.digit2: 0x03,
  PhysicalKeyboardKey.digit3: 0x04,
  PhysicalKeyboardKey.digit4: 0x05,
  PhysicalKeyboardKey.digit5: 0x06,
  PhysicalKeyboardKey.digit6: 0x07,
  PhysicalKeyboardKey.digit7: 0x08,
  PhysicalKeyboardKey.digit8: 0x09,
  PhysicalKeyboardKey.digit9: 0x0A,
  PhysicalKeyboardKey.digit0: 0x0B,
  PhysicalKeyboardKey.minus: 0x0C,
  PhysicalKeyboardKey.equal: 0x0D,
  PhysicalKeyboardKey.backquote: 0x29,
  PhysicalKeyboardKey.backslash: 0x2B,

  // ---- 控制键 ----
  PhysicalKeyboardKey.escape: 0x01,
  PhysicalKeyboardKey.backspace: 0x0E,
  PhysicalKeyboardKey.tab: 0x0F,
  PhysicalKeyboardKey.enter: 0x1C,
  PhysicalKeyboardKey.space: 0x39,
  PhysicalKeyboardKey.capsLock: 0x3A,

  // ---- 标点 ----
  PhysicalKeyboardKey.bracketLeft: 0x1A,
  PhysicalKeyboardKey.bracketRight: 0x1B,
  PhysicalKeyboardKey.semicolon: 0x27,
  PhysicalKeyboardKey.quote: 0x28,
  PhysicalKeyboardKey.comma: 0x33,
  PhysicalKeyboardKey.period: 0x34,
  PhysicalKeyboardKey.slash: 0x35,

  // ---- 功能键 ----
  PhysicalKeyboardKey.f1: 0x3B,
  PhysicalKeyboardKey.f2: 0x3C,
  PhysicalKeyboardKey.f3: 0x3D,
  PhysicalKeyboardKey.f4: 0x3E,
  PhysicalKeyboardKey.f5: 0x3F,
  PhysicalKeyboardKey.f6: 0x40,
  PhysicalKeyboardKey.f7: 0x41,
  PhysicalKeyboardKey.f8: 0x42,
  PhysicalKeyboardKey.f9: 0x43,
  PhysicalKeyboardKey.f10: 0x44,
  PhysicalKeyboardKey.f11: 0x57,
  PhysicalKeyboardKey.f12: 0x58,

  // ---- 修饰键（左侧不带 E0）----
  PhysicalKeyboardKey.controlLeft: 0x1D,
  PhysicalKeyboardKey.shiftLeft: 0x2A,
  PhysicalKeyboardKey.altLeft: 0x38,
  PhysicalKeyboardKey.metaLeft: 0x5B | scancodeExtendedBit,  // E0 5B = 左 Win

  // ---- 修饰键（右侧属 E0 区，漏扩展位会被当成左键或字母）----
  PhysicalKeyboardKey.controlRight: 0x1D | scancodeExtendedBit,
  PhysicalKeyboardKey.shiftRight: 0x36,  // 右 Shift 不在 E0 区，是独立扫描码 0x36
  PhysicalKeyboardKey.altRight: 0x38 | scancodeExtendedBit,
  PhysicalKeyboardKey.metaRight: 0x5C | scancodeExtendedBit,  // E0 5C = 右 Win

  // ---- 方向键（E0 区，与数字小键盘共用扫描码字节）----
  PhysicalKeyboardKey.arrowUp: 0x48 | scancodeExtendedBit,
  PhysicalKeyboardKey.arrowDown: 0x50 | scancodeExtendedBit,
  PhysicalKeyboardKey.arrowLeft: 0x4B | scancodeExtendedBit,
  PhysicalKeyboardKey.arrowRight: 0x4D | scancodeExtendedBit,

  // ---- 编辑键区（E0 区）----
  PhysicalKeyboardKey.insert: 0x52 | scancodeExtendedBit,
  PhysicalKeyboardKey.delete: 0x53 | scancodeExtendedBit,
  PhysicalKeyboardKey.home: 0x47 | scancodeExtendedBit,
  PhysicalKeyboardKey.end: 0x4F | scancodeExtendedBit,
  PhysicalKeyboardKey.pageUp: 0x49 | scancodeExtendedBit,
  PhysicalKeyboardKey.pageDown: 0x51 | scancodeExtendedBit,

  // ---- 锁定键 ----
  PhysicalKeyboardKey.numLock: 0x45 | scancodeExtendedBit,
  PhysicalKeyboardKey.scrollLock: 0x46,

  // ---- 小键盘（NumLock 开启时与数字键等价，关闭时是导航键；扫描码固定）----
  PhysicalKeyboardKey.numpad0: 0x52,
  PhysicalKeyboardKey.numpad1: 0x4F,
  PhysicalKeyboardKey.numpad2: 0x50,
  PhysicalKeyboardKey.numpad3: 0x51,
  PhysicalKeyboardKey.numpad4: 0x4B,
  PhysicalKeyboardKey.numpad5: 0x4C,
  PhysicalKeyboardKey.numpad6: 0x4D,
  PhysicalKeyboardKey.numpad7: 0x47,
  PhysicalKeyboardKey.numpad8: 0x48,
  PhysicalKeyboardKey.numpad9: 0x49,
  PhysicalKeyboardKey.numpadDecimal: 0x53,
  PhysicalKeyboardKey.numpadAdd: 0x4E,
  PhysicalKeyboardKey.numpadSubtract: 0x4A,
  PhysicalKeyboardKey.numpadMultiply: 0x37,
  PhysicalKeyboardKey.numpadDivide: 0x35 | scancodeExtendedBit,
  PhysicalKeyboardKey.numpadEnter: 0x1C | scancodeExtendedBit,
};
