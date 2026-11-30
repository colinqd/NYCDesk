// 被控端测试夹具：假宿主进程 + 假启动器。
//
// 夹具只造宿主**真实会打的行**（见 native/common/src/session/host_runner.cpp 的
// port= / session_tls= / srp_ok / input_stats / session.done），不自己发明格式 ——
// 夹具与实现错在同一个假设上时，单测会永远绿（NYCD-18 的教训）。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';

/// 假的宿主进程：测试自己往里灌宿主会打的那些行，不需要真的起进程。
class FakeHostProcess implements ControlledHostProcess {
  final StreamController<String> out = StreamController<String>.broadcast();
  final StreamController<String> err = StreamController<String>.broadcast();
  final Completer<int> _exit = Completer<int>();
  bool killed = false;

  @override
  Stream<String> get stdoutLines => out.stream;

  @override
  Stream<String> get stderrLines => err.stream;

  /// 假进程没有落盘：界面上「打开日志」在这种替身下应当被禁用。
  @override
  String? get logPath => null;

  @override
  Future<int> get exitCode => _exit.future;

  @override
  void kill() {
    killed = true;
    if (!_exit.isCompleted) {
      _exit.complete(1);
    }
  }

  /// 宿主自己正常收尾（跑完一条会话）。
  void finish(int code) {
    if (!_exit.isCompleted) {
      _exit.complete(code);
    }
  }

  /// 不排任何计时器：widget 测试里 `Future.delayed` 要 pump 才会前进，用它必挂。
  Future<void> emit(String line) async {
    out.add(line);
  }
}

class FakeLauncher implements ControlledHostLauncher {
  FakeLauncher({this.error});

  final Object? error;
  final List<String> codes = <String>[];
  final List<FakeHostProcess> started = <FakeHostProcess>[];

  @override
  Future<ControlledHostProcess> start({required String pairCode}) async {
    codes.add(pairCode);
    if (error != null) {
      throw error!;
    }
    final FakeHostProcess process = FakeHostProcess();
    started.add(process);
    return process;
  }
}

