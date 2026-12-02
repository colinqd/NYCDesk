// 扫描码表单测：E0 扩展位、关键键位、唯一性、未收录键行为。
//
// 这个套件的价值在于**防回归**：E0 位漏掉过一次（方向键 0x4B vs 0x014B），
// 症状是远端把方向键注入成小键盘数字，肉眼很难联想到扫描码。用断言钉死。

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/shared_modifier_state.dart';
import 'package:nycdesk_desktop_ui/src/session/scan_code_map.dart';

void main() {
  group('scan_code_map 基础映射', () {
    test('主键区扫描码与 Set-1 规范一致', () {
      // 这几个值在协议文档与 CLI selftest 里都被引用，必须与它们一致。
      expect(scanCodeFor(PhysicalKeyboardKey.keyA), 0x1E);
      expect(scanCodeFor(PhysicalKeyboardKey.keyZ), 0x2C);
      expect(scanCodeFor(PhysicalKeyboardKey.digit1), 0x02);
      expect(scanCodeFor(PhysicalKeyboardKey.enter), 0x1C);
      expect(scanCodeFor(PhysicalKeyboardKey.escape), 0x01);
      expect(scanCodeFor(PhysicalKeyboardKey.space), 0x39);
      expect(scanCodeFor(PhysicalKeyboardKey.backspace), 0x0E);
      expect(scanCodeFor(PhysicalKeyboardKey.tab), 0x0F);
    });

    test('功能键 F1–F12 连续映射', () {
      const List<PhysicalKeyboardKey> keys = <PhysicalKeyboardKey>[
        PhysicalKeyboardKey.f1,
        PhysicalKeyboardKey.f2,
        PhysicalKeyboardKey.f3,
        PhysicalKeyboardKey.f4,
        PhysicalKeyboardKey.f5,
        PhysicalKeyboardKey.f6,
        PhysicalKeyboardKey.f7,
        PhysicalKeyboardKey.f8,
        PhysicalKeyboardKey.f9,
        PhysicalKeyboardKey.f10,
      ];
      // F1..F10 是连续的 0x3B..0x44。
      for (int i = 0; i < keys.length; ++i) {
        expect(
          scanCodeFor(keys[i]),
          0x3B + i,
          reason: 'F${i + 1} 应为 0x${(0x3B + i).toRadixString(16)}',
        );
      }
      // F11/F12 不连续（历史原因跳到 0x57/0x58）。
      expect(scanCodeFor(PhysicalKeyboardKey.f11), 0x57);
      expect(scanCodeFor(PhysicalKeyboardKey.f12), 0x58);
    });
  });

  group('E0 扩展位（最易出错的区域）', () {
    test('方向键必须带扩展位', () {
      // 漏掉 | 0x0100 的后果：0x4B 会被远端注入成「小键盘 4」而非「方向左」。
      expect(scanCodeFor(PhysicalKeyboardKey.arrowLeft), 0x4B | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.arrowRight), 0x4D | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.arrowUp), 0x48 | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.arrowDown), 0x50 | scancodeExtendedBit);
    });

    test('编辑键区必须带扩展位', () {
      expect(scanCodeFor(PhysicalKeyboardKey.insert), 0x52 | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.delete), 0x53 | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.home), 0x47 | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.end), 0x4F | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.pageUp), 0x49 | scancodeExtendedBit);
      expect(scanCodeFor(PhysicalKeyboardKey.pageDown), 0x51 | scancodeExtendedBit);
    });

    test('右侧修饰键与 Win 键带扩展位', () {
      expect(
        scanCodeFor(PhysicalKeyboardKey.controlRight),
        0x1D | scancodeExtendedBit,
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.altRight),
        0x38 | scancodeExtendedBit,
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.metaLeft),
        0x5B | scancodeExtendedBit,
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.metaRight),
        0x5C | scancodeExtendedBit,
      );
    });

    test('左侧修饰键与右 Shift 不带扩展位', () {
      // 左 Ctrl 是 0x1D（无 E0），右 Ctrl 才是 E0 1D。两者必须能区分。
      expect(scanCodeFor(PhysicalKeyboardKey.controlLeft), 0x1D);
      expect(scanCodeFor(PhysicalKeyboardKey.shiftLeft), 0x2A);
      expect(scanCodeFor(PhysicalKeyboardKey.altLeft), 0x38);
      // 右 Shift 是独立的 0x36，不在 E0 区（这点常被误判）。
      expect(scanCodeFor(PhysicalKeyboardKey.shiftRight), 0x36);
    });

    test('左侧与右侧修饰键不能映射到同一个值', () {
      // 若相同，远端无法区分左右 Ctrl，组合键语义会错。
      expect(
        scanCodeFor(PhysicalKeyboardKey.controlLeft),
        isNot(scanCodeFor(PhysicalKeyboardKey.controlRight)),
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.altLeft),
        isNot(scanCodeFor(PhysicalKeyboardKey.altRight)),
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.metaLeft),
        isNot(scanCodeFor(PhysicalKeyboardKey.metaRight)),
      );
    });

    test('小键盘 Enter 与主键盘 Enter 必须区分', () {
      // 主 Enter=0x1C，小键盘 Enter=E0 1C。若相同，远端无法区分回车来源。
      expect(scanCodeFor(PhysicalKeyboardKey.enter), 0x1C);
      expect(
        scanCodeFor(PhysicalKeyboardKey.numpadEnter),
        0x1C | scancodeExtendedBit,
      );
      expect(
        scanCodeFor(PhysicalKeyboardKey.enter),
        isNot(scanCodeFor(PhysicalKeyboardKey.numpadEnter)),
      );
    });

    test('isExtendedKey 与扫描码的 E0 位一致', () {
      expect(isExtendedKey(PhysicalKeyboardKey.arrowLeft), isTrue);
      expect(isExtendedKey(PhysicalKeyboardKey.delete), isTrue);
      expect(isExtendedKey(PhysicalKeyboardKey.keyA), isFalse);
      expect(isExtendedKey(PhysicalKeyboardKey.controlLeft), isFalse);
      // 未收录的键也不算扩展键。
      expect(isExtendedKey(PhysicalKeyboardKey.printScreen), isFalse);
    });
  });

  group('未收录键必须返回 null', () {
    test('媒体键/浏览器键不猜', () {
      // Set-1 没有稳定编码，猜错会往远端注入无关的键。
      expect(scanCodeFor(PhysicalKeyboardKey.audioVolumeUp), isNull);
      expect(scanCodeFor(PhysicalKeyboardKey.browserBack), isNull);
      expect(scanCodeFor(PhysicalKeyboardKey.mediaPlayPause), isNull);
    });

    test('PrintScreen 不支持（三字节序列无法用单字节模型表达）', () {
      expect(scanCodeFor(PhysicalKeyboardKey.printScreen), isNull);
    });
  });

  group('映射表唯一性', () {
    test('同一个扫描码不能映射到两个物理键', () {
      // 重复会让运行期行为不确定（取决于 map 迭代顺序），且一定是笔误。
      final Map<int, PhysicalKeyboardKey> seen = <int, PhysicalKeyboardKey>{};
      for (final MapEntry<PhysicalKeyboardKey, int> entry
          in scanCodeEntriesForTest().entries) {
        final PhysicalKeyboardKey? previous = seen[entry.value];
        expect(
          previous,
          isNull,
          reason:
              '扫描码 0x${entry.value.toRadixString(16)} 同时映射到 '
              '${previous?.debugName} 与 ${entry.key.debugName}',
        );
        seen[entry.value] = entry.key;
      }
    });

    test('覆盖键位数量合理（防止误删整段）', () {
      // 表驱动改造后若有人误删一大段，数量骤降能立刻暴露。
      expect(scanCodeEntriesForTest().length, greaterThanOrEqualTo(90));
    });
  });
}
