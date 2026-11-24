import 'dart:async';

import 'package:flutter/foundation.dart';

import 'pairing_gateway.dart';

/// 连接页的 UI 交互状态，不是 native 会话状态机（P2-A3 规则）。
enum PairingPhase { idle, connecting, error, timeout, connected }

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
  PairingPhase _phase = PairingPhase.idle;
  SessionSummary? _session;
  String? _errorWire;
  String? _hostError;
  String? _portError;
  String? _codeError;
  int _generation = 0;

  String get host => _host;
  String get port => _port;
  String get code => _code;
  PairingPhase get phase => _phase;
  SessionSummary? get session => _session;
  String? get errorWire => _errorWire;
  String? get hostError => _hostError;
  String? get portError => _portError;
  String? get codeError => _codeError;
  bool get busy => _phase == PairingPhase.connecting;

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

  static String? validateCode(String value) {
    final String text = value.trim();
    if (text.isEmpty) {
      return '请输入 6 位配对码';
    }
    if (!RegExp(r'^\d{6}$').hasMatch(text)) {
      return '配对码必须是 6 位数字';
    }
    return null;
  }

  Future<void> submit() => _run(gateway);

  /// 界面预览：用模拟网关走同一套校验与流程，不建立真实连接。
  Future<void> preview() => _run(const DemoPairingGateway());

  Future<void> retry() {
    _errorWire = null;
    return _run(gateway);
  }

  void cancel() {
    if (!busy) {
      return;
    }
    _generation++;
    _phase = PairingPhase.idle;
    notifyListeners();
  }

  void disconnect() {
    _generation++;
    _session = null;
    _errorWire = null;
    _phase = PairingPhase.idle;
    notifyListeners();
  }

  Future<void> _run(PairingGateway selected) async {
    if (busy) {
      return;
    }
    _errorWire = null;
    _hostError = validateHost(_host);
    _portError = validatePort(_port);
    _codeError = validateCode(_code);
    if (_hostError != null || _portError != null || _codeError != null) {
      _phase = PairingPhase.idle;
      notifyListeners();
      return;
    }
    final int generation = ++_generation;
    _phase = PairingPhase.connecting;
    notifyListeners();

    final PairingRequest request = PairingRequest(
      host: _host.trim(),
      port: int.parse(_port.trim()),
      code: _code.trim(),
    );
    PairingResult result;
    try {
      result = await selected.pair(request).timeout(timeout);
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
      case PairingFailure(wire: final String wire):
        _errorWire = wire;
        _phase = PairingPhase.error;
      case PairingTimeout():
        _phase = PairingPhase.timeout;
      case PairingCancelled():
        _phase = PairingPhase.idle;
    }
    notifyListeners();
  }
}
