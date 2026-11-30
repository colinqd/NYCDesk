// 被控授权状态机（UI 侧唯一的真相）。
//
// 安全口径：
//   * 默认 idle —— 不起进程、不监听任何端口，App 启动不被控；
//   * 只有 [allow] 会开被控，而它只由本机用户的显式动作调用（页面按钮 / 托盘菜单）；
//   * 授权**不落盘**：进程内状态，App 重启回到 idle；
//   * 一条授权只服务一条会话（host_runner 跑完一条就退出），会话结束即回到 idle ——
//     「对方掉线了但东西还开着」这种状态在这里不存在。

import 'dart:async';

import 'package:flutter/foundation.dart';

import '../settings/signaling_file.dart';
import 'controlled_host.dart';
import 'duplicate_host_probe.dart';

enum ControlledPhase {
  /// 未被控、不可连接（App 启动后的默认态）。
  idle,

  /// 已点「允许被控」，宿主还在启动。
  starting,

  /// 宿主已监听，还没有主控端接进来。
  waiting,

  /// 主控端已通过配对，键鼠正被注入本机。
  controlling,

  /// 正在终止宿主（断开尚未完成，UI 不许提前显示成「未授权」）。
  stopping,

  /// 启动/运行失败；原因在 [ControlledSessionController.failureMessage]。
  failed,
}

/// 被控阶段的中文文案。托盘菜单与诊断叠加层共用一份：两处各写一套，
/// 迟早出现「托盘说正在被控、叠加层说等待配对」这种自相矛盾的界面。
String controlledPhaseLabel(ControlledPhase phase) {
  switch (phase) {
    case ControlledPhase.idle:
      return '未启动';
    case ControlledPhase.starting:
      return '注册中';
    case ControlledPhase.waiting:
      return '在线';
    case ControlledPhase.controlling:
      return '有会话';
    case ControlledPhase.stopping:
      return '正在断开';
    case ControlledPhase.failed:
      return '被控未启动';
  }
}

/// 宿主异常退出后的自愈策略：同一条授权内**重启宿主**，配对码不变（远端可以照旧重连）。
///
/// 为什么默认关、由进程入口显式打开：重启会让"这次失败"从界面上消失（状态回到
/// 「正在启动」），那是个产品选择，不该由构造默认值偷偷决定。测试与临时验证拿到的
/// 是"一次失败就是一次失败"，行为最可预测。
///
/// 为什么配对码不变：变了等于让用户口头转给对面的那六位数当场作废，而重启恰恰发生在
/// 用户不在旁边的时候（那才是需要自愈的场景）。
class ControlledRestartPolicy {
  const ControlledRestartPolicy({
    this.maxAttempts = 3,
    this.delay = const Duration(seconds: 2),
  });

  /// 一条授权内最多重启几次。0 = 不自愈。
  final int maxAttempts;

  /// 两次尝试之间的等待（给"端口还没释放/驱动还在初始化"一点时间）。
  final Duration delay;

  /// 关掉自愈（测试与诊断用）。
  static const ControlledRestartPolicy off = ControlledRestartPolicy(maxAttempts: 0);
}

class ControlledSessionController extends ChangeNotifier {
  ControlledSessionController({
    ControlledHostLauncher? launcher,
    DateTime Function()? now,
    ControlledRestartPolicy restart = ControlledRestartPolicy.off,
    String Function()? fixedPairCode,
    SignalingFileResult? signaling,
    String? signalingAddress,
    Future<List<RunningHostProcess>> Function()? findForeignHosts,
    String Function()? qualitySummary,
  })  : _launcher = launcher ?? ProcessControlledHostLauncher(),
        _fixedPairCode = fixedPairCode,
        _signaling = signaling,
        _signalingAddress = signalingAddress,
        _findForeignHosts = findForeignHosts ?? _noForeignHosts,
        _qualitySummary = qualitySummary,
        _now = now ?? DateTime.now,
        _restart = restart;

  final ControlledHostLauncher _launcher;

  /// 用户在本机固定下来的配对码（设置里填了才非空）。空 = 每次授权现生成。
  ///
  /// 为什么允许固定：用户可能把码写进了自己的备注/贴给了对方；每次自动换会让人
  /// "照上次的码输"必然失败，而失败现象与"码错"完全一样，很难自查。
  final String Function()? _fixedPairCode;

  /// 产物目录里 `signaling.json` 的读取结果：界面上要显示"当前信令地址"，
  /// 缺失时还要说清"缺 signaling.json"并给一个打开目录的入口。
  final SignalingFileResult? _signaling;
  final String? _signalingAddress;

  /// 被控页那行「画质：≤640 宽 · ≤300 kbps · 15 fps」的数据源（读当前设置）。
  final String Function()? _qualitySummary;

  /// 设置里有没有一个合法的 6 位配对码。没有就**不让点**「允许被控」：
  /// 码是唯一凭证，点下去只会得到一个服务端错误。null = 没有设置源（测试里恒真）。
  bool get hasPairCode {
    final String? code = _fixedPairCode?.call();
    if (code == null) {
      return true;
    }
    return RegExp(r'^[0-9]{6}$').hasMatch(code.trim());
  }

  /// 当前画质档位的一句话；null = 没有设置源（widget 测试）。
  String? get qualitySummary => _qualitySummary?.call();

  /// 起宿主前先看本机有没有**别人的**宿主在跑（同一设备身份互相顶掉见 duplicate_host_probe.dart）。
  ///
  /// 默认什么都不查：这条要 shell 出去跑 tasklist，widget 测试每点一次「允许被控」
  /// 都等一个进程等于把测试拖成分钟级。真实进程入口（main.dart）显式注入真探针。
  final Future<List<RunningHostProcess>> Function() _findForeignHosts;

  static Future<List<RunningHostProcess>> _noForeignHosts() async =>
      const <RunningHostProcess>[];

  SignalingFileResult? get signaling => _signaling;

  /// 本次真正会传给宿主的信令地址（手填覆盖优先，其次 signaling.json）。
  String? get signalingAddress => _signalingAddress ?? _signaling?.config?.address;
  final DateTime Function() _now;
  final ControlledRestartPolicy _restart;

  ControlledPhase _phase = ControlledPhase.idle;
  String? _pairCode;
  int? _port;
  String? _sessionPin;
  int _appliedInputs = 0;
  DateTime? _controllingSince;
  String? _failureMessage;
  String? _lastHostError;
  String? _hostLogPath;
  double? _framesPerSecond;
  double? _kilobitsPerSecond;
  String? _peerName;

  /// 宿主是否已向信令注册成功（"在线"的口径）。直连模式下恒为 false：
  /// 端口开了只说明本机在听，远端找不到它——两件事不能混成一个"在线"。
  bool _signalingOnline = false;

  /// 本次授权内已自愈重启的次数（deny/会话正常结束即清零）。
  int _restartCount = 0;

  /// 宿主 stdout/stderr 的尾部环形缓冲（最多 [kHostLogLines] 行）。
  ///
  /// 为什么由控制器持有而不是读全局日志：这份日志是**这一个被控进程**说的话，
  /// 用户排查"为什么没连上"时要的是它，而不是整个 App 的 debugPrint 流水。
  final List<String> _hostLog = <String>[];

  /// 保留的宿主日志行数：够看清一次启动 + 一次失败，又不至于把内存当日志盘用。
  static const int kHostLogLines = 200;

  ControlledHostProcess? _process;
  StreamSubscription<String>? _stdout;
  StreamSubscription<String>? _stderr;

  /// 每次 allow/deny 自增：启动途中被断开时，随后到达的进程事件一律作废，
  /// 否则「点了断开又立刻点允许」会看到上一轮的行把新状态改写掉。
  int _generation = 0;
  bool _disposed = false;

  ControlledPhase get phase => _phase;

  /// 仅本次授权有效；idle 时为 null。
  bool get signalingOnline => _signalingOnline;

  /// 界面上那句"信令"的来源：产物目录的 signaling.json（缺失时 error 说明缺什么）。
  SignalingFileResult? get signalingFile => _signaling;

  String? get pairCode => _pairCode;
  int? get port => _port;
  String? get sessionPin => _sessionPin;
  int get appliedInputs => _appliedInputs;
  DateTime? get controllingSince => _controllingSince;
  String? get failureMessage => _failureMessage;

  /// 最近一行宿主 stderr：失败排查用，不当作成功证据。
  String? get lastHostError => _lastHostError;

  /// 本秒的编码帧率 / 码率（宿主 `video_live` 心跳）；null = 还没收到样本。
  double? get framesPerSecond => _framesPerSecond;
  double? get kilobitsPerSecond => _kilobitsPerSecond;

  /// 对端自报的设备名（谁连着我）；null = 没报。
  String? get peerName => _peerName;

  /// 本次授权内已重启几次（0 = 没重启过）。
  int get restartCount => _restartCount;

  /// 宿主日志尾部（只读快照，最新在后）。
  List<String> get hostLog => List<String>.unmodifiable(_hostLog);

  /// 本轮宿主日志的落盘路径；null = 还没起过 / 替身没有落盘。
  String? get hostLogPath => _hostLogPath;

  /// 宿主是否在监听（= 远端此刻有可能连进来）。
  bool get isListening =>
      _phase == ControlledPhase.waiting || _phase == ControlledPhase.controlling;

  /// 此刻本机是否真的在被人操作。
  bool get isBeingControlled => _phase == ControlledPhase.controlling;

  /// 显式授权：起一个只服务一条会话的宿主进程。
  Future<void> allow() async {
    if (_phase != ControlledPhase.idle && _phase != ControlledPhase.failed) {
      return;
    }
    // 先确认本机没有别人的宿主：两个宿主用同一个设备身份同时注册会互相顶掉，
    // 表现是"先前那条在线注册静默死掉"，比直接报错难查得多。
    // 只算「会抢本机默认设备身份」的那些：别人用 --echo-only 或自己的 --identity-dir
    // 起的宿主跟本机注册无关，拦住它们只会让用户点不动。
    final List<RunningHostProcess> foreign = (await _findForeignHosts())
        .where((RunningHostProcess p) => p.usesDefaultIdentity)
        .toList();
    if (foreign.isNotEmpty) {
      _fail('本机已有另一个被控端在运行（${foreign.join('、')}）：'
          '同一设备身份同时注册会互相顶掉，请先停掉它再点「允许被控」');
      return;
    }
    final int generation = ++_generation;
    _failureMessage = null;
    _lastHostError = null;
    // 配对码是**唯一凭证**且只能由用户设定：服务端不再下发随机码，
    // 不带码的注册会被 PAIR_CODE_REQUIRED 拒掉。所以这里不生成随机码——
    // 自动编一个别处看不到的码，等于把「谁在用这台机器」变成没人知道的事。
    final String? fixed = _fixedPairCode?.call();
    if (fixed == null || !RegExp(r'^[0-9]{6}$').hasMatch(fixed.trim())) {
      _fail('还没有设定 6 位配对码：先到设置里设一个（长期有效，直到你修改），再点「允许被控」');
      return;
    }
    _pairCode = fixed.trim();
    _port = null;
    _sessionPin = null;
    _appliedInputs = 0;
    _controllingSince = null;
    _framesPerSecond = null;
    _kilobitsPerSecond = null;
    _peerName = null;
    _restartCount = 0;
    _hostLog.clear();
    _setPhase(ControlledPhase.starting);
    await _startHost(generation, _pairCode!);
  }

  /// 起宿主进程并把它的三条流接上状态机。
  ///
  /// 单独一层是为了自愈：重启与首次启动必须走**同一段**接线，否则"重启用尽"与
  /// "首次启动失败"迟早长出两套不同的收尾（一套记得清日志，一套忘了）。
  Future<void> _startHost(int generation, String pairCode) async {
    final ControlledHostProcess process;
    try {
      process = await _launcher.start(pairCode: pairCode);
    } on ControlledHostExecutableMissing catch (error) {
      if (generation == _generation) {
        _fail(error.toString());
      }
      return;
    } catch (error) {
      if (generation == _generation) {
        _fail('被控宿主启动失败：$error');
      }
      return;
    }
    if (generation != _generation) {
      // 启动途中已被断开：这一轮进程不属于任何授权，立刻收掉。
      process.kill();
      return;
    }
    _process = process;
    _hostLogPath = process.logPath;
    _stdout = process.stdoutLines.listen((String line) => _onStdout(generation, line));
    _stderr = process.stderrLines.listen((String line) => _onStderr(generation, line));
    unawaited(process.exitCode.then((int code) => _onExit(generation, process, code)));
  }

  /// 一键断开：杀进程、等它真的退出，再回到「未被控」。
  Future<void> deny() async {
    final ControlledHostProcess? process = _process;
    if (process == null && _phase == ControlledPhase.idle) {
      return;
    }
    ++_generation;
    _process = null;
    _cancelStreams();
    if (_phase != ControlledPhase.failed) {
      _setPhase(ControlledPhase.stopping);
    }
    process?.kill();
    if (process != null) {
      try {
        await process.exitCode;
      } catch (_) {
        // 进程已经没了（或退出码读不到）：断开的目的（注入能力消失）已经达到。
      }
    }
    _resetSessionFields();
    _restartCount = 0;
    _setPhase(ControlledPhase.idle);
  }

  void _onStdout(int generation, String line) {
    if (generation != _generation) {
      return;
    }
    _appendLog(line);
    final ControlledHostSignal? signal = parseControlledHostLine(line);
    if (signal == null) {
      return;
    }
    if (signal.port != null) {
      _port = signal.port;
    }
    if (signal.signalingRegistered) {
      // 信令注册成功＝这个码是服务端认可的码，界面显示它（不是本机生成的另一个）。
      _signalingOnline = true;
      if (signal.pairCode != null) {
        _pairCode = signal.pairCode;
      }
    }
    if (signal.spkiPin != null) {
      _sessionPin = signal.spkiPin;
    }
    if (signal.appliedInputs != null) {
      _appliedInputs = signal.appliedInputs!;
    }
    if (signal.framesPerSecond != null) {
      _framesPerSecond = signal.framesPerSecond;
    }
    if (signal.kilobitsPerSecond != null) {
      _kilobitsPerSecond = signal.kilobitsPerSecond;
    }
    if (signal.peerName != null) {
      _peerName = signal.peerName;
    }
    if (signal.srpOk) {
      // 配对通过 = 注入路径已开：从这一刻起本机真的能被操作。
      _controllingSince = _now();
      _appliedInputs = 0;
      _setPhase(ControlledPhase.controlling);
      return;
    }
    if (signal.port != null && _phase == ControlledPhase.starting) {
      _setPhase(ControlledPhase.waiting);
      return;
    }
    _notify();
  }

  void _onStderr(int generation, String line) {
    if (generation != _generation || line.trim().isEmpty) {
      return;
    }
    _lastHostError = line.trim();
    // stderr 也进日志区并加前缀：用户把这段贴给运维时，得能分清哪一行是报错。
    _appendLog('[stderr] ${line.trim()}');
  }

  /// 追加一行宿主日志（保留尾部 [kHostLogLines] 行）。
  void _appendLog(String line) {
    final String text = line.trimRight();
    if (text.isEmpty) {
      return;
    }
    _hostLog.add(text);
    if (_hostLog.length > kHostLogLines) {
      _hostLog.removeRange(0, _hostLog.length - kHostLogLines);
    }
  }

  void _onExit(int generation, ControlledHostProcess process, int code) {
    if (generation != _generation || !identical(process, _process)) {
      return;
    }
    _process = null;
    _cancelStreams();
    final bool abnormal = code != 0 && _phase != ControlledPhase.stopping;
    if (abnormal && _restartCount < _restart.maxAttempts && _pairCode != null) {
      // 自愈：同一条授权内重启宿主，配对码不变（远端可以照旧重连）。
      // 只清"这条会话"的量，不动授权本身——授权仍然是用户点的那一次。
      _restartCount++;
      _appendLog('── 宿主异常退出（退出码 $code），重启第 $_restartCount/'
          '${_restart.maxAttempts} 次（配对码不变）──');
      _failureMessage = null;
      _port = null;
      _sessionPin = null;
      _appliedInputs = 0;
      _controllingSince = null;
      _framesPerSecond = null;
      _kilobitsPerSecond = null;
      _peerName = null;
      _setPhase(ControlledPhase.starting);
      final String restartCode = _pairCode!;
      Future<void>.delayed(_restart.delay, () {
        if (generation == _generation) {
          unawaited(_startHost(generation, restartCode));
        }
      });
      return;
    }
    _resetSessionFields();
    if (abnormal) {
      _fail(_lastHostError ?? '被控宿主异常退出（退出码 $code）');
      return;
    }
    // 正常退出 = 会话结束或宿主被停：两种都回到未授权，不留在「等待」。
    _restartCount = 0;
    _setPhase(ControlledPhase.idle);
  }

  void _fail(String message) {
    _failureMessage = message;
    _resetSessionFields();
    _setPhase(ControlledPhase.failed);
  }

  void _resetSessionFields() {
    _signalingOnline = false;
    _pairCode = null;
    _port = null;
    _sessionPin = null;
    _appliedInputs = 0;
    _controllingSince = null;
    _framesPerSecond = null;
    _kilobitsPerSecond = null;
    _peerName = null;
  }

  /// 取消对宿主输出的订阅。
  ///
  /// 不 await：取消本身只为「不再派发」，而迟到的事件已经由代次号挡掉；
  /// 在 widget 测试的假时钟里 await 一个流的 cancel 会挂住整条 deny 链。
  void _cancelStreams() {
    final StreamSubscription<String>? out = _stdout;
    final StreamSubscription<String>? err = _stderr;
    _stdout = null;
    _stderr = null;
    unawaited(out?.cancel());
    unawaited(err?.cancel());
  }

  void _setPhase(ControlledPhase phase) {
    _phase = phase;
    _notify();
  }

  void _notify() {
    if (!_disposed) {
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _disposed = true;
    ++_generation;
    _process?.kill();
    _process = null;
    super.dispose();
  }
}

