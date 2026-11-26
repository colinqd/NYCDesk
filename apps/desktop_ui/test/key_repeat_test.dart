import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/session/key_repeat.dart';

/// [KeyRepeat] 靠 `Timer` 驱动，在 widget 测试里由假时钟控制：`tester.pump(时长)`
/// 就是「时间过去了这么久」，不用真等待，也不会因为机器慢而抖动。
void main() {
  testWidgets('首次延迟之后才开始补发，之后按固定间隔补发', (WidgetTester tester) async {
    final List<int> repeats = <int>[];
    final KeyRepeat repeat = KeyRepeat(onRepeat: repeats.add);

    repeat.start(0x1e);
    await tester.pump(kKeyRepeatInitialDelay - const Duration(milliseconds: 1));
    expect(repeats, isEmpty, reason: '首次延迟还没到，不该补发');

    await tester.pump(const Duration(milliseconds: 1));
    expect(repeats, <int>[0x1e], reason: '首次延迟到点补发第一条');

    await tester.pump(kKeyRepeatInterval);
    expect(repeats, <int>[0x1e, 0x1e], reason: '之后按固定间隔补发');

    repeat.stop(0x1e);
    await tester.pump(kKeyRepeatInterval * 5);
    expect(repeats.length, 2, reason: '抬起之后不再补发');
  });

  testWidgets('同一个键重复 start 是重新开始，不会叠出两个定时器', (
    WidgetTester tester,
  ) async {
    final List<int> repeats = <int>[];
    final KeyRepeat repeat = KeyRepeat(onRepeat: repeats.add);

    repeat.start(0x1e);
    repeat.start(0x1e);
    await tester.pump(kKeyRepeatInitialDelay);
    expect(repeats.length, 1);

    repeat.stop(0x1e);
  });

  testWidgets('首次延迟期间抬起就不再补发', (WidgetTester tester) async {
    final List<int> repeats = <int>[];
    final KeyRepeat repeat = KeyRepeat(onRepeat: repeats.add);

    repeat.start(0x1e);
    await tester.pump(const Duration(milliseconds: 100));
    repeat.stop(0x1e);
    await tester.pump(kKeyRepeatInitialDelay + kKeyRepeatInterval * 2);
    expect(repeats, isEmpty);
  });

  testWidgets('clear 一次停掉所有键', (WidgetTester tester) async {
    final List<int> repeats = <int>[];
    final KeyRepeat repeat = KeyRepeat(onRepeat: repeats.add);

    repeat.start(0x1e);
    repeat.start(0x11);
    repeat.clear();
    expect(repeat.isEmpty, isTrue);

    await tester.pump(kKeyRepeatInitialDelay + kKeyRepeatInterval * 3);
    expect(repeats, isEmpty);
  });
}
