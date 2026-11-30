import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

void main() {
  test('解析 PID|命令行；没有宿主时是空表', () async {
    final List<RunningHostProcess> found = await findRunningHostProcesses(
      run: (String exe, List<String> args) async => ProcessResult(
        0,
        0,
        r'4102|C:\app\nycdesk_host.exe --serve --listen 0.0.0.0:7812' '\r\n',
        '',
      ),
    );
    expect(found.single.pid, 4102);
    expect(found.single.usesDefaultIdentity, isTrue);

    final List<RunningHostProcess> none = await findRunningHostProcesses(
      run: (String exe, List<String> args) async => ProcessResult(0, 0, '', ''),
    );
    expect(none, isEmpty);
  });

  test('别人的宿主不算冲突：--echo-only 与自带 --identity-dir 都跟本机身份无关', () {
    expect(hostCommandUsesDefaultIdentity('nycdesk_host.exe --serve --listen 0.0.0.0:7812'), isTrue);
    expect(hostCommandUsesDefaultIdentity('nycdesk_host.exe --echo-only --video'), isFalse);
    expect(
      hostCommandUsesDefaultIdentity(r'nycdesk_host.exe --identity-dir C:\tmp\id-a --serve'),
      isFalse,
    );
  });

  test('真有同身份宿主时，allow() 直接失败并说清原因，不起自己的进程', () async {
    final _FakeLauncher launcher = _FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      launcher: launcher,
      fixedPairCode: () => '246810',
      findForeignHosts: () async => const <RunningHostProcess>[RunningHostProcess(pid: 4242)],
    );
    addTearDown(controller.dispose);

    await controller.allow();

    expect(controller.phase, ControlledPhase.failed);
    expect(controller.failureMessage, contains('已有另一个被控端'));
    expect(controller.failureMessage, contains('4242'));
    expect(launcher.started, isEmpty);
  });

  test('只有 echo-only 的宿主在跑 → 照常放行', () async {
    final _FakeLauncher launcher = _FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      launcher: launcher,
      fixedPairCode: () => '246810',
      findForeignHosts: () async => const <RunningHostProcess>[
        RunningHostProcess(pid: 777, usesDefaultIdentity: false),
      ],
    );
    addTearDown(controller.dispose);

    await controller.allow();
    expect(launcher.started.single.pairCode, '246810');
  });
}

class _FakeLauncher implements ControlledHostLauncher {
  final List<_FakeHostProcess> started = <_FakeHostProcess>[];

  @override
  Future<ControlledHostProcess> start({required String pairCode}) async {
    final _FakeHostProcess fake = _FakeHostProcess(pairCode);
    started.add(fake);
    return fake;
  }
}

class _FakeHostProcess implements ControlledHostProcess {
  _FakeHostProcess(this.pairCode);

  final String pairCode;
  final StreamController<String> _out = StreamController<String>.broadcast();
  final StreamController<String> _err = StreamController<String>.broadcast();
  final Completer<int> _exit = Completer<int>();

  @override
  Stream<String> get stdoutLines => _out.stream;

  @override
  Stream<String> get stderrLines => _err.stream;

  @override
  Future<int> get exitCode => _exit.future;

  @override
  String? get logPath => null;

  @override
  void kill() {
    if (!_exit.isCompleted) {
      _exit.complete(0);
    }
  }
}
