import 'dart:async';

import 'package:flutter/foundation.dart';

import '../../native/desktop_native.dart';
import '../connect/connect_string.dart';
import 'pairing_gateway.dart';

/// 连接页状态机（任务卡口径）：idle → connecting → connected / failed。
/// 失败原因分 wire 错误码与超时两种，供 UI 选择文案。
enum PairingPhase { idle, connecting, connected, failed }

/// 失败原因；只有 [PairingPhase.failed] 时有意义。
enum PairingFailureKind { none, wire, timeout }

/// 连接/配对表单控制器。只依赖 [PairingGateway]，不碰 FFI/网络。
class PairingController extends ChangeNotifier {
  PairingController({
    required this.gateway,
    this.timeout = const Duration(seconds: 15),
    String host = '',
    String port = '3389',
    String code = '',
  })  : _host = host,
        _port = port,
        _code = code;

  final PairingGateway gateway;
  final Duration timeout;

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
  /// 必须强制 6 位数字（防误触发起必然失败的空码连接），两者语义冲突。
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

  /// 会话页的实时状态；null 表示没有（预览/测试网关）。
  SessionLiveState? get live => _live;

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

  void updateHost(String value) {
    _host = value;
    _hostError = null;
    notifyListeners();
  }

  void updatePort(String value) {
    _port = value;
    _portError = null;
    notifyListeners();
  }

  /// 端点解析结果变化时同步**会话身份**：`PairingRequest` 必须带着它去拨号，
  /// 否则会话通道会以"没有身份"为由**拒绝连接**（2026-12-01 起不再退回明文）。
  void updateSessionPins(List<String> pins, String? sourceLabel) {
    _sessionPins = List<String>.unmodifiable(pins);
    _sessionPinSourceLabel = sourceLabel;
    notifyListeners();
  }

  void updateCode(String value) {
    _code = value;
    _codeError = null;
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
    return _run(gateway, signaling: _lastSignaling);
  }

  void _bindLive(PairingGateway source) {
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
    notifyListeners();
  }

  void cancel() {
    if (!busy) {
      return;
    }
    _generation++;
    _phase = PairingPhase.idle;
    _failureKind = PairingFailureKind.none;
    _unbindLive();
    unawaited(_activeGateway?.disconnect() ?? Future<void>.value());
    notifyListeners();
  }

  void disconnect() {
    _generation++;
    _unbindLive();
    _session = null;
    _errorWire = null;
    _failurePeerPin = null;
    _failureKind = PairingFailureKind.none;
    _phase = PairingPhase.idle;
    unawaited(gateway.disconnect());
    notifyListeners();
  }

  Future<void> _run(PairingGateway selected, {SignalingPairingRequest? signaling}) async {
    if (busy) {
      return;
    }
    _errorWire = null;
    _errorDetail = null;
    _failurePeerPin = null;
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
    _errorWire = null;
    notifyListeners();

    final PairingRequest request = PairingRequest(
      host: _host.trim(),
      port: int.tryParse(_port.trim()) ?? 0,
      // 规范化后的码：`abcd-1234` 与 `ABCD 1234` 发给对端的是同一个 `ABCD1234`。
      code: code,
      sessionPins: _sessionPins,
      sessionPinSourceLabel: _sessionPinSourceLabel,
    );
    PairingResult result;
    try {
      result = signaling == null
          ? await selected.pair(request).timeout(timeout)
          : await selected.pairViaSignaling(signaling).timeout(timeout);
    } on TimeoutException {
      result = const PairingTimeout();
    }
    if (generation != _generation) {
      return; // 已取消或被新请求取代，迟到结果必须丢弃。
    }
    switch (result) {
      case PairingSuccess(session: final SessionSummary session):
        _session = session;
        _phase = PairingPhase.connected;
        _failureKind = PairingFailureKind.none;
        _bindLive(selected);
      case PairingFailure(
          wire: final String wire,
          peerPin: final String? peerPin,
          detail: final String? detail
        ):
        _errorWire = wire;
        _failurePeerPin = peerPin;
        _errorDetail = detail;
        _phase = PairingPhase.failed;
        _failureKind = PairingFailureKind.wire;
      case PairingTimeout():
        _unbindLive();
        _phase = PairingPhase.failed;
        _failureKind = PairingFailureKind.timeout;
        // 原生会话线程仍可能在跑；释放纹理并请求断开，避免超时后残留资源。
        unawaited(selected.disconnect());
      case PairingCancelled():
        _phase = PairingPhase.idle;
        _failureKind = PairingFailureKind.none;
    }
    notifyListeners();
  }

  @override
  void dispose() {
    // 不摘监听会让网关的 ValueNotifier 留着一个已销毁的 controller 回调。
    _unbindLive();
    super.dispose();
  }
}
