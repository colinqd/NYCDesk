library;

import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart' show visibleForTesting;

import 'connect_string.dart' show ConnectInputError, parseServerAddress;
import 'server_book.dart' show ServerBookPaths;
import 'signaling_server_memory.dart' show SignalingServerMemory;

/// 信令服务器列表：用户保存过的几台服务器、当前选中的那台，以及每台的**服务端证书 pin**。
///
/// 为什么与服务器簿（`servers.json`）分开：那是**被控端**的簿，每台一条 TOFU 身份；
/// 信令服务器是另一类对象（我们去连它，它告诉我们被控端在哪）。NYCD-151 现场就是把
/// 信令地址写进服务器簿，桌面端照着簿直拨信令端口——TLS 通了、会话协议永远没回应，
/// 界面只剩「握手超时」。
///
/// 为什么选中项存 addr 而不是下标：列表按「最近使用」重排（规格 §1），一次重排之后
/// 下标就会指向另一台机器——而那一台的名字和身份可能完全不同。
///
/// 为什么这个文件零 Flutter：它要被单测在纯 Dart 环境里跑（每条规则一个用例），
/// 也是 Android 那份同构实现的对照物。界面在 `signaling_servers_ui.dart`。
const int kSignalingServersSchema = 1;

/// 上限：够覆盖「家里 / 公司 / 临时」几种，又不至于把列表撑成一屏放不下。
const int kMaxSignalingServers = 16;

/// 没有身份时的**唯一**一句理由（界面、拒绝提示与测试共用，措辞不许各写一套）。
///
/// 与条目副标题同一句式（用户 2026-12-19：同一件事在界面上只有一种说法）。
const String kSignalingMissingPinReason = '待确认：点编辑保存即可当面确认服务器身份';

final RegExp _kPinShape = RegExp(r'^[0-9a-fA-F]{64}$');

/// pin 形状：信令服务器随证书链发送、且实际签发叶子证书的中间 CA SPKI SHA-256。
bool isValidSignalingPin(String pin) => _kPinShape.hasMatch(pin.trim());

/// `host:port` 形状是否合法（端口 1–65535）。
///
/// 判定只有一份：复用连接串那条解析（它又复用端点层的 `validateEndpoint`）。
/// 另写一套正则必然与拨号路径走样，而走样的表现是「列表说合法、连的时候报地址非法」。
bool isValidSignalingAddress(String addr) {
  try {
    parseServerAddress(addr);
    return true;
  } on ConnectInputError {
    return false;
  }
}

DateTime? _parseTime(String? text) {
  if (text == null || text.isEmpty) {
    return null;
  }
  return DateTime.tryParse(text)?.toUtc();
}

/// 一台信令服务器。
class SignalingServerEntry {
  const SignalingServerEntry({
    this.name = '',
    required this.addr,
    this.pin = '',
    this.lastUsed,
    this.lastProbe,
    this.lastProbeAt,
  });

  /// 显示名；空 = 用 [addr]。
  final String name;

  /// `host:port`。
  final String addr;

  /// 信令服务器中间 CA 的 SPKI SHA-256（64 位小写 hex）；空 = 没固定身份，**不可选**。
  final String pin;

  /// 最近一次使用（RFC3339 UTC）；null = 从没被用过。
  final String? lastUsed;

  /// 最近一次身份探测的结论；null = 没探测过（或探测拿到了身份）。
  final SignalingProbeOutcome? lastProbe;

  /// 最近一次探测的时刻（RFC3339 UTC）；null = 没探测过。
  ///
  /// 必须落盘：一句「连不上」没有时间语境，服务器后来恢复了界面照旧说连不上
  /// （人审 NYCD-297 抓到的就是这个：结论永久停在保存那一刻）。
  final String? lastProbeAt;

  bool get hasPin => pin.isNotEmpty;

  String get title {
    final String trimmed = name.trim();
    return trimmed.isEmpty ? addr : trimmed;
  }

  /// 副标题上的身份状态（pin 本身不进任何文案）。
  ///
  /// 用户 2026-12-19 定：失败必须**分类**说人话，而且每条都带下一步——一句
  /// 「未确认身份，不能使用」在三种完全不同的失败面前说得一模一样，用户只能干看着。
  String get pinStatus {
    if (hasPin) {
      return '已固定服务端身份';
    }
    final String? clock = lastProbeClock;
    final String when = clock == null ? '' : '上次检查（$clock）';
    return switch (lastProbe) {
      SignalingProbeOutcome.unreachable => '$when连不上这台服务器：请检查地址/端口是否正确、服务器是否在线',
      SignalingProbeOutcome.noIdentity => '$when服务器未提供有效身份：请确认这是 NYCDesk 信令服务',
      SignalingProbeOutcome.unconfirmed => '待确认：点编辑保存即可当面确认服务器身份',
      null => '待确认：点编辑保存即可当面确认服务器身份',
    };
  }

  /// 上次探测的钟点（本地时间 `HH:mm`）；没有时间就是 null。
  ///
  /// 只给界面用：用户要的是"这条结论是什么时候的"，不是时间戳格式本身。
  String? get lastProbeClock {
    final DateTime? at = _parseTime(lastProbeAt)?.toLocal();
    if (at == null) {
      return null;
    }
    return '${at.hour.toString().padLeft(2, '0')}:${at.minute.toString().padLeft(2, '0')}';
  }

  SignalingServerEntry copyWith({
    String? name,
    String? addr,
    String? pin,
    String? lastUsed,
    SignalingProbeOutcome? lastProbe,
    String? lastProbeAt,
  }) =>
      SignalingServerEntry(
        name: name ?? this.name,
        addr: addr ?? this.addr,
        pin: pin ?? this.pin,
        lastUsed: lastUsed ?? this.lastUsed,
        lastProbe: lastProbe ?? this.lastProbe,
        lastProbeAt: lastProbeAt ?? this.lastProbeAt,
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'name': name,
        'addr': addr,
        'pin': pin,
        if (lastUsed != null) 'last_used': lastUsed,
        if (lastProbe != null) 'last_probe': lastProbe!.wire,
        if (lastProbeAt != null) 'last_probe_at': lastProbeAt,
      };

  /// 逐字段宽松解析；读不懂 / 形状不对返回 null。
  ///
  /// pin 写了但不是 64 位十六进制时**整条丢弃**，而不是当成"没有 pin"留下来：
  /// 留下一条等价于把身份悄悄降级成不可校验（用户会以为 pin 还在，只是界面没显示）。
  static SignalingServerEntry? fromJson(Object? raw) {
    if (raw is! Map<String, Object?>) {
      return null;
    }
    final Object? addr = raw['addr'];
    if (addr is! String || !isValidSignalingAddress(addr)) {
      return null;
    }
    final Object? pin = raw['pin'];
    if (pin != null && pin is! String) {
      return null;
    }
    final String pinText = (pin as String?)?.trim() ?? '';
    if (pinText.isNotEmpty && !isValidSignalingPin(pinText)) {
      return null;
    }
    final Object? name = raw['name'];
    final Object? lastUsed = raw['last_used'];
    return SignalingServerEntry(
      name: name is String ? name.trim() : '',
      addr: addr.trim(),
      pin: pinText.toLowerCase(),
      lastUsed: lastUsed is String ? lastUsed : null,
      lastProbe: SignalingProbeOutcome.fromWire(raw['last_probe']),
      lastProbeAt: raw['last_probe_at'] is String ? raw['last_probe_at'] as String : null,
    );
  }
}

/// 上一次身份探测的结论：三种失败各不相同，用户要的是**分级的下一步**，不是一句「未确认」。
enum SignalingProbeOutcome {
  /// 连不上：地址/端口错、服务器没起、被防火墙挡住。
  unreachable('unreachable'),

  /// 连上了，但对面没出示可用的证书身份：可能不是 NYCDesk 信令服务。
  noIdentity('no_identity'),

  /// 还没确认（没探测过、或探测结果作废）：点编辑保存即可当面确认。
  unconfirmed('unconfirmed');

  const SignalingProbeOutcome(this.wire);

  /// 落盘用的名字（写进 JSON，不能随便改）。
  final String wire;

  static SignalingProbeOutcome? fromWire(Object? raw) {
    if (raw is! String) {
      return null;
    }
    for (final SignalingProbeOutcome outcome in SignalingProbeOutcome.values) {
      if (outcome.wire == raw) {
        return outcome;
      }
    }
    return null;
  }
}

/// 服务端 pin 从哪来。用户不该手打，也不该在没确认的情况下被静默信任。
enum SignalingPinSource {
  /// 产物目录 `signaling.json` 的 `addr` 与这一台相同 → 用它签发的 `ca_pin`（官方服务器）。
  bundled('内置配置'),

  /// 这条记录自己已经存过的 pin（改名字/改无关字段时保留）。
  saved('已保存'),

  /// 「高级」里手动指定的指纹（高安全场景，可选）。
  manual('手动指定'),

  /// 三条都没有：能保存，但这台**不可选**，界面标「未确认身份，不能使用」。
  none('未确认');

  const SignalingPinSource(this.label);

  final String label;
}

/// 这台服务器该用哪个 pin：`内置配置 → 已保存 → 手填 → 未确认`。
///
/// 为什么是这个优先级：内置配置是**发布包**签发的身份（最权威，用户不用管）；
/// 已保存的是上次确认过的；手填只用于高安全场景的那台新服务器。
/// 返回的 pin 一律小写；空字符串表示"没确认"。
(SignalingPinSource, String) resolveSignalingPin({
  required String addr,
  String? bundledAddr,
  String? bundledPin,
  String? savedPin,
  String? manualPin,
}) {
  final String normalizedAddr = addr.trim().toLowerCase();
  if (bundledAddr != null &&
      bundledPin != null &&
      isValidSignalingPin(bundledPin) &&
      bundledAddr.trim().toLowerCase() == normalizedAddr) {
    return (SignalingPinSource.bundled, bundledPin.trim().toLowerCase());
  }
  final String saved = (savedPin ?? '').trim().toLowerCase();
  if (isValidSignalingPin(saved)) {
    return (SignalingPinSource.saved, saved);
  }
  final String manual = (manualPin ?? '').trim().toLowerCase();
  if (isValidSignalingPin(manual)) {
    return (SignalingPinSource.manual, manual);
  }
  return (SignalingPinSource.none, '');
}

/// 内置建议值：产物目录 `signaling.json`（地址 + 服务端 pin）在界面上的样子。
///
/// 它**不入库**：换服务器只换发布包里的那个文件，用户保存之前列表里只多一行
/// 「建议值 · 还没保存」。保存之后这条建议就不再影响任何行为。
class SignalingSuggestion {
  const SignalingSuggestion({required this.addr, required this.pin});

  final String addr;
  final String pin;

  /// 建议值本身不完整（缺 pin / 地址不合法）时不可用：界面上不显示，也不允许保存。
  bool get usable => isValidSignalingAddress(addr) && isValidSignalingPin(pin);

  SignalingServerEntry toEntry() => SignalingServerEntry(addr: addr, pin: pin.trim().toLowerCase());
}

/// 整张表。所有变更都经 [_normalized]，所以不变量只有一处：
/// 去重、按最近使用降序、至多 [kMaxSignalingServers] 台、选中项必须在表里且有 pin。
class SignalingServerList {
  const SignalingServerList({this.servers = const <SignalingServerEntry>[], this.selected});

  final List<SignalingServerEntry> servers;

  /// 选中项的 addr（**不是下标**）。不在表里或没有 pin = 没有选中。
  final String? selected;

  static const SignalingServerList empty = SignalingServerList();

  int get length => servers.length;

  bool get isEmpty => servers.isEmpty;

  bool get isNotEmpty => servers.isNotEmpty;

  SignalingServerEntry? get selectedEntry => entryFor(selected);

  SignalingServerEntry? entryFor(String? addr) {
    if (addr == null || addr.isEmpty) {
      return null;
    }
    for (final SignalingServerEntry entry in servers) {
      if (entry.addr == addr) {
        return entry;
      }
    }
    return null;
  }

  bool contains(String addr) => entryFor(addr) != null;

  /// 点这台会得到什么拒绝（null = 可以选）。
  String? refusalFor(String addr) {
    final SignalingServerEntry? entry = entryFor(addr);
    if (entry == null) {
      return '这台服务器不在列表里（可能刚被删除），请重新添加';
    }
    if (!entry.hasPin) {
      // 与条目副标题同源：同一个状态在不同入口说两套话，用户会以为遇到了两件事。
      return entry.pinStatus;
    }
    return null;
  }

  bool canSelect(String addr) => refusalFor(addr) == null;

  /// 选中一台（并刷新它的「最近使用」时刻）。
  ///
  /// 没有 pin 的条目是**不能**被选中的：选中一台没有身份的服务器 = 每次连接都不知道
  /// 对面是谁。拒绝时原样返回，调用方用 [refusalFor] 拿理由说给用户听。
  SignalingServerList select(String addr, {DateTime? now}) {
    if (!canSelect(addr)) {
      return this;
    }
    final String stamp = (now ?? DateTime.now()).toUtc().toIso8601String();
    return _normalized(<SignalingServerEntry>[
      for (final SignalingServerEntry entry in servers)
        entry.addr == addr ? entry.copyWith(lastUsed: stamp) : entry,
    ], addr);
  }

  /// 新增或按 addr 覆盖一条。
  ///
  /// 新加入的记 `lastUsed=now`，因此出现在顶部；这**不等于**被选中（没有 pin 的
  /// 无论如何都选不上，有 pin 的也要用户再点一下）。
  SignalingServerList upsert(SignalingServerEntry entry, {DateTime? now}) {
    if (!isValidSignalingAddress(entry.addr)) {
      return this;
    }
    final String stamp = (now ?? DateTime.now()).toUtc().toIso8601String();
    final String pin = entry.pin.trim().toLowerCase();
    final List<SignalingServerEntry> next = <SignalingServerEntry>[];
    bool replaced = false;
    for (final SignalingServerEntry existing in servers) {
      if (existing.addr != entry.addr.trim()) {
        next.add(existing);
        continue;
      }
      replaced = true;
      next.add(SignalingServerEntry(
        name: entry.name.trim(),
        addr: existing.addr,
        pin: pin,
        lastUsed: existing.lastUsed ?? stamp,
        // 覆盖时保留探测结论：这次没带就用旧的（一次改名字不该把「为什么连不上」抹掉）。
        lastProbe: entry.lastProbe ?? existing.lastProbe,
        lastProbeAt: entry.lastProbeAt ?? existing.lastProbeAt,
      ));
    }
    if (!replaced) {
      next.add(SignalingServerEntry(
        name: entry.name.trim(),
        addr: entry.addr.trim(),
        pin: pin,
        lastUsed: entry.lastUsed ?? stamp,
        lastProbe: entry.lastProbe,
        lastProbeAt: entry.lastProbeAt,
      ));
    }
    return _normalized(next, selected);
  }

  /// 删掉任意一行。删的若是当前项，选中落到表里**最近使用**的那台（列表已按它排序）。
  SignalingServerList remove(String addr) {
    final List<SignalingServerEntry> rest = <SignalingServerEntry>[
      for (final SignalingServerEntry entry in servers)
        if (entry.addr != addr) entry,
    ];
    final String? nextSelected = selected == addr
        ? (rest.isEmpty ? null : rest.first.addr)
        : selected;
    return _normalized(rest, nextSelected);
  }

  Map<String, Object?> toJson() {
    final String? current = selectedEntry?.addr;
    return <String, Object?>{
      'schema': kSignalingServersSchema,
      if (current != null) 'selected': current,
      'servers': <Object?>[for (final SignalingServerEntry entry in servers) entry.toJson()],
    };
  }

  String encode() => const JsonEncoder.withIndent('  ').convert(toJson());

  /// 解析一份列表；坏内容 / 未知 schema 按空表处理（不抛），并把原因交给调用方显示。
  static ({SignalingServerList list, String? warning}) decode(String text) {
    Object? raw;
    try {
      raw = jsonDecode(text);
    } on FormatException catch (error) {
      return (
        list: SignalingServerList.empty,
        warning: '信令服务器列表不是合法 JSON（${error.message}），已按空表处理',
      );
    }
    if (raw is! Map<String, Object?>) {
      return (
        list: SignalingServerList.empty,
        warning: '信令服务器列表根节点必须是 JSON 对象，已按空表处理',
      );
    }
    final Object? schema = raw['schema'];
    if (schema is! int || schema != kSignalingServersSchema) {
      return (
        list: SignalingServerList.empty,
        warning: '信令服务器列表 schema=$schema 不受支持（只认 $kSignalingServersSchema），已按空表处理',
      );
    }
    final Object? servers = raw['servers'];
    if (servers is! List<Object?>) {
      return (
        list: SignalingServerList.empty,
        warning: '信令服务器列表缺 servers 数组，已按空表处理',
      );
    }
    final List<SignalingServerEntry> entries = <SignalingServerEntry>[];
    int dropped = 0;
    for (final Object? item in servers) {
      final SignalingServerEntry? entry = SignalingServerEntry.fromJson(item);
      if (entry == null) {
        dropped++;
        continue;
      }
      entries.add(entry);
    }
    final Object? selected = raw['selected'];
    return (
      list: _normalized(entries, selected is String ? selected : null),
      warning: dropped == 0 ? null : '信令服务器列表有 $dropped 条读不懂，已跳过',
    );
  }

  /// 最近使用降序；`last_used` 相同时**保持原有先后**（Dart 的 sort 不稳定，所以带下标比）。
  static SignalingServerList _normalized(
    List<SignalingServerEntry> servers,
    String? selected,
  ) {
    final List<SignalingServerEntry> unique = <SignalingServerEntry>[];
    final Set<String> seen = <String>{};
    for (final SignalingServerEntry entry in servers) {
      if (seen.add(entry.addr)) {
        unique.add(entry);
      }
    }
    final List<(int, SignalingServerEntry)> indexed = <(int, SignalingServerEntry)>[
      for (int index = 0; index < unique.length; ++index) (index, unique[index]),
    ];
    indexed.sort(((int, SignalingServerEntry) a, (int, SignalingServerEntry) b) {
      final DateTime? left = _parseTime(a.$2.lastUsed);
      final DateTime? right = _parseTime(b.$2.lastUsed);
      if (left != null && right != null) {
        final int byTime = right.compareTo(left);
        return byTime != 0 ? byTime : a.$1.compareTo(b.$1);
      }
      if (left != null) {
        return -1;
      }
      if (right != null) {
        return 1;
      }
      return a.$1.compareTo(b.$1);
    });
    List<SignalingServerEntry> ordered = <SignalingServerEntry>[
      for (final (int, SignalingServerEntry) item in indexed) item.$2,
    ];
    if (ordered.length > kMaxSignalingServers) {
      final List<SignalingServerEntry> capped = ordered.take(kMaxSignalingServers).toList();
      // 超上限时丢最久没用的那台；但**选中的那台**不能因为重排被顺手丢掉。
      if (selected != null) {
        final int at = ordered.indexWhere((SignalingServerEntry entry) => entry.addr == selected);
        if (at >= kMaxSignalingServers) {
          capped[kMaxSignalingServers - 1] = ordered[at];
        }
      }
      ordered = capped;
    }
    SignalingServerEntry? chosen;
    if (selected != null) {
      for (final SignalingServerEntry entry in ordered) {
        if (entry.addr == selected && entry.hasPin) {
          chosen = entry;
          break;
        }
      }
    }
    return SignalingServerList(
      servers: List<SignalingServerEntry>.unmodifiable(ordered),
      selected: chosen?.addr,
    );
  }
}

/// 列表的位置：与服务器簿**同目录**（`%APPDATA%\nycdesk\signaling-servers.json`）。
class SignalingServerListPaths {
  const SignalingServerListPaths({required this.path});

  final String path;

  /// 同一目录下的另一份文件。目录只由 [ServerBookPaths] 推出——别处再切一次 [path]
  /// 就是 NYCD-179 那个白屏的写法。
  String sibling(String fileName) => ServerBookPaths(path: path).sibling(fileName);

  factory SignalingServerListPaths.forCurrentPlatform([Map<String, String>? environment]) =>
      SignalingServerListPaths(
        path: ServerBookPaths.forCurrentPlatform(environment).sibling('signaling-servers.json'),
      );
}

/// 一次旧地址迁移的结果：导入了哪一台、有没有带上建议值的 pin、有没有被选中。
class SignalingLegacyImport {
  const SignalingLegacyImport({
    required this.address,
    required this.pinned,
    required this.selected,
  });

  final String address;

  /// true = 旧地址与建议值同一台，pin 已一起写入（这台**可以**直接用）。
  final bool pinned;

  /// true = 已经设成当前选中项（升级前在用它，升级后继续用）。
  final bool selected;
}

/// 列表的读写。读取永不抛（坏文件 = 空表 + 警告 + `.bak` 留底）；写入失败才抛。
class SignalingServerListStore {
  SignalingServerListStore({required this.paths});

  final SignalingServerListPaths paths;

  SignalingServerList? _cached;
  bool _fileExists = false;

  /// 最近一次 load/save 的结果；null = 还没读。
  SignalingServerList? get current => _cached;

  /// 最近一次读取的警告（坏文件 / 跳过的条目）；null = 正常。
  String? lastWarning;

  /// 磁盘上有没有这份文件。
  ///
  /// 迁移只在「从来没有过这份文件」时执行一次。不能用「表为空」当判据：用户把导入
  /// 那台删掉之后表又空了，每次启动都会把它塞回来。
  @visibleForTesting
  bool get fileExists => _fileExists;

  Future<SignalingServerList> load() async {
    final File file = File(paths.path);
    lastWarning = null;
    try {
      _fileExists = await file.exists();
    } on FileSystemException {
      _fileExists = false;
    }
    if (!_fileExists) {
      return _cached = SignalingServerList.empty;
    }
    final String text;
    try {
      text = await file.readAsString();
    } on FileSystemException catch (error) {
      lastWarning = '信令服务器列表读取失败（${error.osError?.message ?? error.message}），本次按空表处理';
      return _cached = SignalingServerList.empty;
    }
    final ({SignalingServerList list, String? warning}) decoded = SignalingServerList.decode(text);
    lastWarning = decoded.warning;
    if (decoded.warning != null) {
      await _keepBackup(file);
    }
    return _cached = decoded.list;
  }

  /// 坏文件先留一份 `.bak`：下一次保存会覆盖原文件，而用户手改坏的内容不该被我们的
  /// 写入顺手抹掉。已有 `.bak` 时不覆盖——那可能是更早之前那份**能读懂**的内容。
  Future<void> _keepBackup(File file) async {
    try {
      final File backup = File('${paths.path}.bak');
      if (await backup.exists()) {
        return;
      }
      await file.copy(backup.path);
    } on FileSystemException {
      // 备份失败不该拦读：本层已经按空表处理了，再失败一次也只是少一份留底。
    }
  }

  Future<void> save(SignalingServerList list) async {
    final File file = File(paths.path);
    await file.parent.create(recursive: true);
    await file.writeAsString(list.encode(), flush: true);
    _cached = list;
    _fileExists = true;
  }

  /// 一次性迁移：新表文件还不存在时，把旧 `signaling-last.json` 的地址导入成一台。
  ///
  /// **升级不能把人现有的配置弄失效**（2026-12-08 现场）：升级前被控端注册到产物目录
  /// `signaling.json` 里那台服务器，pin 也来自那个文件；如果只把地址搬过来、pin 留空，
  /// 导进来的这台就"缺 pin 不可选"，`selected` 为空 —— 用户升级完发现外网连不上了。
  /// 所以旧地址**就是**建议值那台时，把建议值的 `ca_pin` 一起写上，并继续选中它。
  ///
  /// 地址与建议值不同时仍按原来的口径：pin 留空、不可选（不给它编 pin 等于明说"不校验服务端"，
  /// 正是规格 §4 禁止的），界面标「缺 pin，补上之后才能使用」。
  ///
  /// 只在**新文件不存在**时执行：用户把导入的那台删掉之后表又空了，按表判会每次启动又塞回来。
  Future<SignalingLegacyImport?> importLegacyAddress({SignalingSuggestion? suggestion}) async {
    if (_fileExists) {
      return null;
    }
    final File legacy = File(paths.sibling('signaling-last.json'));
    final String text;
    try {
      if (!await legacy.exists()) {
        return null;
      }
      text = await legacy.readAsString();
    } on FileSystemException {
      return null;
    }
    final SignalingServerMemory memory = SignalingServerMemory.decode(text);
    final String? address = memory.address;
    if (address == null || !isValidSignalingAddress(address)) {
      return null;
    }
    final String addr = address.trim();
    final SignalingSuggestion? current = suggestion;
    final bool pinned = current != null && current.usable && current.addr == addr;
    SignalingServerList next = (_cached ?? SignalingServerList.empty).upsert(SignalingServerEntry(
      addr: addr,
      pin: pinned ? current.pin.trim().toLowerCase() : '',
    ));
    if (pinned) {
      next = next.select(addr);
    }
    await save(next);
    return SignalingLegacyImport(
      address: addr,
      pinned: pinned,
      selected: next.selected == addr,
    );
  }
}
