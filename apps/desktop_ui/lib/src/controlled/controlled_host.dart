// 被控端宿主进程：GUI 只负责「起 / 停 / 读信号」，注入能力留在宿主进程里。
//
// 为什么不在 FFI 里被控：`nycdesk_ffi.cpp` 的 `echo_only = true` 是刻意的 —— 桌面壳
// 作为**主控端**运行，绝不能往本机注入。被控走的是另一条显式路径：与 CLI
// `nycdesk_host.exe` 同一份 host_runner 的独立进程，输入后端只活在那个进程内，
// 进程结束＝注入能力随之消失。所以「断开」不是把 UI 改个状态，而是真的把它杀掉。

import 'dart:async';
import 'dart:convert';
import 'dart:io';

import '../platform/executable_paths.dart';
import '../settings/desktop_settings.dart';

/// 宿主 stdout 的一行里本层关心的信号；null 表示这一行与状态机无关。
class ControlledHostSignal {
  const ControlledHostSignal({
    this.port,
    this.spkiPin,
    this.srpOk = false,
    this.appliedInputs,
    this.sessionDone = false,
    this.framesPerSecond,
    this.kilobitsPerSecond,
    this.peerName,
  });

  final int? port;
  final String? spkiPin;
  final bool srpOk;
  final int? appliedInputs;
  final bool sessionDone;

  /// `video_live` 心跳：这一秒的编码帧率 / 码率（被控端 GUI 显示，不参与任何判定）。
  final double? framesPerSecond;
  final double? kilobitsPerSecond;

  /// `srp_ok ... peer=`：对端自报的设备名（谁连着我）。空串/`null` 不报。
  final String? peerName;
}

/// 解析被控宿主的 stdout 行。
///
/// 宿主的人类可读行（`port=` / `session_tls=` / `srp_ok` / `input_stats`）与结构化行
/// （`log::Event` 的单行 JSON）是两种格式，这里都读：前者是协议化的启动横幅，
/// 后者是 `session.done` 的机器接口。解析失败返回 null，绝不猜。
ControlledHostSignal? parseControlledHostLine(String line) {
  final String text = line.trim();
  if (text.isEmpty) {
    return null;
  }
  if (text.startsWith('port=')) {
    return ControlledHostSignal(port: int.tryParse(text.substring(5).trim()));
  }
  if (text.startsWith('session_tls=on ')) {
    final String? pin = hostLineValue(text, 'spki_pin');
    return pin == null ? null : ControlledHostSignal(spkiPin: pin);
  }
  if (text.startsWith('srp_ok ')) {
    final String? peer = hostLineValue(text, 'peer');
    // `peer=null` 是宿主的缺省占位（对端没报设备名），当成"没报"而不是一个叫 null 的设备。
    return ControlledHostSignal(
      srpOk: true,
      peerName: (peer == null || peer == 'null' || peer.isEmpty) ? null : peer,
    );
  }
  if (text.startsWith('input_stats ')) {
    final String? applied = hostLineValue(text, 'applied');
    return applied == null
        ? null
        : ControlledHostSignal(appliedInputs: int.tryParse(applied));
  }
  if (text.startsWith('video_live ')) {
    // 每秒一行的心跳：「帧率 / 码率」只有宿主自己知道（编码器产出），
    // 界面拿不到就不该编一个出来。解析失败返回 null，不猜。
    final double? fps = double.tryParse(hostLineValue(text, 'fps') ?? '');
    final double? kbps = double.tryParse(hostLineValue(text, 'kbps') ?? '');
    if (fps == null && kbps == null) {
      return null;
    }
    return ControlledHostSignal(framesPerSecond: fps, kilobitsPerSecond: kbps);
  }
  if (text.startsWith('{')) {
    try {
      final Object? decoded = jsonDecode(text);
      if (decoded is Map<String, Object?> && decoded['event'] == 'session.done') {
        return const ControlledHostSignal(sessionDone: true);
      }
    } on FormatException {
      return null;
    }
  }
  return null;
}

/// 取 `key=value` 里的值（value 到下一个空格或行尾为止）。
///
/// 宿主的两类输出（启动横幅 `port=` / `spki_pin=`、身份诊断 `fingerprint=` / `device_id=`）
/// 都是这个形状；身份探针复用它，免得同一段解析写两遍、改一处漏一处。
String? hostLineValue(String line, String key) {
  final int at = line.indexOf('$key=');
  if (at < 0) {
    return null;
  }
  final int start = at + key.length + 1;
  final int end = line.indexOf(' ', start);
  final String value = end < 0 ? line.substring(start) : line.substring(start, end);
  return value.isEmpty ? null : value;
}

/// 被控宿主进程的最小面：起、读输出、退出码、杀。
abstract class ControlledHostProcess {
  Stream<String> get stdoutLines;
  Stream<String> get stderrLines;
  Future<int> get exitCode;

  /// 立刻终止（Windows 上是 TerminateProcess，不等对端断开）。
  void kill();
}

abstract class ControlledHostLauncher {
  /// 启动一个**只在本次授权内有效**的宿主；pairCode 是本地用户看到、口头转给主控端的 6 位码。
  Future<ControlledHostProcess> start({required String pairCode});
}

/// 找不到宿主可执行文件：把找过的路径原样交给调用方，不做「假装能起」。
class ControlledHostExecutableMissing implements Exception {
  const ControlledHostExecutableMissing(this.candidates);

  final List<String> candidates;

  @override
  String toString() => '找不到被控宿主程序（找过：${candidates.join('、')}）';
}

/// 宿主可执行文件的候选路径，按优先级排列。
///
/// 三层来源：显式环境变量（开发/验收用）→ 与本 App 同目录（安装包平铺）→
/// 上一级目录（portable 包里 GUI 在 `desktop/`、CLI 在包根）。
List<String> controlledHostCandidates({
  required String appDirectory,
  Map<String, String>? environment,
}) =>
    executableCandidates(
      appDirectory: appDirectory,
      environment: environment,
      envVariable: 'NYCDESK_HOST_EXE',
      executable: 'nycdesk_host.exe',
    );

String? resolveControlledHostExecutable({
  required String appDirectory,
  Map<String, String>? environment,
  bool Function(String path)? exists,
}) =>
    resolveFirstExisting(
      controlledHostCandidates(appDirectory: appDirectory, environment: environment),
      exists: exists,
    );

/// 被控宿主的启动参数。
///
/// 单独抽成纯函数：这些参数是设置页与被控能力之间**唯一的**接线，
/// 一旦某个开关没有落到参数上，它就是一个"改了但没作用"的假开关。
/// 单测逐项断言"设置 → 参数"，比在真机上点一遍可靠得多。
List<String> controlledHostArguments({
  required String pairCode,
  required ControlledSettings settings,
}) {
  final List<String> arguments = <String>[
    // 只在被控期间监听，而且只在这一段时间里绑定全部网卡：局域网里的主控端才连得进来。
    '--listen', '0.0.0.0:${settings.listenPort}',
    '--print-port',
    // 视频是被控的默认体验；捕获失败只降级，不影响注入（host_state 会报 degraded）。
    '--video',
    '--fps', '${settings.fps}',
    // 配对码由本机用户看到、转给对方：没有码就握不上手，注入路径不会启动。
    '--require-code', pairCode,
  ];
  final String? capture = settings.capture.hostFlag;
  if (capture != null) {
    // 不传 = 宿主按平台档位表自己选（Windows: WGC→DXGI→GDI）。
    arguments.addAll(<String>['--capture', capture]);
  }
  if (!settings.allowRemoteInput) {
    arguments.add('--no-input');
  }
  if (settings.tls == SessionTlsMode.plaintext) {
    // 不传 = TLS（宿主默认）。明文必须显式要求，绝不因为"忘了传"而降级。
    arguments.add('--insecure-plaintext');
  }
  return arguments;
}

/// 真实启动器：起 `nycdesk_host.exe`，读它的 stdout/stderr。
class ProcessControlledHostLauncher implements ControlledHostLauncher {
  ProcessControlledHostLauncher({
    this.appDirectory,
    Map<String, String>? environment,
    ControlledSettings Function()? settings,
  })  : environment = environment ?? Platform.environment,
        _settings = settings ?? (() => const ControlledSettings());

  /// null = 用 `Platform.resolvedExecutable` 所在目录。
  final String? appDirectory;
  final Map<String, String> environment;

  /// 每次启动时读一次设置：用户改完参数后**下一次**允许被控就生效，不需要重启 App。
  final ControlledSettings Function() _settings;

  @override
  Future<ControlledHostProcess> start({required String pairCode}) async {
    final String appDir = appDirectory ??
        File(Platform.resolvedExecutable).parent.path;
    final String? exe = resolveControlledHostExecutable(
      appDirectory: appDir,
      environment: environment,
    );
    if (exe == null) {
      throw ControlledHostExecutableMissing(controlledHostCandidates(
        appDirectory: appDir,
        environment: environment,
      ));
    }
    final Process process = await Process.start(
      exe,
      controlledHostArguments(pairCode: pairCode, settings: _settings()),
      environment: environment,
    );
    return _DartHostProcess(process);
  }
}

class _DartHostProcess implements ControlledHostProcess {
  _DartHostProcess(this._process);

  final Process _process;
  late final Stream<String> _stdout =
      _process.stdout.transform(utf8.decoder).transform(const LineSplitter());
  late final Stream<String> _stderr =
      _process.stderr.transform(utf8.decoder).transform(const LineSplitter());

  @override
  Stream<String> get stdoutLines => _stdout;

  @override
  Stream<String> get stderrLines => _stderr;

  @override
  Future<int> get exitCode => _process.exitCode;

  @override
  void kill() {
    // SIGTERM 在 Windows 上等同于 TerminateProcess：阻断中的 Accept 不会挡路。
    _process.kill();
  }
}
