import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';

void main() {
  test('tasklist 输出里有宿主进程 → 解析出 PID；"没有匹配" → 空表', () async {
    final List<RunningHostProcess> found = await findRunningHostProcesses(
      run: (String exe, List<String> args) async => ProcessResult(
        0,
        0,
        '"nycdesk_host.exe","4102","Console","1","12,345 K"\r\n',
        '',
      ),
    );
    expect(found.single.pid, 4102);

    final List<RunningHostProcess> none = await findRunningHostProcesses(
      run: (String exe, List<String> args) async =>
          ProcessResult(0, 0, '信息: 没有运行的任务匹配指定标准。\r\n', ''),
    );
    expect(none, isEmpty);
  });

  test('本机已有另一个宿主时，allow() 直接失败并说清原因，不起自己的进程', () async {
    final _FakeLauncher launcher = _FakeLauncher();
    final ControlledSessionController controller = ControlledSessionController(
      launcher: launcher,
      findForeignHosts: () async => const <RunningHostProcess>[RunningHostProcess(pid: 4242)],
    );
    addTearDown(controller.dispose);

    await controller.allow();

    expect(controller.phase, ControlledPhase.failed);
    expect(controller.failureMessage, contains('已有另一个被控端'));
    expect(controller.failureMessage, contains('4242'));
    expect(launcher.started, 0);
  });
}

class _FakeLauncher implements ControlledHostLauncher {
  int started = 0;

  @override
  Future<ControlledHostProcess> start({required String pairCode}) async {
    started++;
    throw StateError('不该被调用');
  }
}
