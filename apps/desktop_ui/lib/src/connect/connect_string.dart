library;

import '../endpoint/endpoint_config.dart';

/// 连接串的解析与配对码规范化（桌面端这一份；Android 有一份**逐条同规则**的副本）。
///
/// 用户要记住的东西只有一串：「配对码」，或者「配对码@主机:端口」。
/// 为什么把规则放在单独一个文件、而不是散在表单里：三处输入（连接页、设置页、
/// 命令行自动连接）必须用同一套判定，否则会出现"连接页接受了、网关又拒绝"的分裂，
/// 而用户看到的是"同样的码有时能连有时不能"。
///
/// 规范化口径（与 Android 端逐条一致，测试向量也同一组）：
///   * 大小写不敏感 → 统一大写；
///   * 忽略空白与 `-`（`ABCD-1234`、`ABCD 1234`、`abcd1234` 三者等价）；
///   * 只接受 8 位字母数字，或**旧式** 6 位纯数字（迁移期不断老用户）。
/// 为什么 8 位不限制成"去掉易混字符"的子集：服务端生成用子集，但**输入**若也按子集拒，
/// 既有的、别的工具生成的码就会输不进去；输入放宽不降低熵（熵在生成那一侧）。
const int kPairCodeLength = 8;

/// 旧式纯数字码长度（迁移期继续接受）。
const int kLegacyPairCodeLength = 6;

/// 输入错误。文案直接给用户看，所以每条都要说清"是什么 / 该是什么"。
class ConnectInputError implements Exception {
  ConnectInputError(this.message);

  final String message;

  @override
  String toString() => message;
}

/// 一次输入的解析结果。`host`/`port` 为 null = 用当前选中的服务器。
class ConnectInput {
  const ConnectInput({required this.code, this.host, this.port});

  /// 规范化后的配对码（大写、无分隔符）。
  final String code;
  final String? host;
  final int? port;

  /// 串里带的服务器；null = 没带。
  String? get server => host == null ? null : '$host:$port';

  @override
  String toString() => server == null ? code : '$code@$server';
}

final RegExp _separators = RegExp(r'[\s\-]');
final RegExp _digits = RegExp(r'^[0-9]+$');

/// 规范化配对码；不合法时抛 [ConnectInputError]。
String normalizePairCode(String raw) {
  final String compact = raw.replaceAll(_separators, '').toUpperCase();
  if (compact.isEmpty) {
    throw ConnectInputError('配对码不能为空');
  }
  final String? bad = RegExp('[^0-9A-Z]').firstMatch(compact)?.group(0);
  if (bad != null) {
    throw ConnectInputError('配对码含非法字符「$bad」：只能是数字与英文字母');
  }
  final bool legacy = compact.length == kLegacyPairCodeLength && _digits.hasMatch(compact);
  if (!legacy && compact.length != kPairCodeLength) {
    throw ConnectInputError(
        '配对码应为 $kPairCodeLength 位字母数字（如 A1B2-C3D4），旧式 $kLegacyPairCodeLength 位数字码也接受；'
        '当前 ${compact.length} 位');
  }
  return compact;
}

/// 展示用的分组形态：8 位按 4-4 分组（`A1B2-C3D4`），旧式 6 位原样。
String formatPairCode(String code) => code.length == kPairCodeLength
    ? '${code.substring(0, 4)}-${code.substring(4)}'
    : code;

/// 解析「配对码」或「配对码@主机:端口」。
ConnectInput parseConnectInput(String raw) {
  final String text = raw.trim();
  if (text.isEmpty) {
    throw ConnectInputError('请输入配对码，或「配对码@主机:端口」');
  }
  // 取**最后一个** @：主机名里不可能有 @，而前半段是码、后半段是地址，这样 `a@b@h:1`
  // 也会把 `a@b` 判成非法码，而不是悄悄接受一个奇怪的地址。
  final int at = text.lastIndexOf('@');
  if (at < 0) {
    return ConnectInput(code: normalizePairCode(text));
  }
  final String codePart = text.substring(0, at).trim();
  if (codePart.isEmpty) {
    throw ConnectInputError('「@」前面缺少配对码');
  }
  final (String host, int port) = parseServerAddress(text.substring(at + 1));
  return ConnectInput(code: normalizePairCode(codePart), host: host, port: port);
}

/// 解析「主机:端口」。单独暴露，是因为"添加服务器"那条入口只填地址、不带码。
///
/// 端口**必须有**：缺省一个魔数会让"连到了别处"看起来像"对端没起来"。
(String, int) parseServerAddress(String raw) {
  final String text = raw.trim();
  if (text.isEmpty) {
    throw ConnectInputError('「@」后面缺少服务器地址（主机:端口）');
  }
  if (text.contains('://')) {
    throw ConnectInputError('服务器地址不要带 http:// 或 https://，只写「主机:端口」');
  }
  if (text.startsWith('[')) {
    // endpoint 层的 host 校验不接受带冒号的字面量，这里提前说清楚，而不是让它报"含非法字符"。
    throw ConnectInputError('暂不支持 IPv6 字面量：请用 IPv4 或主机名');
  }
  final int colon = text.lastIndexOf(':');
  if (colon < 0) {
    throw ConnectInputError('服务器地址要带端口，例如 example.com:9443');
  }
  final String host = text.substring(0, colon).trim();
  final String portText = text.substring(colon + 1).trim();
  final int? port = int.tryParse(portText);
  if (port == null) {
    throw ConnectInputError('端口「$portText」不是数字');
  }
  try {
    // 复用端点层的判定：host/port 的合法形状只该有一份定义。
    validateEndpoint(EndpointSpec(host: host, port: port));
  } on EndpointConfigException catch (error) {
    throw ConnectInputError('服务器地址不合法：${error.message}');
  }
  return (host, port);
}
