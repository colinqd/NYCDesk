library;

import 'dart:convert';
import 'dart:io';

/// 信令端点配置（`docs/endpoint-config.md` 是格式的唯一权威，本文件的判定必须与它逐字段一致）。
///
/// 为什么要有这一层：换域名/换服务器/换端口时不该重新编译客户端。host / port / pins 绑在
/// 同一个端点对象里——pin 是服务端叶子证书的 SPKI，换服务器必然换 pin；拆成三个独立设置项，
/// 就必然出现「只改了 host、pin 还是旧的」这个中间态，表现为 TLS_PIN_MISMATCH，
/// 而运维看到的是"连不上"而不是"配置自相矛盾"。

/// 本实现认识的 schema；不认识的版本一律拒绝（不做"尽力而为"的猜测）。
const int kEndpointSchema = 1;

/// pin 上限：与 `server/signaling/internal/secure/pin.go` 的 `MaxPins = 4` 一致，不许另造数字。
const int kMaxPins = 4;

/// 单条 pin 的形状：64 位 hex（大小写不敏感，内部归一化成小写）。
///
/// 提取成常量是因为设置页要做**逐条**就地提示：同一份正则被两处引用，
/// 就不会出现"表单说合法、解析层说非法"的分裂。
final RegExp kPinPattern = RegExp(r'^[0-9A-Fa-f]{64}$');

/// 单条 pin 的格式校验；null = 合法。文案给用户看，不含字段名（调用方补上下文）。
String? pinEntryError(String value) {
  final String text = value.trim();
  if (text.isEmpty) {
    return '不能为空';
  }
  if (!kPinPattern.hasMatch(text)) {
    return '必须是 64 位 hex（签发 CA 证书公钥 SPKI 的 SHA-256）';
  }
  return null;
}

/// 随包内置默认（三端逐字段相同）：**只有地址，没有身份**。
///
/// 为什么这里不再有 pin（W1.5）：pin 是信任值，内嵌在源码里就要求"换证书=重新发版"，
/// 而且它和运维下发的值谁生效只能靠人记。现在的规则是——地址可以内置，
/// **身份只能来自一份验签通过的 manifest**（`src/trust/manifest_trust.dart`）；
/// 没有任何 manifest 时客户端明确报错，而不是拿一个编译进来的开发 pin 连上去。
/// 开发态需要连 devcert 时走显式开关（dev_trust.dart + 非 release 构建）。
///
/// 地址为什么是 `100.27.204.28:8443`：内置默认应当指向**这套部署实际在用的服务器**，
/// 而不是生产化计划稿里的占位域名 `signal.aisvr.asia:3000`（那台从来没部署过）。
/// 换个服务器不需要重新发版：产物目录里的 `signaling.json` 会覆盖这一项。
const String kBundledEndpointJson =
    '{"schema":1,"version":20261126,"endpoints":[{"host":"100.27.204.28","port":8443,'
    '"pins":[]}],'
    '"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z",'
    '"signing_key_id":null,"signature":null}';

/// 端点取值来源，用于界面显示「当前实际生效的是哪一级」。
enum EndpointSource {
  bundled('内置默认'),
  file('本地配置'),
  user('用户填写');

  const EndpointSource(this.label);

  final String label;
}

/// 解析/校验失败。文案必须点名「哪一层 / 哪个字段 / 为什么」。
class EndpointConfigException implements Exception {
  EndpointConfigException(this.message);

  final String message;

  @override
  String toString() => message;
}

/// 一个信令入口。用户层允许 `pins` / `sessionPins` 为空 = 继承配置层（见 docs §4.2）。
class EndpointSpec {
  const EndpointSpec({
    required this.host,
    required this.port,
    this.pins = const <String>[],
    this.sessionPins = const <String>[],
  });

  final String host;
  final int port;

  /// 信令服务端证书的 SPKI pin。
  final List<String> pins;

  /// 会话通道对端（被控端）证书的 SPKI pin。
  ///
  /// **不与 [pins] 互相回退**：两者是不同证书。缺省意味着「会话身份未配置」，
  /// 会话**连不上**（2026-12-01 起拒绝而不是退回明文），而且这个事实必须出现在签名与界面上。
  final List<String> sessionPins;

  String get addr => '$host:$port';

  EndpointSpec copyWith({
    String? host,
    int? port,
    List<String>? pins,
    List<String>? sessionPins,
  }) =>
      EndpointSpec(
        host: host ?? this.host,
        port: port ?? this.port,
        pins: pins ?? this.pins,
        sessionPins: sessionPins ?? this.sessionPins,
      );
}

/// 一份完整的配置文档。
class EndpointDocument {
  const EndpointDocument({
    required this.schema,
    required this.version,
    required this.endpoints,
    required this.validUntil,
    this.validFrom,
    this.signingKeyId,
    this.signature,
  });

  final int schema;
  final int version;
  final List<EndpointSpec> endpoints;

  /// null = 不限制起始时间。
  final DateTime? validFrom;
  final DateTime validUntil;

  /// 占位字段：本轮只解析、原样保留、不参与任何判定（验签是 W1.3）。
  final String? signingKeyId;
  final String? signature;
}

/// 解析结果：地址与身份各自的来源分别带出来。
///
/// 为什么是两个字段：用户层只覆盖 host/port 时，地址来自用户填写、pins 继承配置文件。
/// 界面必须能分别显示，否则「改了地址没改身份」这类事故无处可查。
class ResolvedEndpoint {
  const ResolvedEndpoint({
    required this.spec,
    required this.source,
    required this.pinSource,
    required this.sessionPinSource,
    required this.version,
  });

  final EndpointSpec spec;
  final EndpointSource source;
  final EndpointSource pinSource;

  /// 会话通道身份（[EndpointSpec.sessionPins]）来自哪一层。
  final EndpointSource sessionPinSource;

  final int version;

  /// 地址与身份来自不同层级。连接报证书/pin 类错误时，界面必须据此明说，
  /// 否则运维只会去查 pin，而病根是改了地址没换身份。
  bool get pinFromDifferentSource => source != pinSource;

  String get originLabel =>
      '端点来源：${source.label} · 身份（pin）来源：${pinSource.label} · ${spec.addr}';
}

/// 解析并校验一份配置文档（不含时间窗口判定，窗口用 [EndpointDocument 的 checkWindow]）。
EndpointDocument parseEndpointDocument(String text) =>
    _parseDocument(text, requirePins: true);

/// 解析内置默认层：与 [parseEndpointDocument] 的唯一差别是 pins 可以不写。
///
/// 内置层只提供地址，身份由 `ManifestTrust` 决定。其余规则（schema、时间、字段校验）
/// 一字不改——"内置的就可以少校验一条"正是后面出事的地方。
EndpointDocument parseBundledEndpoint() =>
    _parseDocument(kBundledEndpointJson, requirePins: false);

EndpointDocument _parseDocument(String text, {required bool requirePins}) {
  final Object? raw = jsonDecode(text);
  if (raw is! Map<String, Object?>) {
    throw EndpointConfigException('配置根节点必须是 JSON 对象');
  }
  final Object? schema = raw['schema'];
  if (schema == null) {
    throw EndpointConfigException('缺少 schema 字段');
  }
  if (schema is! int || schema != kEndpointSchema) {
    throw EndpointConfigException('schema=$schema 不受支持（只认 $kEndpointSchema）');
  }
  final Object? version = raw['version'];
  if (version is! int || version < 1) {
    throw EndpointConfigException('version 必填且必须 >= 1');
  }
  final Object? endpoints = raw['endpoints'];
  if (endpoints is! List<Object?> || endpoints.isEmpty) {
    throw EndpointConfigException('配置里没有任何端点');
  }
  final Object? validUntil = raw['valid_until'];
  if (validUntil is! String) {
    throw EndpointConfigException('valid_until 必填（缺省的配置永远不会被淘汰）');
  }
  final List<EndpointSpec> specs = <EndpointSpec>[];
  for (int index = 0; index < endpoints.length; index++) {
    final Object? entry = endpoints[index];
    if (entry is! Map<String, Object?>) {
      throw EndpointConfigException('endpoints[$index] 必须是对象');
    }
    try {
      specs.add(_parseEndpointMap(entry, requirePins: requirePins));
    } on EndpointConfigException catch (error) {
      throw EndpointConfigException('endpoints[$index]：${error.message}');
    }
  }
  return EndpointDocument(
    schema: schema,
    version: version,
    endpoints: List<EndpointSpec>.unmodifiable(specs),
    validFrom: raw['valid_from'] == null ? null : _parseTime('valid_from', raw['valid_from']!),
    validUntil: _parseTime('valid_until', validUntil),
    signingKeyId: raw['signing_key_id'] as String?,
    signature: raw['signature'] as String?,
  );
}

/// 解析单个 endpoint 对象（用户层在磁盘上就是这个形态）。`pins` 可省略 = 继承配置层。
EndpointSpec parseEndpointSpec(String text) {
  final Object? raw = jsonDecode(text);
  if (raw is! Map<String, Object?>) {
    throw EndpointConfigException('用户层必须是 JSON 对象');
  }
  return _parseEndpointMap(raw, requirePins: false);
}

EndpointSpec _parseEndpointMap(Map<String, Object?> raw, {required bool requirePins}) {
  final Object? host = raw['host'];
  if (host is! String) {
    throw EndpointConfigException('缺少 host 字段');
  }
  final Object? port = raw['port'];
  if (port is! int) {
    throw EndpointConfigException('缺少 port 字段（且必须是数字，不接受字符串）');
  }
  final List<String> pins = _normalisePins(raw['pins'], 'pins');
  if (requirePins && pins.isEmpty) {
    throw EndpointConfigException('endpoint 至少要有一条 pin（没有身份固定就不该连）');
  }
  final List<String> sessionPins = _normalisePins(raw['session_pins'], 'session_pins');
  return validateEndpoint(
      EndpointSpec(host: host, port: port, pins: pins, sessionPins: sessionPins));
}

/// 校验 host / port / pins 条数（pins 允许为空 = 继承）。
EndpointSpec validateEndpoint(EndpointSpec spec) {
  _validateHost(spec.host);
  if (spec.port < 1 || spec.port > 65535) {
    throw EndpointConfigException('endpoint 端口 ${spec.port} 越界（必须 1..65535）');
  }
  if (spec.pins.length > kMaxPins) {
    throw EndpointConfigException('endpoint pin 最多 $kMaxPins 条，实际 ${spec.pins.length} 条');
  }
  if (spec.sessionPins.length > kMaxPins) {
    throw EndpointConfigException(
        'endpoint session_pin 最多 $kMaxPins 条，实际 ${spec.sessionPins.length} 条');
  }
  return spec;
}

void _validateHost(String host) {
  if (host.isEmpty) {
    throw EndpointConfigException('endpoint host 不能为空');
  }
  if (host.length > 253) {
    throw EndpointConfigException('endpoint host 过长（${host.length} > 253）');
  }
  if (host.contains(RegExp(r'[\s]'))) {
    throw EndpointConfigException('endpoint host 含空白字符：$host');
  }
  if (host.contains(RegExp(r'[:/@?#%\\]'))) {
    throw EndpointConfigException('endpoint host 只能是主机名或 IPv4（不许带 scheme/端口/路径）：$host');
  }
  final List<String> labels = host.split('.');
  bool allNumeric = true;
  for (final String label in labels) {
    if (label.isEmpty) {
      throw EndpointConfigException('endpoint host 有空标签：$host');
    }
    if (label.length > 63) {
      throw EndpointConfigException('endpoint host 标签过长（${label.length} > 63）：$host');
    }
    if (label.startsWith('-') || label.endsWith('-')) {
      throw EndpointConfigException('endpoint host 标签不能以 - 开头或结尾：$host');
    }
    if (!RegExp(r'^[A-Za-z0-9-]+$').hasMatch(label)) {
      throw EndpointConfigException('endpoint host 含非法字符：$host');
    }
    if (!RegExp(r'^[0-9]+$').hasMatch(label)) {
      allNumeric = false;
    }
  }
  if (allNumeric) {
    // 全数字却不是合法 IPv4（例如 999.1.2.3）：这是笔误，不是主机名。
    final List<String> parts = labels;
    final bool validIpv4 = parts.length == 4 && parts.every((String part) => int.parse(part) <= 255);
    if (!validIpv4) {
      throw EndpointConfigException('endpoint host 形如 IP 但不是合法 IPv4：$host');
    }
  }
}

List<String> _normalisePins(Object? raw, String field) {
  if (raw == null) {
    return const <String>[];
  }
  if (raw is! List<Object?>) {
    throw EndpointConfigException('$field 必须是数组');
  }
  if (raw.length > kMaxPins) {
    // 先按原始条数粗判：5 条里有重复也不放行，否则 4 条上限形同虚设。
    throw EndpointConfigException('endpoint $field 最多 $kMaxPins 条，实际 ${raw.length} 条');
  }
  final List<String> out = <String>[];
  for (int index = 0; index < raw.length; index++) {
    final Object? item = raw[index];
    if (item is! String) {
      throw EndpointConfigException('endpoint 第 ${index + 1} 条 $field 必须是字符串');
    }
    if (!kPinPattern.hasMatch(item)) {
      throw EndpointConfigException('endpoint 第 ${index + 1} 条 $field 非法：必须是 64 位 hex');
    }
    final String normalised = item.toLowerCase();
    if (!out.contains(normalised)) {
      out.add(normalised);
    }
  }
  return List<String>.unmodifiable(out);
}

DateTime _parseTime(String field, Object? raw) {
  if (raw is! String) {
    throw EndpointConfigException('$field 不是字符串');
  }
  final DateTime? parsed = DateTime.tryParse(raw);
  if (parsed == null) {
    throw EndpointConfigException('$field 不是 RFC3339 时间：$raw');
  }
  return parsed.toUtc();
}

/// 时间窗口判定：未生效与已过期都拒绝。
void checkEndpointWindow(EndpointDocument document, DateTime now) {
  final DateTime utc = now.toUtc();
  final DateTime? from = document.validFrom;
  if (from != null && utc.isBefore(from)) {
    throw EndpointConfigException('配置尚未生效（valid_from=${from.toIso8601String()}）');
  }
  if (!utc.isBefore(document.validUntil)) {
    throw EndpointConfigException(
      '配置已过期（valid_until=${document.validUntil.toIso8601String()}），请更新 endpoint.json',
    );
  }
}

EndpointDocument parseBundled() {
  try {
    return parseBundledEndpoint();
  } on EndpointConfigException catch (error) {
    throw EndpointConfigException('内置默认端点配置损坏：${error.message}');
  }
}

/// 按「内置默认 < 本地配置 < 用户填写」取值。
///
/// 任何一层只要**存在**就必须合法：坏配置绝不静默回退到下一层——运维改了文件却连到旧服务器，
/// 比直接报错难查得多。
ResolvedEndpoint resolveEndpoint({
  required DateTime now,
  String? configText,
  String? configPath,
  EndpointSpec? user,
}) {
  ResolvedEndpoint base;
  if (configText != null) {
    final EndpointDocument document;
    try {
      document = parseEndpointDocument(configText);
    } on EndpointConfigException catch (error) {
      throw EndpointConfigException('端点配置 ${configPath ?? ''}：${error.message}');
    }
    try {
      checkEndpointWindow(document, now);
    } on EndpointConfigException catch (error) {
      throw EndpointConfigException('端点配置 ${configPath ?? ''}：${error.message}');
    }
    base = ResolvedEndpoint(
      spec: document.endpoints.first,
      source: EndpointSource.file,
      pinSource: EndpointSource.file,
      sessionPinSource: EndpointSource.file,
      version: document.version,
    );
  } else {
    final EndpointDocument document = parseBundled();
    try {
      checkEndpointWindow(document, now);
    } on EndpointConfigException catch (error) {
      throw EndpointConfigException('内置默认端点配置不可用（没有下发 endpoint.json）：${error.message}');
    }
    base = ResolvedEndpoint(
      spec: document.endpoints.first,
      source: EndpointSource.bundled,
      pinSource: EndpointSource.bundled,
      sessionPinSource: EndpointSource.bundled,
      version: document.version,
    );
  }
  if (user == null) {
    return base;
  }
  final EndpointSpec validated;
  try {
    validated = validateEndpoint(user);
  } on EndpointConfigException catch (error) {
    throw EndpointConfigException('用户填写的端点非法：${error.message}');
  }
  // 两个身份各自继承：用户层只写了地址时，信令 pin 与会话 pin 都仍由配置层决定。
  // 但**不跨字段回退**——没有 session_pins 就是没有会话身份，不拿 pins 顶替。
  return ResolvedEndpoint(
    spec: validated.copyWith(
      pins: validated.pins.isEmpty ? base.spec.pins : validated.pins,
      sessionPins: validated.sessionPins.isEmpty ? base.spec.sessionPins : validated.sessionPins,
    ),
    source: EndpointSource.user,
    pinSource: validated.pins.isEmpty ? base.pinSource : EndpointSource.user,
    sessionPinSource:
        validated.sessionPins.isEmpty ? base.sessionPinSource : EndpointSource.user,
    version: base.version,
  );
}

/// 配置文件与用户层的位置（Windows 桌面端）。
///
/// 配置放 `%PROGRAMDATA%\nycdesk\endpoint.json`：机器级、管理员可写、随机器存活且**不随程序升级
/// 被覆盖**。放 `%ProgramFiles%` 会有两个问题——普通用户不可写（运维得提权），重装会把配置删掉。
/// 用户层放 `%APPDATA%`：每个用户自己的填写，删掉即"恢复配置默认"。
class EndpointPaths {
  const EndpointPaths({required this.configPath, required this.userPath});

  final String configPath;
  final String userPath;

  /// 当前平台默认位置：Windows 用 PROGRAMDATA/APPDATA，其他平台退回 /etc 与 XDG 配置目录。
  factory EndpointPaths.forCurrentPlatform([Map<String, String>? environment]) {
    final Map<String, String> env = environment ?? Platform.environment;
    final String programData = env['PROGRAMDATA'] ?? '';
    final String appData = env['APPDATA'] ?? '';
    if (Platform.isWindows && programData.isNotEmpty) {
      return EndpointPaths(
        configPath: '$programData\\nycdesk\\endpoint.json',
        userPath: '${appData.isEmpty ? programData : appData}\\nycdesk\\endpoint-user.json',
      );
    }
    final String home = env['HOME'] ?? '';
    final String xdg = env['XDG_CONFIG_HOME'] ?? '$home/.config';
    return EndpointPaths(
      configPath: '/etc/nycdesk/endpoint.json',
      userPath: '$xdg/nycdesk/endpoint-user.json',
    );
  }
}

/// 读写三层来源的磁盘实现。三层缺一不可时的报错文案由 [load] 给出（不静默兜底）。
class EndpointStore {
  EndpointStore({required this.paths, DateTime Function()? clock}) : _clock = clock ?? DateTime.now;

  final EndpointPaths paths;
  final DateTime Function() _clock;

  /// 读三层并解析。文件不存在 = 该层不存在（不是错误）；文件存在但坏 = 报错。
  Future<ResolvedEndpoint> load() async {
    final String? configText = await _readOptional(paths.configPath);
    final String? userText = await _readOptional(paths.userPath);
    EndpointSpec? user;
    if (userText != null) {
      try {
        user = parseEndpointSpec(userText);
      } on EndpointConfigException catch (error) {
        throw EndpointConfigException('用户层 ${paths.userPath}：${error.message}');
      } on FormatException catch (error) {
        throw EndpointConfigException('用户层 ${paths.userPath}：JSON 解析失败（${error.message}）');
      }
    }
    try {
      return resolveEndpoint(
        now: _clock(),
        configText: configText,
        configPath: paths.configPath,
        user: user,
      );
    } on FormatException catch (error) {
      throw EndpointConfigException('端点配置 ${paths.configPath}：JSON 解析失败（${error.message}）');
    }
  }

  /// 只解析**配置层**（内置默认 / endpoint.json），不含用户层。
  ///
  /// 设置页要用它回答一个问题：这次填的值是否等于"配置默认"？是的话应当删掉用户层，
  /// 否则一条抄下来的用户层会永久压住运维之后下发的新地址。
  Future<ResolvedEndpoint> loadBase() async {
    final String? configText = await _readOptional(paths.configPath);
    try {
      return resolveEndpoint(
        now: _clock(),
        configText: configText,
        configPath: paths.configPath,
      );
    } on FormatException catch (error) {
      throw EndpointConfigException('端点配置 ${paths.configPath}：JSON 解析失败（${error.message}）');
    }
  }

  /// 持久化用户填写的端点。
  ///
  /// pins / session_pins **只在非空时写入**：缺省 = 继承配置层（docs §4.2）。
  /// 这条规则不是省事，是防止"用户层把当时的 pin 抄下来"——运维之后轮换 pin 时，
  /// 那条过期的用户层会永久压住新配置，而用户完全不知道自己做过什么。
  /// 设置页只有在用户**真的手改**了 pin 输入框时才传非空值。
  Future<void> saveUser(EndpointSpec spec) async {
    final File file = File(paths.userPath);
    await file.parent.create(recursive: true);
    final Map<String, Object?> payload = <String, Object?>{
      'host': spec.host,
      'port': spec.port,
    };
    if (spec.pins.isNotEmpty) {
      payload['pins'] = spec.pins;
    }
    if (spec.sessionPins.isNotEmpty) {
      payload['session_pins'] = spec.sessionPins;
    }
    await file.writeAsString(jsonEncode(payload), flush: true);
  }

  /// 删除用户层 = 恢复配置默认。
  Future<void> clearUser() async {
    final File file = File(paths.userPath);
    if (await file.exists()) {
      await file.delete();
    }
  }

  Future<String?> _readOptional(String path) async {
    final File file = File(path);
    if (!await file.exists()) {
      return null;
    }
    return file.readAsString();
  }
}
