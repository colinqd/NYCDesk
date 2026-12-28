import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../../protocol/gen/errors_gen.dart';
import '../connect/connect_string.dart';
import '../session/media_lanes.dart';
import 'pairing_error_text.dart';
import 'pairing_gateway.dart';

/// 连接页状态机（任务卡口径）：idle → connecting → connected / failed。
/// 失败原因分 wire 错误码与超时两种，供 UI 选择文案。
///
/// schema_rev 28 / COL-248 起，它同时是"会话意图"的状态机：腿（打洞/中继/直连）只提供
/// 候选，失败只落日志与候选表（[failureReasons]），**不写用户可见的失败**；`connected`
/// 是终态，晚到的腿事件一律幂等丢弃；只有「全腿终结 + 没有存活连接」才进 `failed`，
/// 并且逐条列出每条路径的原因，然后在后台按 1/2/4…15 秒重试（界面显示「重试中（第 n 次）」）。
enum PairingPhase { idle, connecting, connected, failed }

/// 失败原因；只有 [PairingPhase.failed] 时有意义。
enum PairingFailureKind { none, wire, timeout }

/// 一次尝试的结论（内部用）。
class _AttemptOutcome {
  const _AttemptOutcome.success(this.session) : failure = null, timedOut = false;
  const _AttemptOutcome.failure(this.failure) : session = null, timedOut = false;
  const _AttemptOutcome.timedOut()
      : session = null,
        failure = null,
        timedOut = true;
  /// 结论作废（已取消 / 已被新请求取代 / 已经连上）：既不算失败也不算成功。
  const _AttemptOutcome.discarded()
      : session = null,
        failure = null,
        timedOut = false;

  final SessionSummary? session;
  final PairingResult? failure;
  final bool timedOut;

  bool get isSuccess => session != null;
  bool get isDiscarded => session == null && failure == null && !timedOut;
}

/// 连接/配对表单控制器。只依赖 [PairingGateway]，不碰 FFI/网络。
class PairingController extends ChangeNotifier {
  PairingController({
    required this.gateway,
    this.timeout = const Duration(seconds: 15),
    String host = '',
    String port = '3389',
    String code = '',
    List<Duration> retryBackoff = const <Duration>[
      Duration(seconds: 1),
      Duration(seconds: 2),
      Duration(seconds: 4),
      Duration(seconds: 8),
      Duration(seconds: 15),
    ],
  })  : _host = host,
        _port = port,
        _code = code,
        _retryBackoff = retryBackoff;

  final PairingGateway gateway;
  final Duration timeout;

  /// 后台重试的退避表：第 n 次失败后等 `_retryBackoff[min(n-1, len-1)]`。
  /// 最后一项是上限（15 秒），之后的每次都用它 —— 不给"上限"另写一个字段，
  /// 否则两个数会各自漂移。测试注入全零表，生产用默认。
  final List<Duration> _retryBackoff;

  String _host;
  String _port;
  String _code;

  /// 端点配置 `session_pins` 解析出的会话通道 pin（1..4 条）；空 = 会话身份未配置，连接会被拒绝。
  List<String> _sessionPins = const <String>[];
  String? _sessionPinSourceLabel;
  PairingPhase _phase = PairingPhase.idle;
  PairingFailureKind _failureKind = PairingFailureKind.none;
  PairingGateway? _activeGateway;
  SessionSummary? _session;
  String? _errorWire;

  /// 失败时原生库给的具体原因（信令那一跳的失败态比 ABI 错误码细）。
  /// 界面优先显示它：把"码不对"与"服务器没了"折叠成同一句话，用户就不知道下一步做什么。
  String? _errorDetail;

  /// 每条已终结的路径各自的原因（COL-248）。界面逐条列出 —— 用户要的是"哪条路为什么不行"，
  /// 而不是一句"连接失败"。成功一次就清空（连上即终态，旧的失败不该还挂在旁边）。
  final List<String> _failureReasons = <String>[];

  /// 已发生的后台重试次数（0 = 没有在重试）。界面上的「第 n 次」就是它。
  int _retryAttempt = 0;

  /// 连上即终态：一旦置位，任何晚到的腿失败/成功事件都不许再改界面（幂等丢弃）。
  bool _settled = false;

  /// 当前这一轮**网关调用**（`pair` / `pairViaSignaling`）本身，以及它的完成口。
  ///
  /// 为什么必须记住它：本端超时只是"我不等了"，不等于原生那条会话线程结束了。没有这个
  /// 占位，后台重试会在上一条腿还活着时再拨一次 —— 两条腿各自计时、重复开洞，先成功的
  /// 那次还会被后到的失败覆盖（review #2）。同一个守卫用户点按钮与后台重试共用。
  Future<PairingResult>? _inflight;
  Completer<void>? _inflightDone;

  /// 退避等待的定时器与唤醒口。存下来是为了 [cancel] / [dispose] 能真的把它停掉：
  /// 一个还活着的重试定时器会在页面销毁后继续拨号（也让 widget 测试报"pending timer"）。
  Timer? _retryTimer;
  Completer<void>? _retryWake;

  /// D6（NYCD-450）：会话建立后断开的重连状态。
  ///
  /// 为什么重连归控制器而不是会话页：重连要重放**同一次**配对请求（直连或信令），
  /// 只有控制器手里有它；会话页只负责把状态画成卡片。
  bool _reconnecting = false;
  int _reconnectAttempt = 0;
  Duration? _reconnectIn;
  String? _reconnectError;
  bool _reconnectBusy = false;
  Timer? _reconnectTimer;
  Timer? _reconnectTicker;
  PairingRequest? _lastRequest;
  bool _disposed = false;

  /// 上一次提交是不是经信令（[retry] 要重走同一条路）。
  SignalingPairingRequest? _lastSignaling;

  /// 上次失败时对端**实际出示**的指纹（v1.19 `nycdesk_peer_pin`）。null = 拿不到。
  /// 身份变化对话框靠它把"之前/现在"并列，不再为了看指纹再拨一次号。
  String? _failurePeerPin;
  String? _hostError;
  String? _portError;
  String? _codeError;
  int _generation = 0;

  /// 允许配对码为空 = 本次连接不启用 SRP。
  ///
  /// 为什么需要这个开关：SRP 只在 host 用 `--require-code` 启用时才该发起，而
  /// `client_runner.cpp:601` 判的是「srp_code 非空」，空串才是正解。但手动输入路径
  /// 必须强制合法配对码（6–64 位，见 [normalizePairCode]；防误触发起必然失败的空码连接），
  /// 两者语义冲突。
  /// 折中：校验规则默认不变；仅 `NYCDESK_AUTOCONNECT` 未给 code 时由
  /// [allowEmptyCode] 打开豁免，用户手动清空配对码仍然报错。
  bool _allowEmptyCode = false;
  bool get allowEmptyCode => _allowEmptyCode;
  set allowEmptyCode(bool value) {
    if (_allowEmptyCode == value) {
      return;
    }
    _allowEmptyCode = value;
    _codeError = null;
    notifyListeners();
  }

  /// 当前会话的实时状态（远端帧尺寸 / 引擎纹理 id / 帧级失败）。
  /// null 表示还没连上，或落在不提供实时状态的网关（预览/测试）。
  SessionLiveState? _live;
  PairingGateway? _liveSource;

  String get host => _host;
  String get port => _port;
  String get code => _code;
  List<String> get sessionPins => _sessionPins;
  String? get sessionPinSourceLabel => _sessionPinSourceLabel;
  PairingPhase get phase => _phase;
  PairingFailureKind get failureKind => _failureKind;
  bool get failed => _phase == PairingPhase.failed;
  SessionSummary? get session => _session;
  String? get errorWire => _errorWire;
  String? get errorDetail => _errorDetail;
  String? get failurePeerPin => _failurePeerPin;
  String? get hostError => _hostError;
  String? get portError => _portError;
  String? get codeError => _codeError;
  bool get busy => _phase == PairingPhase.connecting;

  /// 每条已终结路径的原因（只读副本）。空 = 没有失败过，或已经连上。
  List<String> get failureReasons => List<String>.unmodifiable(_failureReasons);

  /// 已经发生的后台重试次数（0 = 没有在重试）。
  int get retryAttempt => _retryAttempt;

  /// 是否处于「失败后仍在后台重试」：界面据此显示「重试中（第 n 次）」而不是一条死路。
  bool get retrying => _phase == PairingPhase.failed && _retryAttempt > 0;

  /// 会话已建立后断开，是否正在自动重连（D6）。
  bool get reconnecting => _reconnecting;

  /// 已经发起过的重连次数（0 = 还在等第一次倒计时）。
  int get reconnectAttempt => _reconnectAttempt;

  /// 距下一次自动重连还有多久；不在重连或正在拨号时为 null。
  Duration? get reconnectIn => _reconnecting ? _reconnectIn : null;

  /// 最近一次重连失败的原因；null = 没有失败（或已经成功）。
  String? get reconnectError => _reconnectError;

  /// 是否有一个**连接意图**正在推进（正在拨号，或失败后还在后台重试）。
  ///
  /// 为什么不能只看 [busy]：重试期间 phase 是 failed（busy=false），按钮仍可点，而点下去
  /// `_run` 会把阶段改成 connecting、新尝试又被「上一轮还在途」的守卫丢弃 —— 界面就永远
  /// 停在「连接中」（PR #3 review #2）。所以「能不能再点」与「是不是新的一轮」都看这一位。
  bool get attempting => busy || _retryAttempt > 0;

  /// 是否已经连上（终态）。晚到的腿事件必须按它幂等丢弃。
  bool get connected => _phase == PairingPhase.connected;

  /// 上一次提交经信令时的请求（失败框中"连不上 码@服务器"用它）。null = 直连。
  SignalingPairingRequest? get lastSignaling => _lastSignaling;

  /// 会话页的实时状态；null 表示没有（预览/测试网关）。
  SessionLiveState? get live => _live;

  /// 四路媒体/功能开关的唯一状态源（COL-254）。
  ///
  /// 为什么归控制器而不是会话页：会话断开必须让四路全部回 off，而"断开"这件事
  /// 有两种来源——用户点断开（[disconnect]）和对端先断（实时状态里 sessionRunning
  /// 变 false）。两个入口都在这里，页面只在它上面读写状态。
  late final MediaLanes media = MediaLanes(onChanged: notifyListeners);

  /// 远端真实分辨率（收到首帧后才有）。
  int? get remoteWidth => _live?.remoteWidth;
  int? get remoteHeight => _live?.remoteHeight;

  /// 帧级失败原因文案；null = 画面正常。
  String? get frameError => _live?.frameError;

  /// 会话页的输入出口（画面上的鼠标/键盘事件）：只转发给当前网关，控制器不碰 FFI。
  int sendInput(DesktopInputEvent event) => (_activeGateway ?? gateway).sendInput(event);

  /// 会话页文本入口（输入法上屏）；同样只转发，不碰 FFI。
  ///
  /// [coveredKey] 见 [PairingGateway.sendText]：同一物理键在按键通道已经送过时，
  /// 文本这一份由被控端丢掉（schema_rev 18）。网关不支持这个凭据时调用方应传 0。
  int sendText(String text, int replaceLen, {int coveredKey = 0}) =>
      (_activeGateway ?? gateway).sendText(text, replaceLen: replaceLen, coveredKey: coveredKey);

  /// 文本通道是否支持 coveredKey 去重（DLL ABI ≥ v1.15）。
  bool get supportsTextKeyDedup => (_activeGateway ?? gateway).supportsTextKeyDedup;

  /// 会话页选屏入口（v1.12 多屏）。只转发，不碰 FFI。
  int selectDisplay(int displayId) => (_activeGateway ?? gateway).selectDisplay(displayId);

  /// 一次设好目标三件：连接串解析出来的地址与码、以及自动连接（NYCDESK_AUTOCONNECT）都给这一个入口。
  /// 分开调三个 update 会各自 notify 一次，表单在中间态可能闪一次"缺少主机"。
  void setTarget({required String host, required String port, required String code}) {
    _host = host;
    _port = port;
    _code = code;
    _hostError = null;
    _portError = null;
    _codeError = null;
    notifyListeners();
  }

  /// 端点解析结果变化时同步**会话身份**：`PairingRequest` 必须带着它去拨号，
  /// 否则会话通道会以"没有身份"为由**拒绝连接**（2026-12-01 起不再退回明文）。
  void updateSessionPins(List<String> pins, String? sourceLabel) {
    _sessionPins = List<String>.unmodifiable(pins);
    _sessionPinSourceLabel = sourceLabel;
    notifyListeners();
  }

  static String? validateHost(String value) {
    final String text = value.trim();
    if (text.isEmpty) {
      return '请输入主机地址';
    }
    final RegExp ipv4Pattern = RegExp(r'^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$');
    final RegExpMatch? ipv4 = ipv4Pattern.firstMatch(text);
    if (ipv4 != null) {
      for (int index = 1; index <= 4; index++) {
        if (int.parse(ipv4.group(index)!) > 255) {
          return '主机地址格式不正确';
        }
      }
      return null;
    }
    final RegExp hostnamePattern = RegExp(
      r'^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)*$',
    );
    if (!hostnamePattern.hasMatch(text)) {
      return '主机地址格式不正确';
    }
    return null;
  }

  static String? validatePort(String value) {
    final int? port = int.tryParse(value.trim());
    if (port == null) {
      return '端口必须是数字';
    }
    if (port < 1 || port > 65535) {
      return '端口范围 1–65535';
    }
    return null;
  }

  /// 配对码判定**只依赖** [normalizePairCode]：连接页与网关必须看到同一份规范化结果，
  /// 否则会出现"界面接受了、网关按旧规则又拒绝"或者"大小写不同的码被当成两回事"。
  static String? validateCode(String value) {
    try {
      normalizePairCode(value);
      return null;
    } on ConnectInputError catch (error) {
      return error.message;
    }
  }

  /// 本次要发给网关的配对码（规范化后的形态）；null = 不合法。
  ///
  /// 空值合法这条**只对自动连接开放**：手动输入时让人轻易留空，会得到一次必然
  /// 失败的连接（对端要求配对码）或一次静默的免认证连接（对端不要求），两种都
  /// 不是用户想要的。详见 [allowEmptyCode]。
  String? _codeForRun() {
    if (_allowEmptyCode && _code.trim().isEmpty) {
      return '';
    }
    try {
      return normalizePairCode(_code);
    } on ConnectInputError {
      return null;
    }
  }

  Future<void> submit() => _run(gateway);

  /// 经信令服务器连接（v1.21）：服务器地址、配对码与服务器 pin 都由页面校验过。
  Future<void> submitViaSignaling(SignalingPairingRequest request) =>
      _run(gateway, signaling: request);

  /// 界面预览：用模拟网关走同一套校验与流程，不建立真实连接。
  Future<void> preview() =>
      _run(const DemoPairingGateway(), signaling: _lastSignaling);

  Future<void> retry() {
    _errorWire = null;
    _errorDetail = null;
    _failureKind = PairingFailureKind.none;
    _retryAttempt = 0;
    _failureReasons.clear();
    _stopReconnect();
    // 手动重试是**用户显式重启**：先让后台那一轮作废（代数 +1），否则它会在下一次
    // 检查点与新的一轮打架。后台自动重试不经过这里。
    _generation++;
    _wakeRetry();
    return _run(gateway, signaling: _lastSignaling);
  }

  void _bindLive(PairingGateway source) {
    if (identical(_liveSource, source)) {
      // 同一个网关：只刷新当前值，不重复订阅（重试时每轮都调一次，重复监听会叠加回调）。
      _live = source.liveState.value;
      return;
    }
    _unbindLive();
    _liveSource = source;
    // 先读当前值再订阅：网关可能在配对期间就已经收到首帧。
    _live = source.liveState.value;
    source.liveState.addListener(_onLiveChanged);
  }

  void _unbindLive() {
    _liveSource?.liveState.removeListener(_onLiveChanged);
    _liveSource = null;
    _live = null;
  }

  void _onLiveChanged() {
    _live = _liveSource?.liveState.value;
    // 连上即终态（COL-248）：首帧/会话已跑起来本身就是"连上了"的证据，比任何一次
    // 本端等待的结论都强。现场是「界面已经报连接失败，画面其实已经出来了」——
    // 那正是把"本地计时"当成判据的后果。这里反过来由事实改界面。
    if (!_settled && _live != null && _live!.indicatesConnected) {
      _settleConnected(_session);
    } else if (_reconnecting &&
        _live != null &&
        (_live!.sessionRunning == true ||
            (_live!.sessionRunning == null && _live!.remoteWidth != null))) {
      // 重连超时后原生迟到建链成功（CONNECTED/首帧）：也要收敛为已连接并停掉倒计时，
      // 否则下一拍再拨会拿到 ALREADY_RUNNING 无限重拨（NYCD-451 medium）。
      _settleConnected(_session);
    }
    // 对端先断（COL-254）：实时状态说会话线程已经不在跑了，四路开关必须跟着回 off。
    // 留着 on 的话，用户在下一次会话里会看到一个"已经在看"的摄像头/远程桌面，
    // 而那一路其实什么都没连。两条规则互不相干：一条是"事实说连上了"，一条是
    // "事实说没了"，同一次回调里至多成立一条。
    if (_live != null && _live!.sessionRunning == false) {
      media.resetAll();
      // D6：会话已建立后断开 → 进入重连（有明确失败原因时不自动重试，见 [_beginReconnect]）。
      if (_settled) {
        _beginReconnect();
      }
    }
    notifyListeners();
  }

  void cancel() {
    if (!busy && !retrying && _phase != PairingPhase.failed) {
      return;
    }
    // 取消后台重试：代数先加一，循环在下一个检查点看到它就不再发起新的一次；
    // 已经在退避里的那一拍当场唤醒（否则用户点了取消，界面还要等完这一拍才有反应）。
    _generation++;
    _stopReconnect();
    _wakeRetry();
    _phase = PairingPhase.idle;
    _failureKind = PairingFailureKind.none;
    _retryAttempt = 0;
    _failureReasons.clear();
    _settled = false;
    _unbindLive();
    media.resetAll();
    unawaited(_activeGateway?.disconnect() ?? Future<void>.value());
    notifyListeners();
  }

  void disconnect() {
    _generation++;
    _stopReconnect();
    _lastRequest = null;
    _wakeRetry();
    _unbindLive();
    _session = null;
    _errorWire = null;
    _failurePeerPin = null;
    _failureKind = PairingFailureKind.none;
    _retryAttempt = 0;
    _failureReasons.clear();
    _settled = false;
    _phase = PairingPhase.idle;
    media.resetAll();
    unawaited(gateway.disconnect());
    notifyListeners();
  }

  /// 连上即终态：一次进入就不再出来，并且**清掉一切失败痕迹**（文案、wire 码、原因表、
  /// 重试计数）。晚到的失败事件因此没有东西可改（[_settled] 之后的写入一律被丢）。
  void _settleConnected(SessionSummary? session) {
    _settled = true;
    _stopReconnect();
    if (session != null) {
      _session = session;
    }
    _phase = PairingPhase.connected;
    _failureKind = PairingFailureKind.none;
    _errorWire = null;
    _errorDetail = null;
    _failurePeerPin = null;
    _failureReasons.clear();
    _retryAttempt = 0;
  }

  Future<void> _run(PairingGateway selected, {SignalingPairingRequest? signaling}) async {
    // 同一个守卫覆盖两种情形：正在拨号，与「已经失败但还在后台重试」。后者若放进来，
    // 阶段会被改成 connecting，而新尝试随即被在途守卫丢弃 —— 界面卡在「连接中」。
    if (attempting || _reconnecting) {
      return;
    }
    _errorWire = null;
    _errorDetail = null;
    _failurePeerPin = null;
    _failureReasons.clear();
    _retryAttempt = 0;
    _settled = false;
    // 新的一次连接意图从"什么都没开"开始（COL-254）：上一轮失败后页面已经退回表单，
    // 若 lane 还留着 on，下一次连上时摄像头/远程桌面会一进来就是开着的。
    media.resetAll();
    // 信令那一路的地址/码由页面校验过（它们是"服务器"与"码@服务器"两种形状，
    // 与这里的 host/port 三件套不是同一组字段），所以只在直连路径上做表单校验。
    String code = '';
    if (signaling == null) {
      _hostError = validateHost(_host);
      _portError = validatePort(_port);
      final String? normalized = _codeForRun();
      _codeError = normalized == null ? validateCode(_code) : null;
      if (_hostError != null || _portError != null || normalized == null) {
        _phase = PairingPhase.idle;
        notifyListeners();
        return;
      }
      code = normalized;
    }
    _lastSignaling = signaling;
    final int generation = ++_generation;
    _activeGateway = selected;
    _phase = PairingPhase.connecting;
    _failureKind = PairingFailureKind.none;
    notifyListeners();

    final PairingRequest request = PairingRequest(
      host: _host.trim(),
      port: int.tryParse(_port.trim()) ?? 0,
      // 规范化后的码：`abcd-1234` 与 `ABCD 1234` 发给对端的是同一个 `ABCD1234`。
      code: code,
      sessionPins: _sessionPins,
      sessionPinSourceLabel: _sessionPinSourceLabel,
    );
    _lastRequest = request;
    // 先订阅再拨号：首帧可能在这一轮返回之前就到了（那也是一种"已连上"的证据）。
    _bindLive(selected);
    notifyListeners();
    await _attemptLoop(generation, selected, request, signaling);
  }

  /// 一轮会话意图：拨一次 → 成功即终态；失败记原因、进 failed、退避后再来。
  ///
  /// 为什么失败之后还继续：设计稿 §3 的口径是「连不上」需要三个条件同时成立，
  /// 其中一条是重试已达上限。所以 failed 只是**当前这一轮**的结论，后台照常重试，
  /// 用户点取消才停（[cancel]）。
  Future<void> _attemptLoop(int generation, PairingGateway selected, PairingRequest request,
      SignalingPairingRequest? signaling) async {
    var attempt = 0;
    while (true) {
      attempt++;
      final _AttemptOutcome outcome =
          await _attemptOnce(generation, selected, request, signaling);
      if (generation != _generation) {
        return; // 已取消或被新请求取代：晚到的结论一律丢弃。
      }
      if (outcome.isSuccess) {
        // 成功**先于** `_settled` 判断（PR #3 review #1）：首帧/`sessionRunning` 会在
        // 网关返回之前就把界面切成「已连接」，那时的摘要还是 null。若在这里因为"已经
        // settled"把这次**成功返回**丢掉，摘要就永远落不下来 —— 界面「已连接」、
        // 对端那一行却是「未知对端」。所以：同一代里的成功一律补装摘要（幂等）。
        _settleConnected(outcome.session);
        notifyListeners();
        // D6：会话建立即死（网关返回成功时 live 已经说不在跑）→ 立刻进入重连，
        // 不能停在「连接中…」等一个永远不会来的事件。
        if (_live?.sessionRunning == false) {
          _beginReconnect();
        }
        return;
      }
      if (_settled) {
        return;
      }
      if (outcome.isDiscarded) {
        // 同代里的 discarded 只剩「网关判取消」这一种（generation 变化与 settled 已在上面
        // 处理）：不能停在 connecting，按失败收敛，让界面给出可重试的结局。
        _recordFailure(_AttemptOutcome.failure(
            PairingFailure(ProtocolErrorCode.internal.wire, detail: '连接被取消')));
        _retryAttempt = 0;
        notifyListeners();
        return;
      }
      _recordFailure(outcome);
      // 身份/配置类失败**不进重试**（CREW：安全错误不许被重试逻辑洗掉）。
      // 判据取协议的 retryable 位（errors.toml 的单一事实源），这里只补一条本端口径：
      // 超时是本端某一轮的结论，永远可重试。
      if (!_retryable(outcome)) {
        _retryAttempt = 0;
        notifyListeners();
        return;
      }
      _retryAttempt = attempt;
      notifyListeners();
      // 上一轮的原生调用可能还活着：**等它收尾再决定下一轮**，而不是并存第二条腿。
      // 用户点按钮那条路同样被 _attemptOnce 的同一把守卫挡着（两处共用 _inflight）。
      final Completer<void>? pending = _inflightDone;
      if (pending != null) {
        await pending.future;
        if (generation != _generation || _settled) {
          return;
        }
      }
      final Duration wait = _backoffFor(attempt);
      // 重试前把上一次的会话线程收干净（原生那边可能还挂着半条会话）。
      await _sleep(wait);
      if (generation != _generation || _settled) {
        return;
      }
      await selected.disconnect();
      if (generation != _generation || _settled) {
        return;
      }
    }
  }

  /// 这一轮的结论值不值得再来一次。白名单：只有协议标了 retryable 的码与"本端超时"可重试。
  ///
  /// 为什么白名单而不是黑名单：黑名单会让**新加的错误码自动变成可重试**，于是"证书不匹配"
  /// 被洗成"连接超时"（NYCD-34 的现场），用户看到的是"请重试"，而重试一万次也不会变对。
  bool _retryable(_AttemptOutcome outcome) {
    if (outcome.timedOut) {
      return true;
    }
    final PairingResult? failure = outcome.failure;
    if (failure is! PairingFailure) {
      return false;
    }
    final ProtocolErrorCode? code = ProtocolErrorCode.parse(failure.wire);
    return code != null && code.retryable;
  }

  /// 退避：第 n 次失败后等 `backoff[min(n-1, len-1)]`（默认 1/2/4/8/15 秒，15 秒封顶）。
  Duration _backoffFor(int attempt) {
    if (_retryBackoff.isEmpty) {
      return Duration.zero;
    }
    final int index = attempt - 1 < _retryBackoff.length ? attempt - 1 : _retryBackoff.length - 1;
    return _retryBackoff[index < 0 ? 0 : index];
  }

  Future<_AttemptOutcome> _attemptOnce(int generation, PairingGateway selected,
      PairingRequest request, SignalingPairingRequest? signaling) async {
    // 上一轮的原生调用可能还活着（本端超时只是"我不等了"）：等它收尾再发起这一轮，
    // 而不是把新的一轮直接判 discarded —— 那会让 phase 永久停在 connecting（D-02）。
    while (_inflight != null) {
      final Completer<void>? done = _inflightDone;
      if (done == null) {
        return const _AttemptOutcome.discarded();
      }
      await done.future;
      if (generation != _generation || _settled) {
        return const _AttemptOutcome.discarded();
      }
    }
    final Future<PairingResult> call;
    try {
      call = signaling == null ? selected.pair(request) : selected.pairViaSignaling(signaling);
    } on Object catch (error) {
      // 网关同步抛错（状态错误/通道错误）：转成失败结论，不让异常穿透到 unawaited
      // 调用方把 phase 留在 connecting（D-07）。
      return _AttemptOutcome.failure(
          PairingFailure(ProtocolErrorCode.internal.wire, detail: '配对调用失败：$error'));
    }
    _beginInflight(call);
    try {
      final PairingResult result = await call.timeout(timeout);
      if (generation != _generation) {
        return const _AttemptOutcome.discarded(); // 已取消/被新请求取代：结论丢弃
      }
      // 这里**不**因为 `_settled` 丢弃：首帧可能在网关返回之前就把界面切成「已连接」，
      // 而这次的返回值正是会话摘要唯一的来源（PR #3 review #1）。调用方会幂等地补上它。
      switch (result) {
        case PairingSuccess(session: final SessionSummary session):
          return _AttemptOutcome.success(session);
        case PairingFailure(
            wire: final String wire,
            peerPin: final String? peerPin,
            detail: final String? detail
          ):
          _errorWire = wire;
          _failurePeerPin = peerPin;
          _errorDetail = detail;
          return _AttemptOutcome.failure(result);
        case PairingTimeout():
          return const _AttemptOutcome.timedOut();
        case PairingCancelled():
          // 同代里网关主动判取消（原生侧断开/取消）：不能停在 connecting。
          return _AttemptOutcome.failure(
              PairingFailure(ProtocolErrorCode.internal.wire, detail: '连接被取消'));
      }
    } on TimeoutException {
      // 超时只是**本端这一轮**的结论，不是"连不上"：原生会话线程可能还在建链，
      // 而且真建起来之后画面会自己出来（现场就是这样）。所以迟到的成功照样认。
      unawaited(call.then((PairingResult late) {
        if (generation != _generation) {
          return;
        }
        // 与上面同一条理由：这一代里迟到的成功要能把摘要补上，即使界面已经被
        // 首帧切成「已连接」（`_settleConnected` 幂等，只会补 session）。
        if (late is PairingSuccess) {
          _settleConnected(late.session);
          notifyListeners();
        }
      }, onError: (Object _) {}));
      return const _AttemptOutcome.timedOut();
    } on Object catch (error) {
      // 网关 future 以非超时异常失败：同样转成失败结论，让 phase 收敛到 failed（D-07）。
      return _AttemptOutcome.failure(
          PairingFailure(ProtocolErrorCode.internal.wire, detail: '配对调用失败：$error'));
    }
  }

  /// 占住「这一轮调用」；它真的返回（成功/失败/异常）时才让位。
  void _beginInflight(Future<PairingResult> call) {
    _inflight = call;
    _inflightDone = Completer<void>();
    unawaited(call.then((PairingResult _) => _endInflight(call),
        onError: (Object _, StackTrace __) => _endInflight(call)));
  }

  void _endInflight(Future<PairingResult> call) {
    if (!identical(_inflight, call)) {
      return;
    }
    _inflight = null;
    final Completer<void>? done = _inflightDone;
    _inflightDone = null;
    if (done != null && !done.isCompleted) {
      done.complete();
    }
  }

  /// 把这一轮每条腿的结论记进候选表。**不**改 phase：phase 只有在整轮终结时才由
  /// [_attemptLoop] 改成 failed（那才是用户可见的"失败"）。
  void _recordFailure(_AttemptOutcome outcome) {
    final String reason;
    if (outcome.timedOut) {
      _failureKind = PairingFailureKind.timeout;
      reason = kPairingTimeoutMessage;
    } else {
      _failureKind = PairingFailureKind.wire;
      final PairingResult? failure = outcome.failure;
      final String? wire = failure is PairingFailure ? failure.wire : null;
      _errorWire = wire;
      reason = failure is PairingFailure && failure.detail != null && failure.detail!.isNotEmpty
          ? failure.detail!
          : (wire == null ? kPairingTimeoutMessage : pairingErrorMessage(wire));
    }
    if (!_failureReasons.contains(reason)) {
      _failureReasons.add(reason);
    }
    _errorDetail = _failureReasons.length == 1 ? _failureReasons.first : _failureReasons.join('\n');
    _phase = PairingPhase.failed;
    // 失败会把界面退回表单（会话页卸载），四路开关跟着归零（COL-254）。
    media.resetAll();
  }

  /// 停掉退避等待：取消定时器并让等待方立刻返回。
  void _wakeRetry() {
    _retryTimer?.cancel();
    _retryTimer = null;
    final Completer<void>? wake = _retryWake;
    _retryWake = null;
    if (wake != null && !wake.isCompleted) {
      wake.complete();
    }
  }

  /// 等一个退避窗口。用可取消的 Timer 而不是 `Future.delayed`：后者没法在
  /// [cancel]/[dispose] 时收掉，页面关了还会再拨一次号。
  Future<void> _sleep(Duration wait) {
    if (wait <= Duration.zero) {
      return Future<void>.value();
    }
    final Completer<void> wake = Completer<void>();
    _retryWake = wake;
    _retryTimer = Timer(wait, () {
      _retryTimer = null;
      if (!wake.isCompleted) {
        wake.complete();
      }
    });
    return wake.future;
  }

  /// D6：会话已建立后断开 → 进入自动重连。
  ///
  /// 有明确失败原因（`live.sessionError` 非空）时不自动重试：安全/身份类失败重试
  /// 一万次也不会变对（CREW：安全错误不许被重试逻辑洗掉），由用户点「重新连接」。
  void _beginReconnect() {
    if (_disposed || _reconnecting || _phase != PairingPhase.connected) {
      return;
    }
    if (_live?.sessionError != null) {
      return;
    }
    // 非可重试的重连失败已经停手：后续 live 再报 sessionRunning=false 也不许重新
    // 触发自动重连，等用户显式点「重新连接」（reconnectNow 会清掉这个原因）。
    if (_reconnectError != null) {
      return;
    }
    if (_lastRequest == null && _lastSignaling == null) {
      return;
    }
    _reconnecting = true;
    _reconnectAttempt = 0;
    _reconnectError = null;
    _scheduleReconnect();
  }

  /// 排下一次自动重连：倒计时每秒刷新一次界面，到点发起一次尝试。
  void _scheduleReconnect() {
    _reconnectTimer?.cancel();
    _reconnectTicker?.cancel();
    final Duration wait = _backoffFor(_reconnectAttempt + 1);
    _reconnectIn = wait;
    if (wait > Duration.zero) {
      _reconnectTicker = Timer.periodic(const Duration(seconds: 1), (Timer _) {
        final Duration? left = _reconnectIn;
        if (left == null) {
          return;
        }
        final Duration next = left - const Duration(seconds: 1);
        _reconnectIn = next.isNegative ? Duration.zero : next;
        notifyListeners();
      });
    }
    _reconnectTimer = Timer(wait, () {
      _reconnectTicker?.cancel();
      _reconnectTicker = null;
      _reconnectIn = null;
      unawaited(_attemptReconnect());
    });
    notifyListeners();
  }

  /// 用户点「重新连接」：不等倒计时，立刻发起一次重连（失败后仍按退避继续）。
  void reconnectNow() {
    if (_disposed || _phase != PairingPhase.connected || _reconnectBusy) {
      return;
    }
    if (_lastRequest == null && _lastSignaling == null) {
      return;
    }
    _reconnectTimer?.cancel();
    _reconnectTimer = null;
    _reconnectTicker?.cancel();
    _reconnectTicker = null;
    _reconnectIn = null;
    _reconnectError = null;
    _reconnecting = true;
    unawaited(_attemptReconnect());
  }

  Future<void> _attemptReconnect() async {
    if (_disposed || !_reconnecting || _reconnectBusy) {
      return;
    }
    _reconnectBusy = true;
    try {
      // 上一轮原生调用可能还活着（本端超时只是"我不等了"）：等它收尾再拨下一次，
      // 不并存两条腿（与 [_attemptOnce] 同一把守卫）。
      while (_inflight != null) {
        final Completer<void>? done = _inflightDone;
        if (done == null) {
          return;
        }
        await done.future;
        if (_disposed || !_reconnecting) {
          return;
        }
      }
      final PairingGateway selected = _activeGateway ?? gateway;
      final PairingRequest? request = _lastRequest;
      final SignalingPairingRequest? signaling = _lastSignaling;
      if (request == null && signaling == null) {
        _stopReconnect();
        notifyListeners();
        return;
      }
      _reconnectAttempt++;
      _reconnectIn = null;
      notifyListeners();
      final int generation = _generation;
      // 重连前把上一次的会话线程/纹理收干净（与 [_attemptLoop] 重试前同一句）：
      // 旧 renderer 不释放会让 createTexture 返回 BUSY，重连后黑屏（NYCD-451 medium）。
      await selected.disconnect();
      if (_disposed || generation != _generation || !_reconnecting) {
        return;
      }
      final Future<PairingResult> call;
      try {
        call = signaling != null
            ? selected.pairViaSignaling(signaling)
            : selected.pair(request!);
      } on Object catch (error) {
        // 同步抛错与 [_attemptOnce] 同口径：归 INTERNAL，不可重试，停止自动重连。
        if (_disposed || generation != _generation || !_reconnecting) {
          return;
        }
        _reconnectError = '重连失败：$error';
        _haltReconnect();
        notifyListeners();
        return;
      }
      _beginInflight(call);
      PairingResult result;
      try {
        result = await call.timeout(timeout);
      } on TimeoutException {
        if (_disposed || generation != _generation || !_reconnecting) {
          return;
        }
        _reconnectError = kPairingTimeoutMessage;
        _scheduleReconnect();
        // 超时只是本端这一轮不等了：原生可能稍后才建链成功。迟到的成功必须收敛为
        // 已连接并停掉倒计时，否则下一拍再拨会拿到 ALREADY_RUNNING 无限重拨。
        unawaited(call.then((PairingResult late) {
          if (_disposed || generation != _generation) {
            return;
          }
          if (late is PairingSuccess) {
            _settleConnected(late.session);
            notifyListeners();
          }
        }, onError: (Object _) {}));
        return;
      } on Object catch (error) {
        if (_disposed || generation != _generation || !_reconnecting) {
          return;
        }
        _reconnectError = '重连失败：$error';
        _haltReconnect();
        notifyListeners();
        return;
      }
      if (_disposed || generation != _generation) {
        return;
      }
      switch (result) {
        case PairingSuccess(session: final SessionSummary session):
          // 即使 _onLiveChanged 已因 CONNECTED 提前 settle（旧摘要），新摘要也必须装上：
          // 旧 textureId 已 unregister，留着会黑屏（NYCD-451 R2 medium）。
          _settleConnected(session);
          notifyListeners();
          // 重连成功但会话立即再死（进场即死）→ 与 [_attemptLoop] 同一处理，继续重连。
          if (_live?.sessionRunning == false) {
            _beginReconnect();
          }
        case PairingFailure(wire: final String wire, detail: final String? detail):
          if (!_reconnecting) {
            return;
          }
          final String reason =
              detail != null && detail.isNotEmpty ? detail : pairingErrorMessage(wire);
          _reconnectError = reason;
          final ProtocolErrorCode? code = ProtocolErrorCode.parse(wire);
          if (code != null && code.retryable) {
            _scheduleReconnect();
          } else {
            // 安全/配置类失败：停止自动重连，保留原因，等用户手动点「重新连接」。
            _haltReconnect();
            notifyListeners();
          }
        case PairingTimeout():
          if (!_reconnecting) {
            return;
          }
          _reconnectError = kPairingTimeoutMessage;
          _scheduleReconnect();
        case PairingCancelled():
          if (!_reconnecting) {
            return;
          }
          _haltReconnect();
          notifyListeners();
      }
    } finally {
      _reconnectBusy = false;
    }
  }

  /// 停止自动重连但保留 `_reconnectError`：非可重试失败/异常后，后续 live 更新
  /// 不许再把自动重连拉起来（[_beginReconnect] 会看 `_reconnectError`）。
  void _haltReconnect() {
    _reconnecting = false;
    _reconnectIn = null;
    _reconnectTimer?.cancel();
    _reconnectTimer = null;
    _reconnectTicker?.cancel();
    _reconnectTicker = null;
  }

  void _stopReconnect() {
    _reconnectTimer?.cancel();
    _reconnectTimer = null;
    _reconnectTicker?.cancel();
    _reconnectTicker = null;
    _reconnecting = false;
    _reconnectAttempt = 0;
    _reconnectIn = null;
    _reconnectError = null;
    _reconnectBusy = false;
  }

  @override
  void dispose() {
    // 不摘监听会让网关的 ValueNotifier 留着一个已销毁的 controller 回调；
    // 不收定时器会在页面销毁之后继续重试（widget 测试会直接报 pending timer）。
    _disposed = true;
    _generation++;
    _stopReconnect();
    _wakeRetry();
    _unbindLive();
    super.dispose();
  }
}
