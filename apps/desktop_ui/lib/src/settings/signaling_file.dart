// 信令地址与 CA pin 的运行时来源：产物目录里的 `signaling.json`。
//
// 为什么不写进源码常量：这个文件随发布包生成（换服务器就换文件），写进代码就等于
// 把生产地址与证书 pin 硬编码进仓库——既过不了 trustpin 门禁，也让"换一台服务器"
// 需要重新发版。界面上的高级设置仍然可以手填覆盖，但默认值必须来自这里。

import 'dart:convert';
import 'dart:io';

/// 解析出来的信令端点。
class SignalingConfig {
  const SignalingConfig({required this.host, required this.port, required this.caPin});

  final String host;
  final int port;

  /// 信令服务**证书**的 SPKI pin（不是会话 pin）：决定"连到的服务端是不是它"。
  final String caPin;

  String get address => '$host:$port';

  /// 从 `{"addr": "<host>:<port>", "ca_pin": "<64 hex>"}` 解析。
  ///
  /// 返回 null + 原因，而不是抛异常：文件坏了要能在界面上说清哪一项不对，
  /// 静默降级成"没配置信令"会让用户以为被控端在线、实际根本没注册。
  static (SignalingConfig?, String?) parse(Object? raw) {
    if (raw is! Map<String, Object?>) {
      return (null, 'signaling.json 不是一个 JSON 对象');
    }
    final Object? addr = raw['addr'];
    final Object? pin = raw['ca_pin'];
    if (addr is! String || addr.trim().isEmpty) {
      return (null, 'signaling.json 缺 addr（"<host>:<port>"）');
    }
    final int separator = addr.lastIndexOf(':');
    if (separator <= 0 || separator == addr.length - 1) {
      return (null, 'signaling.json 的 addr 不是 "<host>:<port>"：$addr');
    }
    final String host = addr.substring(0, separator).trim();
    final int? port = int.tryParse(addr.substring(separator + 1).trim());
    if (host.isEmpty || port == null || port <= 0 || port > 65535) {
      return (null, 'signaling.json 的 addr 不是 "<host>:<port>"：$addr');
    }
    if (pin is! String || !RegExp(r'^[0-9a-fA-F]{64}$').hasMatch(pin.trim())) {
      return (null, 'signaling.json 的 ca_pin 必须是 64 位十六进制（服务端证书 SPKI 的 SHA-256）');
    }
    return (SignalingConfig(host: host, port: port, caPin: pin.trim().toLowerCase()), null);
  }
}

/// 一次读取的结果：要么拿到端点，要么拿到"为什么没有"。
///
/// [appDirectory] 始终有值：界面上的「打开目录」按钮就是拿它定位的，
/// 即便文件不存在也要能把用户带到该放文件的地方。
class SignalingFileResult {
  const SignalingFileResult({
    required this.path,
    required this.appDirectory,
    this.config,
    this.error,
  });

  final String path;
  final String appDirectory;
  final SignalingConfig? config;

  /// 非 null 表示不可用：文件缺失、JSON 坏了、字段不合法。原文给人看。
  final String? error;

  bool get available => config != null;
}

/// 产物目录里的文件名（与 `signaling.json.example` 同目录）。
const String kSignalingFileName = 'signaling.json';

/// 读 [appDirectory] 下的 `signaling.json`。
SignalingFileResult loadSignalingFile(
  String appDirectory, {
  String? Function(String path)? readFile,
}) {
  final String separator = Platform.pathSeparator;
  // exe 同目录优先，其次上一级（打包布局把 GUI 放进子目录时，signaling.json 在包根）。
  final String path = '$appDirectory$separator$kSignalingFileName';
  final String? Function(String) read =
      readFile ?? (String target) => File(target).existsSync() ? File(target).readAsStringSync() : null;
  String? text = read(path);
  String effectivePath = path;
  if (text == null) {
    final String parentPath = '${Directory(appDirectory).parent.path}$separator$kSignalingFileName';
    text = read(parentPath);
    if (text != null) {
      effectivePath = parentPath;
    }
  }
  if (text == null) {
    return SignalingFileResult(
      path: path,
      appDirectory: appDirectory,
      error: '未配置信令（缺 $kSignalingFileName）',
    );
  }
  Object? decoded;
  try {
    decoded = jsonDecode(text);
  } on FormatException catch (error) {
    return SignalingFileResult(
      path: effectivePath,
      appDirectory: appDirectory,
      error: 'signaling.json 不是合法 JSON：${error.message}',
    );
  }
  final (SignalingConfig?, String?) parsed =
      SignalingConfig.parse(decoded is Map<String, Object?> ? decoded : null);
  return SignalingFileResult(
    path: effectivePath,
    appDirectory: appDirectory,
    config: parsed.$1,
    error: parsed.$2,
  );
}
