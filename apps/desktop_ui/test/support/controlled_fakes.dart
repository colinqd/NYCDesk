// 被控端测试夹具：假宿主进程 + 假启动器。
//
// 夹具只造宿主**真实会打的行**（见 native/common/src/session/host_runner.cpp 的
// port= / session_tls= / srp_ok / input_stats / session.done），不自己发明格式 ——
// 夹具与实现错在同一个假设上时，单测会永远绿（NYCD-18 的教训）。

import 'dart:async';

import 'package:nycdesk_desktop_ui/src/connect/link_mode.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_servers.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_host.dart';
import 'package:nycdesk_desktop_ui/src/controlled/controlled_session_controller.dart';
import 'package:nycdesk_desktop_ui/src/controlled/duplicate_host_probe.dart';
import 'package:nycdesk_desktop_ui/src/settings/desktop_settings.dart';
import 'package:nycdesk_desktop_ui/src/settings/log_buffer.dart';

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

  /// 宿主 stderr 的一行（端口绑不上时宿主就是这样报的，见 host_runner.cpp）。
  Future<void> emitError(String line) async {
    err.add(line);
  }
}

class FakeLauncher implements ControlledHostLauncher {
  FakeLauncher({this.error, this.settings, this.signalingServer});

  /// 真实启动器在 `start()` 里读设置拼参数；替身照做一次，测试才能断言
  /// "改完端口后新起的那个宿主到底带的是哪个 --listen"。
  ControlledSettings Function()? settings;

  /// 与真实启动器同一份取法：直连模式下**不**取它（见 [controlledHostArguments]）。
  SignalingServerEntry? Function()? signalingServer;
  final List<List<String>> argSets = <List<String>>[];

  /// 每次启动收到的连接方式：模式接线错了（点直连却挂了信令）只有它能测出来。
  final List<LinkMode> modes = <LinkMode>[];

  /// 替身说不清"我会传哪串参数"，因此接管判定一律不成立（需要接管的用例自己造 survey）。
  @override
  HostLaunchDescriptor? describe({required String pairCode, required LinkMode mode}) => null;

  final Object? error;
  final List<String> codes = <String>[];
  final List<FakeHostProcess> started = <FakeHostProcess>[];

  @override
  Future<ControlledHostProcess> start({required String pairCode, required LinkMode mode}) async {
    codes.add(pairCode);
    modes.add(mode);
    final ControlledSettings Function()? readSettings = settings;
    if (readSettings != null) {
      argSets.add(controlledHostArguments(
        pairCode: pairCode,
        settings: readSettings(),
        signalingServer: mode == LinkMode.direct ? null : signalingServer?.call(),
      ));
    }
    if (error != null) {
      throw error!;
    }
    final FakeHostProcess process = FakeHostProcess();
    started.add(process);
    return process;
  }
}


/// 一台「测试口径」的控制器：不挂信令服务器、三个周期节拍器全关（widget 测试里排上真定时器，
/// 断言就会在跟 1 秒的节拍赛跑；关掉之后由用例自己 drain）。
///
/// 为什么要有这一份：`auto_listen_test` 与 `controlled_session_controller_test` 各写过
/// 一模一样的七参数构造（dup 门禁记成 79 token）—— 改一个参数要改两处，漏一处的症状是
/// 「这条过、那条红」。
ControlledSessionController makeControlledController({
  ControlledHostLauncher? launcher,
  HostInstanceService? hostInstances,
  String pairCode = '246810',
  SignalingServerEntry? Function()? signalingServer,
  LogBuffer? uiLog,
}) =>
    ControlledSessionController(
      hostInstances: hostInstances ?? FakeHostInstanceService(),
      launcher: launcher ?? FakeLauncher(),
      fixedPairCode: () => pairCode,
      signalingServer: signalingServer,
      adoptedProbeInterval: null,
      externalWatchInterval: null,
      signalingTickerInterval: null,
      uiLog: uiLog,
    );

/// 一台"起假宿主、并把宿主输出 tee 进 [panel]"的控制器。
///
/// 日志相关的两组用例（宿主输出有没有进来 / 配对码有没有被遮）都从这一份构造开始：
/// 参数一模一样，抄两遍就会在 dup 门禁里长出一个块（实测 83 token）。
ControlledSessionController controllerWithUiLog(FakeLauncher launcher, LogBuffer panel) =>
    ControlledSessionController(
      hostInstances: FakeHostInstanceService(),
      launcher: launcher,
      fixedPairCode: () => '246810',
      adoptedProbeInterval: null,
      externalWatchInterval: null,
      signalingTickerInterval: null,
      uiLog: panel,
    );

/// 假盘点：默认"本机什么都没有"，需要冲突的用例自己塞 [surveyResult]。
///
/// 真实现要 shell 出去查一次进程；控制器每条 allow() 都调它，测试里换成替身，
/// 否则一套 widget 测试会从秒级变成分钟级（而且会看到开发机上真实的宿主）。
class FakeHostInstanceService implements HostInstanceService {
  FakeHostInstanceService({
    this.surveyResult = const HostInstanceSurvey(),
    this.stopResult = true,
    this.alive = true,
    this.portListening = true,
  });

  HostInstanceSurvey surveyResult;

  /// 需要"第一次允许时没有宿主、宿主 exit 3 之后再盘点"这类序列时，用队列按序返回。
  final List<HostInstanceSurvey> queue = <HostInstanceSurvey>[];
  bool stopResult;
  bool alive;
  final List<int> surveyed = <int>[];
  final List<(int, int?)> stopped = <(int, int?)>[];
  HostLaunchDescriptor? expected;

  @override
  Future<HostInstanceSurvey> survey({HostLaunchDescriptor? expected}) async {
    this.expected = expected;
    surveyed.add(1);
    if (queue.isNotEmpty) {
      return queue.removeAt(0);
    }
    return surveyResult;
  }

  @override
  Future<bool> stop(int pid, int? startFileTime) async {
    stopped.add((pid, startFileTime));
    return stopResult;
  }

  @override
  Future<bool> isAlive(int pid) async => alive;

  /// 端口探活的结果。默认 true：夹具造出来的宿主都是"真在服务"的；
  /// 要演"进程还在、端口没人听"，把这个翻成 false。
  bool portListening;
  final List<int> probedPorts = <int>[];

  @override
  Future<bool> probePort(int port) async {
    probedPorts.add(port);
    return portListening && port > 0;
  }
}

/// 一条"本机已经有一个被控端在跑"的盘点结论（pid / 端口 / 启动时刻都可改）。
///
/// 三份测试要造同一个东西：探针分类、控制器盘点、被控页的卡片。夹具只写一份 ——
/// 记录字段一改就要改三处的时候，三处里迟早有一处留着旧字段而测试照样绿。
HostInstanceConflict runningHostConflict({
  HostConflictKind kind = HostConflictKind.adoptable,
  int pid = 4242,
  int port = 7812,
  DateTime? startedAt,
  bool? listening = true,
}) =>
    HostInstanceConflict(
      kind: kind,
      pid: pid,
      record: HostInstanceRecord(
        pid: pid,
        startFileTime: 99,
        profile: 'prod',
        scopeKey: 'abc',
        exePath: r'C:\pkg\nycdesk_host.exe',
        exeSize: 1,
        exeMtimeMs: 1,
        port: port,
        argsSha256: 'a' * 64,
      ),
      startedAt: startedAt ?? DateTime(2026, 12, 2, 9, 2, 11),
      listening: listening,
    );
