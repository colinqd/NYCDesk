import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';

import 'support/controlled_fakes.dart';

void main() {
  group('宿主输出行解析', () {
    test('port= 行给端口，其余行返回 null', () {
      expect(parseControlledHostLine('port=51234')?.port, 51234);
      expect(parseControlledHostLine('host_state capture_level=wgc'), isNull);
      expect(parseControlledHostLine(''), isNull);
    });

    test('session_tls 行给出本端 SPKI pin', () {
      final ControlledHostSignal? signal =
          parseControlledHostLine('session_tls=on spki_pin=${'ab' * 32}');
      expect(signal?.spkiPin, 'ab' * 32);
    });

    test('srp_ok 行表示配对通过（注入路径已开）', () {
      expect(parseControlledHostLine('srp_ok method=SRP-6a group=3072 role=host peer=null')?.srpOk,
          isTrue);
    });

    test('input_stats 行带累计注入条数', () {
      expect(
        parseControlledHostLine(
                'input_stats applied=7 dropped_stale=1 merged_moves=2 rejected=0 release_all=0')
            ?.appliedInputs,
        7,
      );
    });

    test('session.done 的 JSON 事件被识别，其它事件不误判', () {
      expect(
        parseControlledHostLine('{"event":"session.done","role":"host","timestamp":"x"}')
            ?.sessionDone,
        isTrue,
      );
      expect(
        parseControlledHostLine('{"event":"session.start","role":"host"}'),
        isNull,
      );
      expect(parseControlledHostLine('{ 不是 json'), isNull);
    });
  });

  group('宿主可执行文件解析', () {
    test('环境变量优先，其次同目录，再是上一级（portable 布局）', () {
      final List<String> candidates = controlledHostCandidates(
        appDirectory: r'C:\pkg\desktop',
        environment: const <String, String>{'NYCDESK_HOST_EXE': r'C:\dev\host.exe'},
      );
      expect(candidates.first, r'C:\dev\host.exe');
      expect(candidates[1], r'C:\pkg\desktop\nycdesk_host.exe');
      expect(candidates[2], r'C:\pkg\nycdesk_host.exe');
    });

    test('只返回真实存在的那个；都不存在时返回 null', () {
      expect(
        resolveControlledHostExecutable(
          appDirectory: r'C:\pkg\desktop',
          exists: (String path) => path == r'C:\pkg\nycdesk_host.exe',
        ),
        r'C:\pkg\nycdesk_host.exe',
      );
      expect(
        resolveControlledHostExecutable(
          appDirectory: r'C:\pkg\desktop',
          exists: (_) => false,
        ),
        isNull,
      );
    });
  });

  group('被控授权状态机', () {
    test('默认是未被控：不起进程、没有端口', () {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.isListening, isFalse);
      expect(controller.pairCode, isNull);
      expect(launcher.started, isEmpty);
      controller.dispose();
    });

    test('显式 allow 后进入 waiting，并暴露配对码/端口/pin', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller = ControlledSessionController(
        launcher: launcher,
        generatePairCode: () => '135790',
      );
      await controller.allow();
      expect(controller.phase, ControlledPhase.starting);
      expect(launcher.codes.single, '135790');

      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      expect(controller.phase, ControlledPhase.waiting);
      expect(controller.port, 52001);
      await process.emit('session_tls=on spki_pin=${'cd' * 32}');
      expect(controller.sessionPin, 'cd' * 32);
      expect(controller.isListening, isTrue);
      expect(controller.isBeingControlled, isFalse);
      controller.dispose();
    });

    test('配对通过后进入 controlling，注入计数跟着 input_stats 走', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher, now: () => DateTime(2026, 11, 26, 12));
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      expect(controller.phase, ControlledPhase.controlling);
      expect(controller.isBeingControlled, isTrue);
      expect(controller.controllingSince, DateTime(2026, 11, 26, 12));

      await process.emit('input_stats applied=12 dropped_stale=0 merged_moves=0 rejected=0 '
          'release_all=0');
      expect(controller.appliedInputs, 12);
      controller.dispose();
    });

    test('deny 会真的杀进程，并等到它退出才回到 idle', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');

      final Future<void> denied = controller.deny();
      expect(controller.phase, ControlledPhase.stopping);
      expect(process.killed, isTrue, reason: '断开必须真的终止宿主，不是只改 UI 状态');
      await denied;
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.isListening, isFalse);
      expect(controller.pairCode, isNull);
      controller.dispose();
    });

    test('会话自然结束（宿主退出）回到 idle，授权不残留', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      await process.emit('port=52001');
      await process.emit('srp_ok method=SRP-6a group=3072 role=host peer=null');
      await process.emit('{"event":"session.done","role":"host"}');
      process.finish(0);
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.idle);
      expect(controller.port, isNull);
      controller.dispose();
    });

    test('宿主异常退出且拿不到启动原因时报 failed，并保留 stderr 文案', () async {
      final FakeLauncher launcher = FakeLauncher();
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      await controller.allow();
      final FakeHostProcess process = launcher.started.single;
      process.err.add('host: 媒体引擎初始化失败（Internal）');
      await Future<void>.delayed(Duration.zero);
      process.finish(1);
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains('媒体引擎初始化失败'));
      controller.dispose();
    });

    test('找不到宿主程序时不假装启动成功，错误里点名找过的路径', () async {
      final FakeLauncher launcher = FakeLauncher(
        error: const ControlledHostExecutableMissing(<String>[r'C:\a\nycdesk_host.exe']),
      );
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      await controller.allow();
      expect(controller.phase, ControlledPhase.failed);
      expect(controller.failureMessage, contains(r'C:\a\nycdesk_host.exe'));
      expect(controller.isListening, isFalse);
      controller.dispose();
    });

    test('启动途中断开：迟到的进程被立刻收掉，状态停在 idle', () async {
      final Completer<ControlledHostProcess> pending = Completer<ControlledHostProcess>();
      final _SlowLauncher launcher = _SlowLauncher(pending);
      final ControlledSessionController controller =
          ControlledSessionController(launcher: launcher);
      final Future<void> allowing = controller.allow();
      await Future<void>.delayed(Duration.zero);
      expect(controller.phase, ControlledPhase.starting);
      await controller.deny();
      expect(controller.phase, ControlledPhase.idle);

      final FakeHostProcess late = FakeHostProcess();
      pending.complete(late);
      await allowing;
      expect(late.killed, isTrue, reason: '授权已经撤回，这一轮进程不该继续存在');
      expect(controller.phase, ControlledPhase.idle);
      controller.dispose();
    });
  });
}

class _SlowLauncher implements ControlledHostLauncher {
  _SlowLauncher(this.pending);

  final Completer<ControlledHostProcess> pending;

  @override
  Future<ControlledHostProcess> start({required String pairCode}) => pending.future;
}
