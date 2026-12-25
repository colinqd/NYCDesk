// 签名 manifest 的验签与取值（桌面端）。
//
// 契约在 docs/pin-manifest.md；参考实现在 server/signaling/internal/pinmanifest。
// 这里的判定必须与它**逐条一致**：分类不同，运维看到的处置动作就会不同。
//
// 与 Android 端的差别只有一处，但要说清：Dart 标准库没有 ECDSA，也没有 SHA-256 之外的哈希，
// 所以「验签数学」走 FFI 到原生（ABI v1.11 的 `nycdesk_verify_ecdsa_p256`，CNG 实现），
// 「选公钥 / 作废 / 时间窗 / 回滚」全在本文件。这条边界让原生层只做数学与编码规则。
//
// 老 DLL 没有这条导出时，[EcdsaVerifier] 返回 null，调用方必须按「本机无法验签」处理
// （= 当作没有可用 manifest），**绝不能**把"符号缺失"当成"验签通过"。

import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart' as crypto;

import '../endpoint/endpoint_config.dart';

/// 域分隔前缀（契约 §2）：没有它，同一把密钥为别的用途签的报文可能被当成 manifest 重放。
const String _domain = 'NYCDESK-PIN-MANIFEST-v1\u0000';

/// 内置验签公钥上限，与 Go 的 `pinmanifest.MaxKeys = 4` 同一思路。
const int kMaxManifestKeys = 4;

/// 上次已验证副本的文件名（与 manifest 同目录，契约 §8.4）。
const String kLastGoodFileName = 'endpoint.last-good.json';

/// 拒绝原因。**分类必须与 Go/Kotlin 逐条一致**：三者在运维眼里都是"连不上"，处置却不同。
enum ManifestFailure {
  malformed('manifest 结构非法'),
  unsigned('manifest 没有签名'),
  unknownKey('signing_key_id 不在内置公钥表里'),
  keyRevoked('signing_key_id 已作废'),
  badSignature('签名校验失败'),
  window('manifest 不在有效时间窗口内'),
  rollback('manifest 版本低于已接受的最低版本'),
  noVerifiedManifest('没有任何一份通过验签的 manifest'),
  noKeyring('本构建没有内置 manifest 验签公钥'),
  verifierUnavailable('本机无法验签（原生 DLL 缺少验签原语）');

  const ManifestFailure(this.label);

  final String label;
}

/// 验签失败。[detail] 给人看，[failure] 给处置逻辑用。
class ManifestTrustException implements Exception {
  ManifestTrustException(this.failure, this.detail);

  final ManifestFailure failure;
  final String detail;

  @override
  String toString() => '${failure.label}：$detail';
}

/// 一把内置验签公钥：`key_id → P-256 SPKI DER`。
class ManifestKey {
  ManifestKey(this.keyId, this.spki)
      : assert(kKeyIdPattern.hasMatch(keyId)),
        assert(spki.length == 91, 'P-256 SPKI 必须是 91 字节');

  final String keyId;
  final Uint8List spki;
}

final RegExp kKeyIdPattern = RegExp(r'^[a-z0-9][a-z0-9._-]{0,63}$');

/// 内置公钥表 + 作废表（契约 §3、§4）。
class ManifestKeySet {
  ManifestKeySet(List<ManifestKey> keys, [Map<String, int>? revokedFrom])
      : _keys = {for (final ManifestKey key in keys) key.keyId: key},
        _revokedFrom = Map<String, int>.unmodifiable(revokedFrom ?? <String, int>{}) {
    if (keys.length > kMaxManifestKeys) {
      throw ManifestTrustException(
          ManifestFailure.malformed, '内置公钥最多 $kMaxManifestKeys 把，实际 ${keys.length} 把');
    }
    if (_keys.length != keys.length) {
      throw ManifestTrustException(ManifestFailure.malformed, 'key_id 重复：说不清到底是哪把钥匙');
    }
  }

  final Map<String, ManifestKey> _keys;
  final Map<String, int> _revokedFrom;

  /// 按 key_id **精确**匹配（不做大小写折叠、不做前缀匹配：宽松匹配是伪造的入口）。
  ManifestKey? lookup(String keyId) => _keys[keyId];

  int? revokedAt(String keyId) => _revokedFrom[keyId];

  int get length => _keys.length;
}

/// 验签通过的 manifest。
class VerifiedManifest {
  VerifiedManifest(this.document, this.keyId);

  final EndpointDocument document;
  final String keyId;

  EndpointSpec get endpoint => document.endpoints.first;
  int get version => document.version;
}

/// 信任值来源（与 Go `manifesttrust.Source`、Kotlin `ManifestTrust.Source` 同名同义）。
enum TrustSource {
  candidate('运维下发'),
  lastGood('上次已验证副本'),
  bundled('随包内置'),
  devTrust('开发信任值');

  const TrustSource(this.label);

  final String label;
}

/// 一次成功取值。
class ResolvedTrust {
  ResolvedTrust(this.verified, this.source, this.rejected, {this.persistWarning});

  final VerifiedManifest verified;
  final TrustSource source;

  /// 候选被拒但回退成功的原因；null = 候选直接通过。**必须**打进日志。
  final ManifestTrustException? rejected;

  /// 候选验签通过但写 last-good 副本失败的原因；null = 写盘成功或没有副本路径。
  /// 写盘失败不影响本次取值（仍用候选），但下一次没有回退源，必须让界面/日志看见。
  final String? persistWarning;

  List<String> get pins => verified.endpoint.pins;
  List<String> get sessionPins => verified.endpoint.sessionPins;

  /// 界面上一句话：来源 + 命中的 key_id + 条数（pin 值本身不上界面）。
  String get label {
    final StringBuffer buffer = StringBuffer('身份来源：${source.label}');
    if (verified.keyId.isNotEmpty) {
      buffer.write(' · key_id=${verified.keyId}');
    }
    buffer.write(' · 版本=${verified.version} · pin=${pins.length} 条');
    return buffer.toString();
  }
}

/// 验签原语。`null` 表示本机没有可用的验签能力（老 DLL）。
///
/// 为什么不把"有没有能力"做成 bool：那样每个调用点都要先查一次再调用，
/// 查与调之间还能被改；返回三态（通过 / 不通过 / 不可用）让"不可用"无法被误读成"通过"。
abstract class EcdsaVerifier {
  bool? verify(Uint8List signatureDer, Uint8List digest32, Uint8List publicKeySpki);
}

/// 取值输入（三端同名同义）。
class TrustOptions {
  const TrustOptions({
    required this.manifestPath,
    required this.storePath,
    required this.keys,
    required this.verifier,
    this.bundled,
    this.devTrust = false,
    this.devDocument,
  });

  /// 运维下发的 manifest；null 表示这一层不存在。
  final String? manifestPath;

  /// 上次已验证副本；null 表示不持久化。
  final String? storePath;

  final ManifestKeySet keys;
  final EcdsaVerifier verifier;

  /// 随包内置 manifest；null 表示本构建没有内置 manifest。
  final String? bundled;

  /// 显式开发模式（只有开发构建里可能为 true，见 dev_trust.dart）。
  final bool devTrust;

  /// 开发信任值文档（未签名）。
  final String? devDocument;
}

/// 按契约取一份可信的 manifest。
///
/// 规则（每条都有验收反例）：
///  1. 候选存在 → 必须验签通过；失败时先试「上次已验证副本」。
///  2. 「候选与副本都不存在」且显式开了 devTrust → 用开发信任值。**与有没有随包内置
///     manifest 无关**：三端现在都带 asset，把 devtrust 绑在 `bundled == null` 上等于
///     让它在带 asset 的构建里永远不可达（2026-12-19 人审 F1）。生产构建里 devTrust 是
///     编译期 false（dev_trust.dart），这条路径不可达。
///  3. 没有 devtrust 时用随包内置 manifest（验签失败则失败）。
///  4. 其余情况失败，错误里带上三处原因。
ResolvedTrust resolveTrust(DateTime now, TrustOptions options) {
  if (options.keys.length == 0) {
    // 没有验签公钥 = 本构建**验不了**候选、副本、内置中的任何一份。
    // devtrust 的存在理由就是「用内嵌开发身份，不依赖系统 keyring」，所以这条分支
    // 必须排在 keyring 闸门之前（COL-78：排在后面时它在桌面构建里永远不可达，
    // 结果是只能明文会话，与阶段 0-1「默认拒绝明文」的口径冲突）。
    final ResolvedTrust? dev = _devTrustValue(options, null);
    if (dev != null) {
      return dev;
    }
    throw ManifestTrustException(
        ManifestFailure.noKeyring, '本构建没有内置 manifest 验签公钥（生产构建需随版本填入）');
  }
  final String? candidate = _readCandidate(options.manifestPath);
  final VerifiedManifest? lastGood = _readLastGood(options, now);
  ManifestTrustException? rejected;

  if (candidate != null) {
    try {
      final VerifiedManifest verified = verifyManifest(candidate, options.keys, options.verifier, now);
      final int floor = lastGood?.version ?? 0;
      if (verified.version < floor) {
        // 降级重放：签名有效但内容更旧。没有这道闸，作废表就形同虚设。
        rejected = ManifestTrustException(
            ManifestFailure.rollback, '候选 version=${verified.version} < 已接受 $floor');
      } else {
        final String? persistWarning = _persist(options.storePath, candidate);
        return ResolvedTrust(verified, TrustSource.candidate, null,
            persistWarning: persistWarning);
      }
    } on ManifestTrustException catch (error) {
      rejected = error;
    }
  } else {
    rejected = ManifestTrustException(ManifestFailure.unsigned, '没有候选 manifest');
  }

  if (lastGood != null) {
    return ResolvedTrust(lastGood, TrustSource.lastGood, rejected);
  }

  // 开发信任值排在随包 manifest **之前**，且不再要求 `bundled == null`：
  // 带 asset 的构建（三端都是）否则永远走不到 devtrust，开发机的显式覆盖成了死代码。
  // 判据仍是「候选与副本都不存在」——验签失败/降级重放是安全失败，不是开发场景。
  final String? storePath = options.storePath;
  final bool devAllowed = options.devTrust &&
      candidate == null &&
      (storePath == null || !File(storePath).existsSync());
  if (devAllowed) {
    final ResolvedTrust? dev = _devTrustValue(options, rejected);
    if (dev != null) {
      return dev;
    }
  }

  final String? bundled = options.bundled;
  if (bundled != null) {
    try {
      final VerifiedManifest verified = verifyManifest(bundled, options.keys, options.verifier, now);
      return ResolvedTrust(verified, TrustSource.bundled, rejected);
    } on ManifestTrustException catch (error) {
      final String previous = rejected.toString();
      rejected = ManifestTrustException(ManifestFailure.noVerifiedManifest,
          '$previous；随包内置 manifest：${error.toString()}');
    }
  }
  throw ManifestTrustException(
    ManifestFailure.noVerifiedManifest,
    '候选：${rejected.toString()}；副本：${_lastGoodProblem(options)}；内置：'
    '${options.bundled == null ? '没有随包内置的 manifest' : '见上'}',
  );
}

/// 取开发信任值；不可用（没请求 / 没有文档）时返回 null。
///
/// 两处调用：空 keyring 的早退（[resolveTrust] 开头）与"什么都验不过"的兜底。
/// **只写一份**：这两处的解析与失败分类必须完全一致，各写一份迟早一边改一边漏。
ResolvedTrust? _devTrustValue(TrustOptions options, ManifestTrustException? rejected) {
  if (!options.devTrust) {
    return null;
  }
  final String? document = options.devDocument;
  if (document == null) {
    throw ManifestTrustException(ManifestFailure.malformed, '开发信任值为空');
  }
  final EndpointDocument parsed;
  try {
    parsed = parseEndpointDocument(document);
  } on EndpointConfigException catch (error) {
    throw ManifestTrustException(ManifestFailure.malformed, '开发信任值解析失败：${error.message}');
  }
  return ResolvedTrust(VerifiedManifest(parsed, ''), TrustSource.devTrust, rejected);
}

/// 对一段 manifest 字节验签（契约 §6 的顺序：结构 → 签名 → 时间）。
VerifiedManifest verifyManifest(
    String text, ManifestKeySet keys, EcdsaVerifier verifier, DateTime now) {
  final Object? raw = parseStrictJson(text);
  if (raw is! Map<String, Object?>) {
    throw ManifestTrustException(ManifestFailure.malformed, 'manifest 根节点必须是 JSON 对象');
  }
  _requireFields(raw, _manifestFields, 'manifest 顶层');
  final Object? endpoints = raw['endpoints'];
  if (endpoints is List<Object?>) {
    for (int index = 0; index < endpoints.length; index++) {
      final Object? item = endpoints[index];
      if (item is Map<String, Object?>) {
        _requireFields(item, _endpointFields, 'endpoints[$index]');
      }
    }
  }
  final Object? keyIdRaw = raw['signing_key_id'];
  final Object? signatureRaw = raw['signature'];
  if (keyIdRaw is! String || keyIdRaw.isEmpty || signatureRaw is! String || signatureRaw.isEmpty) {
    throw ManifestTrustException(
        ManifestFailure.unsigned, '需要 signing_key_id 与 signature 两个字段都非空');
  }
  final EndpointDocument document;
  try {
    document = parseEndpointDocument(text);
  } on EndpointConfigException catch (error) {
    throw ManifestTrustException(ManifestFailure.malformed, error.message);
  }
  _rejectFractionalSeconds(raw);
  final String keyId = document.signingKeyId!;
  final String signatureHex = document.signature!;
  final Uint8List scope = canonicalBytes(document, keyId);
  final ManifestKey? key = keys.lookup(keyId);
  if (key == null) {
    throw ManifestTrustException(ManifestFailure.unknownKey, '"$keyId"');
  }
  final int? revokedFrom = keys.revokedAt(keyId);
  if (revokedFrom != null && document.version >= revokedFrom) {
    throw ManifestTrustException(ManifestFailure.keyRevoked,
        '$keyId 自内容版本 $revokedFrom 起作废，本 manifest version=${document.version}');
  }
  final Uint8List signature = hexToBytes(signatureHex) ??
      (throw ManifestTrustException(ManifestFailure.badSignature, '签名不是 hex'));
  // SHA-256 用 Dart 官方 `crypto` 包（纯 Dart，只有哈希，没有椭圆曲线）：
  // 契约禁止的是「新增第三方加密库来做签名/验签数学」，那条数学在原生 CNG 里。
  final Uint8List digest = Uint8List.fromList(crypto.sha256.convert(scope).bytes);
  final bool? verdict = verifier.verify(signature, digest, key.spki);
  if (verdict == null) {
    throw ManifestTrustException(ManifestFailure.verifierUnavailable, '原生 DLL 缺少验签原语');
  }
  if (!verdict) {
    throw ManifestTrustException(ManifestFailure.badSignature, 'ECDSA 校验不通过（或高 S / DER 非法）');
  }
  final DateTime utc = now.toUtc();
  final DateTime? from = document.validFrom;
  if (from != null && utc.isBefore(from)) {
    throw ManifestTrustException(ManifestFailure.window,
        '尚未生效（valid_from=${_isoSeconds(from)}）');
  }
  if (!utc.isBefore(document.validUntil)) {
    throw ManifestTrustException(ManifestFailure.window,
        '已过期（valid_until=${_isoSeconds(document.validUntil)}）');
  }
  return VerifiedManifest(document, keyIdRaw);
}

// ---------------------------------------------------------------------------
// 规范化（契约 §2.1 的七条规则，三端必须逐字节一致）
// ---------------------------------------------------------------------------

/// 规范化字节 = 域前缀 || 按字段表顺序拼出的紧凑 JSON。
///
/// 顺序是字面量而不是排序代码：契约把顺序写死成一张表，三端照表写就不会因为
/// 「各自的排序实现差一个规则」而验签失败。
Uint8List canonicalBytes(EndpointDocument document, String keyId) {
  final StringBuffer out = StringBuffer()
    ..write('{"endpoints":[');
  for (int index = 0; index < document.endpoints.length; index++) {
    final EndpointSpec endpoint = document.endpoints[index];
    if (index > 0) {
      out.write(',');
    }
    out.write('{"host":');
    _writeString(out, endpoint.host.toLowerCase());
    out.write(',"pins":[');
    for (int pinIndex = 0; pinIndex < endpoint.pins.length; pinIndex++) {
      if (pinIndex > 0) {
        out.write(',');
      }
      _writeString(out, endpoint.pins[pinIndex]);
    }
    out.write('],"port":${endpoint.port}');
    // session_pins 在信任判定里，必须在签名范围内（否则能在签名之外替换会话身份）。
    // 缺省与空数组规范化成同一段字节：两者语义都是"会话身份未配置"。
    if (endpoint.sessionPins.isNotEmpty) {
      out.write(',"session_pins":[');
      for (int pinIndex = 0; pinIndex < endpoint.sessionPins.length; pinIndex++) {
        if (pinIndex > 0) {
          out.write(',');
        }
        _writeString(out, endpoint.sessionPins[pinIndex]);
      }
      out.write(']');
    }
    out.write('}');
  }
  out.write('],"schema":$kEndpointSchema');
  out.write(',"signing_key_id":');
  _writeString(out, keyId);
  final DateTime? from = document.validFrom;
  if (from != null) {
    out.write(',"valid_from":"${_isoSeconds(from)}"');
  }
  out.write(',"valid_until":"${_isoSeconds(document.validUntil)}"');
  out.write(',"version":${document.version}}');
  return Uint8List.fromList(utf8.encode('$_domain$out'));
}

/// 最小转义：只有 `"` `\` 与控制字符需要转义，其余原样输出 UTF-8（契约 §2.1 规则 3）。
void _writeString(StringBuffer out, String text) {
  out.write('"');
  for (final int rune in text.runes) {
    if (rune == 0x22) {
      out.write(r'\"');
    } else if (rune == 0x5C) {
      out.write(r'\\');
    } else if (rune < 0x20) {
      out.write('\\u00${rune.toRadixString(16).padLeft(2, '0')}');
    } else {
      out.write(String.fromCharCode(rune));
    }
  }
  out.write('"');
}

/// 规范化后的时间写法：UTC、秒精度（契约 §2.1 规则 6）。
String _isoSeconds(DateTime value) {
  final DateTime utc = value.toUtc();
  String two(int part) => part.toString().padLeft(2, '0');
  return '${utc.year.toString().padLeft(4, '0')}-${two(utc.month)}-${two(utc.day)}'
      'T${two(utc.hour)}:${two(utc.minute)}:${two(utc.second)}Z';
}

// ---------------------------------------------------------------------------
// 结构细节
// ---------------------------------------------------------------------------

const Set<String> _manifestFields = <String>{
  'schema',
  'version',
  'endpoints',
  'valid_from',
  'valid_until',
  'signing_key_id',
  'signature',
};
const Set<String> _endpointFields = <String>{'host', 'port', 'pins', 'session_pins'};

void _requireFields(Map<String, Object?> raw, Set<String> allowed, String where) {
  for (final String name in raw.keys) {
    if (!allowed.contains(name)) {
      throw ManifestTrustException(ManifestFailure.malformed,
          '$where 的未知字段 "$name"（签名 manifest 只认字段表；新字段必须升 schema）');
    }
  }
}

/// 带小数秒的时间一律拒绝：规范化只到秒，丢精度还是进位三端很难写一致。
void _rejectFractionalSeconds(Map<String, Object?> raw) {
  for (final String field in <String>['valid_from', 'valid_until']) {
    final Object? value = raw[field];
    if (value is String && value.contains('.')) {
      throw ManifestTrustException(ManifestFailure.malformed, '$field 带小数秒（规范化只到秒）');
    }
  }
}

String? _readCandidate(String? path) {
  if (path == null) {
    return null;
  }
  final File file = File(path);
  if (!file.existsSync()) {
    return null;
  }
  try {
    return file.readAsStringSync();
  } on FileSystemException catch (error) {
    throw ManifestTrustException(ManifestFailure.malformed, '读取 manifest $path 失败：${error.message}');
  }
}

VerifiedManifest? _readLastGood(TrustOptions options, DateTime now) {
  final String? path = options.storePath;
  if (path == null || !File(path).existsSync()) {
    return null;
  }
  try {
    return verifyManifest(File(path).readAsStringSync(), options.keys, options.verifier, now);
  } on ManifestTrustException {
    // 验不过也不删：它可能是运维改错公钥表而不是被篡改，删掉就消灭了证据。
    return null;
  } on FileSystemException {
    return null;
  }
}

String _lastGoodProblem(TrustOptions options) {
  final String? path = options.storePath;
  if (path == null) {
    return '没有配置副本路径';
  }
  return File(path).existsSync() ? '副本 $path 未通过验签' : '副本 $path 不存在';
}

String? _persist(String? path, String document) {
  if (path == null) {
    return null;
  }
  try {
    final File target = File(path);
    target.parent.createSync(recursive: true);
    final File temp = File('$path.tmp');
    temp.writeAsStringSync(document, flush: true);
    temp.renameSync(path);
    return null;
  } on FileSystemException catch (error) {
    // 落盘失败不该让本次启动失联（这次仍用候选），但下一次没有回退源——返回警告让
    // 界面/日志看见。抛异常会被外层 catch 当成「候选被拒」，把写盘失败误报成
    // 「manifest 结构非法」并回退到旧副本（D-05）。
    return '写副本 $path 失败：${error.message}';
  }
}

/// hex → 字节。公开给 trust_keys 与测试复用：三处各写一份必然有一处写歪（写歪 = 验签失败）。
Uint8List? hexToBytes(String text) {
  if (text.length.isOdd) {
    return null;
  }
  final Uint8List out = Uint8List(text.length ~/ 2);
  for (int index = 0; index < out.length; index++) {
    final int high = int.tryParse(text[index * 2], radix: 16) ?? -1;
    final int low = int.tryParse(text[index * 2 + 1], radix: 16) ?? -1;
    if (high < 0 || low < 0) {
      return null;
    }
    out[index] = (high << 4) | low;
  }
  return out;
}

// ---------------------------------------------------------------------------
// 严格 JSON：必须拒绝重复键（契约 §2.3）
// ---------------------------------------------------------------------------

/// 解析 JSON 并**拒绝任何一层的重复键**。
///
/// `jsonDecode` 静默取最后一个同名键，于是「验签时看到的内容」与「解析后生效的内容」
/// 可以是两个不同的值（`{"version":20261201,…,"version":1}`）。这份文档是要被信任的，
/// 所以不复用宽松解析。
Object? parseStrictJson(String text) {
  final _JsonParser parser = _JsonParser(text);
  final Object? value = parser.parseValue();
  parser.skipWhitespace();
  if (!parser.atEnd) {
    throw ManifestTrustException(ManifestFailure.malformed, 'JSON 尾部有多余内容');
  }
  return value;
}

class _JsonParser {
  _JsonParser(this.text);

  final String text;
  int index = 0;

  bool get atEnd => index >= text.length;

  void skipWhitespace() {
    while (!atEnd && ' \t\r\n'.contains(text[index])) {
      index++;
    }
  }

  Object? parseValue() {
    skipWhitespace();
    if (atEnd) {
      _fail('内容意外结束');
    }
    final String ch = text[index];
    if (ch == '{') return _parseObject();
    if (ch == '[') return _parseArray();
    if (ch == '"') return _parseString();
    if (ch == 't') return _literal('true', true);
    if (ch == 'f') return _literal('false', false);
    if (ch == 'n') return _literal('null', null);
    if (ch == '-' || (ch.codeUnitAt(0) >= 0x30 && ch.codeUnitAt(0) <= 0x39)) {
      return _parseNumber();
    }
    _fail('非法字符 "$ch"');
  }

  Map<String, Object?> _parseObject() {
    _expect('{');
    final Map<String, Object?> out = <String, Object?>{};
    skipWhitespace();
    if (_peek() == '}') {
      index++;
      return out;
    }
    while (true) {
      skipWhitespace();
      final String key = _parseString();
      if (out.containsKey(key)) {
        _fail('重复键 "$key"（同名键会让验签内容与生效内容不一致）');
      }
      skipWhitespace();
      _expect(':');
      out[key] = parseValue();
      skipWhitespace();
      final String ch = _next();
      if (ch == ',') continue;
      if (ch == '}') return out;
      _fail('对象里出现 "$ch"');
    }
  }

  List<Object?> _parseArray() {
    _expect('[');
    final List<Object?> out = <Object?>[];
    skipWhitespace();
    if (_peek() == ']') {
      index++;
      return out;
    }
    while (true) {
      out.add(parseValue());
      skipWhitespace();
      final String ch = _next();
      if (ch == ',') continue;
      if (ch == ']') return out;
      _fail('数组里出现 "$ch"');
    }
  }

  String _parseString() {
    _expect('"');
    final StringBuffer out = StringBuffer();
    while (true) {
      if (atEnd) {
        _fail('字符串未闭合');
      }
      final String ch = text[index++];
      if (ch == '"') {
        return out.toString();
      }
      if (ch != r'\') {
        out.write(ch);
        continue;
      }
      if (atEnd) {
        _fail('转义序列未完成');
      }
      final String escaped = text[index++];
      switch (escaped) {
        case '"':
        case r'\':
        case '/':
          out.write(escaped);
        case 'b':
          out.write('\b');
        case 'f':
          out.write('\u000C');
        case 'n':
          out.write('\n');
        case 'r':
          out.write('\r');
        case 't':
          out.write('\t');
        case 'u':
          if (index + 4 > text.length) {
            _fail(r'\u 转义不完整');
          }
          final int? code = int.tryParse(text.substring(index, index + 4), radix: 16);
          if (code == null) {
            _fail(r'\u 转义不是 4 位 hex');
          }
          out.write(String.fromCharCode(code));
          index += 4;
        default:
          _fail('非法转义 \\$escaped');
      }
    }
  }

  int _parseNumber() {
    final int start = index;
    if (_peek() == '-') {
      index++;
    }
    while (!atEnd && _isDigit(text[index])) {
      index++;
    }
    if (!atEnd && (text[index] == '.' || text[index] == 'e' || text[index] == 'E')) {
      _fail('只接受整数（version/port 是整数字段）');
    }
    final int? value = int.tryParse(text.substring(start, index));
    if (value == null) {
      _fail('整数越界：${text.substring(start, index)}');
    }
    return value;
  }

  bool _isDigit(String ch) => ch.codeUnitAt(0) >= 0x30 && ch.codeUnitAt(0) <= 0x39;

  Object? _literal(String word, Object? value) {
    if (!text.startsWith(word, index)) {
      _fail('非法字面量');
    }
    index += word.length;
    return value;
  }

  void _expect(String ch) {
    if (_next() != ch) {
      _fail('期望 "$ch"');
    }
  }

  String _peek() {
    if (atEnd) {
      _fail('内容意外结束');
    }
    return text[index];
  }

  String _next() {
    if (atEnd) {
      _fail('内容意外结束');
    }
    return text[index++];
  }

  Never _fail(String message) =>
      throw ManifestTrustException(ManifestFailure.malformed, message);
}
