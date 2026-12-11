import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/shell/restore_repaint.dart';

void main() {
  group('RestoreRepaintGate', () {
    test('没有最小化过：恢复/焦点都不补', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      expect(gate.consumeRepaintNeeded(), isFalse);
    });

    test('最小化→恢复：补一刀，且只补一刀', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      gate.onMinimize();
      expect(gate.pending, isTrue);
      expect(gate.consumeRepaintNeeded(), isTrue);
      // restore 与 focus 接踵而至：第二个人不再补（一次恢复一刀）。
      expect(gate.consumeRepaintNeeded(), isFalse);
    });

    test('最小化后没有恢复事件，焦点来了也要补', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      gate.onMinimize();
      expect(gate.consumeRepaintNeeded(), isTrue);
    });

    test('最小化→最小化→恢复：仍然只补一刀', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      gate.onMinimize();
      gate.onMinimize();
      expect(gate.consumeRepaintNeeded(), isTrue);
      expect(gate.consumeRepaintNeeded(), isFalse);
    });
  });

  group('RestoreRepaintListener', () {
    test('恢复事件触发一次补偿，调度的就是要补的那刀', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      final List<String> ran = <String>[];
      final RestoreRepaintListener listener = RestoreRepaintListener(
        gate: gate,
        nudge: () async => ran.add('nudge'),
        schedule: (Future<void> Function() task) => task(),
      );
      listener.onWindowMinimize();
      listener.onWindowRestore();
      expect(ran, <String>['nudge']);
      // 后续焦点不再触发第二刀。
      listener.onWindowFocus();
      expect(ran, <String>['nudge']);
    });

    test('焦点触发（恢复事件缺失的兜底）', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      final List<String> ran = <String>[];
      final RestoreRepaintListener listener = RestoreRepaintListener(
        gate: gate,
        nudge: () async => ran.add('nudge'),
        schedule: (Future<void> Function() task) => task(),
      );
      listener.onWindowMinimize();
      listener.onWindowFocus();
      expect(ran, <String>['nudge']);
    });

    test('普通获得焦点（没有最小化过）不补偿', () {
      final RestoreRepaintGate gate = RestoreRepaintGate();
      final List<String> ran = <String>[];
      final RestoreRepaintListener listener = RestoreRepaintListener(
        gate: gate,
        nudge: () async => ran.add('nudge'),
        schedule: (Future<void> Function() task) => task(),
      );
      listener.onWindowFocus();
      expect(ran, isEmpty);
    });
  });
}
