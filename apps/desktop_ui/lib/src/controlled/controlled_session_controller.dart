// 被控授权状态机（UI 侧唯一的真相）。
//
// 安全口径：
//   * 默认 idle —— 不起进程、不监听任何端口，App 启动不被控；
//   * 只有 [allow] 会开被控，而它只由本机用户的显式动作调用（页面按钮 / 托盘菜单）；
//   * 授权**不落盘**：进程内状态，App 重启回到 idle；
//   * 一条授权只服务一条会话（host_runner 跑完一条就退出），会话结束即回到 idle ——
//     「对方掉线了但东西还开着」这种状态在这里不存在。

import 'dart:async';
import 'dart:math';

import 'package:flutter/foundation.dart';

import 'controlled_host.dart';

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
      return '未被控';
    case ControlledPhase.starting:
      return '正在启动被控';
    case ControlledPhase.waiting:
      return '等待连接';
    case ControlledPhase.controlling:
      return '正在被控制';
    case ControlledPhase.stopping:
      return '正在断开';
    case ControlledPhase.failed:
      return '被控未启动';
  }
}

class ControlledSessionController extends ChangeNotifier {
  ControlledSessionController({
    ControlledHostLauncher? launcher,
    String Function()? generatePairCode,
    DateTime Function()? now,
  })  : _launcher = launcher ?? ProcessControlledHostLauncher(),
        _generatePairCode = generatePairCode ?? _randomPairCode,
        _now = now ?? DateTime.now;

  final ControlledHostLauncher _launcher;
  final String Function() _generatePairCode;
  final DateTime Function() _now;

  ControlledPhase _phase = ControlledPhase.idle;
  String? _pairCode;
  int? _port;
  String? _sessionPin;
  int _appliedInputs = 0;
  DateTime? _controllingSince;
  String? _failureMessage;
  String? _lastHostError;

  ControlledHostProcess? _process;
  StreamSubscription<String>? _stdout;
  StreamSubscription<String>? _stderr;

  /// 每次 allow/deny 自增：启动途中被断开时，随后到达的进程事件一律作废，
  /// 否则「点了断开又立刻点允许」会看到上一轮的行把新状态改写掉。
  int _generation = 0;
  bool _disposed = false;

  ControlledPhase get phase => _phase;

  /// 仅本次授权有效；idle 时为 null。
  String? get pairCode => _pairCode;
  int? get port => _port;
  String? get sessionPin => _sessionPin;
  int get appliedInputs => _appliedInputs;
  DateTime? get controllingSince => _controllingSince;
  String? get failureMessage => _failureMessage;

  /// 最近一行宿主 stderr：失败排查用，不当作成功证据。
  String? get lastHostError => _lastHostError;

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
    final int generation = ++_generation;
    _failureMessage = null;
    _lastHostError = null;
    _pairCode = _generatePairCode();
    _port = null;
    _sessionPin = null;
    _appliedInputs = 0;
    _controllingSince = null;
    _setPhase(ControlledPhase.starting);

    final ControlledHostProcess process;
    try {
      process = await _launcher.start(pairCode: _pairCode!);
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
    _setPhase(ControlledPhase.idle);
  }

  void _onStdout(int generation, String line) {
    if (generation != _generation) {
      return;
    }
    final ControlledHostSignal? signal = parseControlledHostLine(line);
    if (signal == null) {
      return;
    }
    if (signal.port != null) {
      _port = signal.port;
    }
    if (signal.spkiPin != null) {
      _sessionPin = signal.spkiPin;
    }
    if (signal.appliedInputs != null) {
      _appliedInputs = signal.appliedInputs!;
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
  }

  void _onExit(int generation, ControlledHostProcess process, int code) {
    if (generation != _generation || !identical(process, _process)) {
      return;
    }
    _process = null;
    _cancelStreams();
    _resetSessionFields();
    if (code != 0 && _phase != ControlledPhase.stopping) {
      _fail(_lastHostError ?? '被控宿主异常退出（退出码 $code）');
      return;
    }
    // 正常退出 = 会话结束或宿主被停：两种都回到未授权，不留在「等待」。
    _setPhase(ControlledPhase.idle);
  }

  void _fail(String message) {
    _failureMessage = message;
    _resetSessionFields();
    _setPhase(ControlledPhase.failed);
  }

  void _resetSessionFields() {
    _pairCode = null;
    _port = null;
    _sessionPin = null;
    _appliedInputs = 0;
    _controllingSince = null;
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

String _randomPairCode() {
  final Random random = Random.secure();
  return List<String>.generate(6, (_) => random.nextInt(10).toString()).join();
}
