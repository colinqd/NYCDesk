library;

import '../endpoint/endpoint_config.dart';

/// 连接串的解析与配对码规范化（桌面端这一份；Android 有一份**逐条同规则**的副本）。
///
/// 用户要记住的东西只有一串：「配对码」，或者「配对码@主机:端口」。
/// 为什么把规则放在单独一个文件、而不是散在表单里：三处输入（连接页、设置页、
/// 命令行自动连接）必须用同一套判定，否则会出现"连接页接受了、网关又拒绝"的分裂，
/// 而用户看到的是"同样的码有时能连有时不能"。
///
/// 规则（Captain 2026-12-09 定稿，四端逐条一致：C++ / Go / Kotlin / Dart）：
///   1. 规范化**只做两件事**：删掉所有 U+0020（空格）与 U+002D（连字符）；ASCII a-z 转大写。
///      其它字符一律原样保留（不做 NFKC、不动全角、不删其它空白）。
///   2. 长度：规范化后 6–64 个 **Unicode 码点**。
///   3. 拒绝：除 U+0020 外的任何空白、任何控制字符、以及 `@`（连接串的分隔符），
///      并在文案里点名那一个字符。
///   4. 生成/展示：31 字符表、8 位、展示按 4 分组加 `-`（那个 `-` 会被规则 1 吃掉）。
///
/// 向量在 `tests/fixtures/paircode_vectors.json`，四个测试（C++/Go/Kotlin/Dart）读同一份。
const int kPairCodeLength = 8;
const int kPairCodeMinLength = 6;
const int kPairCodeMaxLength = 64;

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

/// Unicode White_Space 去掉 U+0020（它已在规范化里被删掉）。
bool _isOtherWhitespace(int codePoint) {
  switch (codePoint) {
    case 0x09:
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D:
    case 0x85:
    case 0xA0:
    case 0x1680:
    case 0x2028:
    case 0x2029:
    case 0x202F:
    case 0x205F:
    case 0x3000:
      return true;
    default:
      return codePoint >= 0x2000 && codePoint <= 0x200A;
  }
}

/// C0 控制字符、DEL、C1 控制字符。
bool _isControl(int codePoint) =>
    codePoint < 0x20 || (codePoint >= 0x7F && codePoint <= 0x9F);

String _codePointName(int codePoint) =>
    'U+${codePoint.toRadixString(16).toUpperCase().padLeft(4, '0')}';

/// 规范化配对码；不合法时抛 [ConnectInputError]（文案点名出问题的那个字符）。
String normalizePairCode(String raw) {
  final StringBuffer buffer = StringBuffer();
  for (final int codePoint in raw.runes) {
    if (codePoint == 0x20 || codePoint == 0x2D) {
      continue; // 空格与连字符：抄写容错，不是码的一部分
    }
    buffer.writeCharCode(
        codePoint >= 0x61 && codePoint <= 0x7A ? codePoint - 0x20 : codePoint);
  }
  final String compact = buffer.toString();
  // 空输入走**长度**那一条（"至少 6 位（当前 0 位）"），不单开一句"不能为空"：
  // 四端对同一个输入必须给同一句话，否则「码是空的」与「码太短」在不同端会被分到不同处置。
  final int length = compact.runes.length;
  if (length < kPairCodeMinLength) {
    throw ConnectInputError('配对码至少 $kPairCodeMinLength 位（当前 $length 位）');
  }
  if (length > kPairCodeMaxLength) {
    throw ConnectInputError('配对码最多 $kPairCodeMaxLength 位（当前 $length 位）');
  }
  for (final int codePoint in compact.runes) {
    if (codePoint == 0x40) {
      throw ConnectInputError('配对码不能包含 @（连接串用它分隔码与地址）');
    }
    if (_isOtherWhitespace(codePoint)) {
      throw ConnectInputError('配对码不能包含空白字符 ${_codePointName(codePoint)}');
    }
    if (_isControl(codePoint)) {
      throw ConnectInputError('配对码不能包含控制字符 ${_codePointName(codePoint)}');
    }
  }
  return compact;
}

/// 配对码是否合法（= [normalizePairCode] 不抛错）。
///
/// 唯一判据：设置反序列化、`hasPairCode`、日志遮罩与界面文案都走这一份，
/// 不许再各自写 `^[0-9]{6}$` 之类的第二套规则——那正是「界面按示例保存成功、
/// 监听按钮却永久变灰、重启后码被静默丢掉」的根因（NYCD-354 D-01）。
bool isValidPairCode(String raw) {
  try {
    normalizePairCode(raw);
    return true;
  } on ConnectInputError {
    return false;
  }
}

/// 展示用的分组形态：8 位按 4-4 分组（`A1B2-C3D4`），其它长度原样。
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
