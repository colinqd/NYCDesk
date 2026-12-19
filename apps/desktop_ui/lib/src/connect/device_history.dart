library;

import 'dart:convert';
import 'dart:io';

import 'server_book.dart' show ServerBookPaths;

/// 「成功连接过的设备」：连上过的那几台，各自最后一次连上的时间与当时用的配对码。
///
/// 为什么它与 [ServerBook]（服务器簿）是两份文件、两张卡：
///   * 服务器簿答的是「我要连谁」——可填、可选、可删的目标地址，身份记录挂在那一条上；
///   * 这一份答的是「我连过谁」——只由**连接成功**写进来，用户不会在这里手填，
///     删除也不影响任何目标。把两者合成一份，用户删一条历史就等于删掉一个可选目标。
///
/// 配对码与服务器簿里的身份记录一样是**本机明文**，与被控端保存自设码的现状一致：
/// 它的用途只是「下次不用翻手机」，不是凭证库；真要防这台机器上的其他人，得先有本机
/// 账户隔离，而桌面端现在没有这一层（不做假验收）。
///
/// 读写策略与服务器簿同一条：坏文件只回落到空表 + 一条可见警告，绝不拦住连接页。
const int kDeviceHistorySchema = 1;

/// 上限只防"连了几百台"把页面撑爆；超了丢最久没连的那条。
const int kDeviceHistoryMaxEntries = 32;

/// 一条连接记录。
class DeviceHistoryEntry {
  const DeviceHistoryEntry({
    required this.deviceName,
    required this.host,
    required this.port,
    required this.code,
    required this.lastConnectedAt,
    this.viaSignaling = false,
    this.signalingServer,
  });

  /// 对端自报的设备名；空 = 对端没报，界面退回地址。
  final String deviceName;

  /// 这次真正拨到的地址（直连 = 被控端；信令 = 服务器解析出的被控端）。
  final String host;
  final int port;

  /// 这次连接用的配对码（明文，本机保存）。
  final String code;

  /// 最近一次**连接成功**的时刻（本地时间；落盘用 UTC，读回来再本地化）。
  final DateTime lastConnectedAt;

  /// 这次是经信令服务器连上的：本机没有在线查询能力，界面只显示最近在线时间。
  final bool viaSignaling;

  /// 走信令时用的是哪台服务器（`host:port`）；直连为 null。
  final String? signalingServer;

  String get address => '$host:$port';

  /// 去重键：同名同址算同一台（用户 2026-12-19）。名字为空时按地址算。
  String get dedupeKey => '${deviceName.trim()}|$address';

  /// 界面上的那一行名字：对端没报名字时不能显示空串。
  String get displayName => deviceName.trim().isEmpty ? address : deviceName.trim();

  DeviceHistoryEntry copyWith({
    String? deviceName,
    String? code,
    DateTime? lastConnectedAt,
    bool? viaSignaling,
    String? signalingServer,
  }) =>
      DeviceHistoryEntry(
        deviceName: deviceName ?? this.deviceName,
        host: host,
        port: port,
        code: code ?? this.code,
        lastConnectedAt: lastConnectedAt ?? this.lastConnectedAt,
        viaSignaling: viaSignaling ?? this.viaSignaling,
        signalingServer: signalingServer ?? this.signalingServer,
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'device_name': deviceName,
        'host': host,
        'port': port,
        'code': code,
        'last_connected_at': lastConnectedAt.toUtc().toIso8601String(),
        'via_signaling': viaSignaling,
        if (signalingServer != null) 'signaling_server': signalingServer,
      };

  /// 宽松解析：坏条目返回 null 由调用方丢弃（一条坏记录不该让整张表失效）。
  static DeviceHistoryEntry? fromJson(Object? raw) {
    if (raw is! Map<String, Object?>) {
      return null;
    }
    final Object? host = raw['host'];
    final Object? port = raw['port'];
    final Object? at = raw['last_connected_at'];
    if (host is! String || host.isEmpty || port is! int || port < 1 || port > 65535) {
      return null;
    }
    final DateTime? when = at is String ? DateTime.tryParse(at) : null;
    if (when == null) {
      return null;
    }
    final Object? name = raw['device_name'];
    final Object? code = raw['code'];
    final Object? server = raw['signaling_server'];
    return DeviceHistoryEntry(
      deviceName: name is String ? name : '',
      host: host,
      port: port,
      code: code is String ? code : '',
      lastConnectedAt: when.toLocal(),
      viaSignaling: raw['via_signaling'] == true,
      signalingServer: server is String && server.isNotEmpty ? server : null,
    );
  }
}

/// 不可变的连接记录表，顺序**永远是最近连接在前**。
///
/// 排序放在模型而不是界面：界面里再排一次，两处判据就会分叉（一次按插入顺序、
/// 一次按时间），而用户看到的"最近连的却在下面"正是这么来的。
class DeviceHistory {
  const DeviceHistory({this.entries = const <DeviceHistoryEntry>[]});

  final List<DeviceHistoryEntry> entries;

  bool get isEmpty => entries.isEmpty;

  DeviceHistoryEntry? entryFor(String dedupeKey) {
    for (final DeviceHistoryEntry entry in entries) {
      if (entry.dedupeKey == dedupeKey) {
        return entry;
      }
    }
    return null;
  }

  /// 记下一条：同名同址的旧记录就地更新（时间、配对码），否则插入再排序。
  ///
  /// 「同名同址」的去重键是 [DeviceHistoryEntry.dedupeKey]；对端没报名字时
  /// （`deviceName` 为空）同一个地址只该有一条，所以它也参与合并——否则同一台机器
  /// 只要有一次没报名字，列表里就会多一条看起来重复的条目。
  DeviceHistory record(DeviceHistoryEntry incoming) {
    final List<DeviceHistoryEntry> next = <DeviceHistoryEntry>[];
    bool merged = false;
    for (final DeviceHistoryEntry entry in entries) {
      final bool sameKey = entry.dedupeKey == incoming.dedupeKey;
      final bool unnamedSameAddress =
          entry.address == incoming.address &&
              (entry.deviceName.trim().isEmpty || incoming.deviceName.trim().isEmpty);
      if (merged || !(sameKey || unnamedSameAddress)) {
        next.add(entry);
        continue;
      }
      merged = true;
      next.add(
        entry.copyWith(
          // 名字只在这次报了的时候覆盖：一条没报名字的记录不该把名字擦掉。
          deviceName: incoming.deviceName.trim().isEmpty ? entry.deviceName : incoming.deviceName,
          code: incoming.code.isEmpty ? entry.code : incoming.code,
          lastConnectedAt: incoming.lastConnectedAt,
          viaSignaling: incoming.viaSignaling,
          signalingServer: incoming.signalingServer ?? entry.signalingServer,
        ),
      );
    }
    if (!merged) {
      next.add(incoming);
    }
    next.sort(_mostRecentFirst);
    return DeviceHistory(
      entries: next.length > kDeviceHistoryMaxEntries
          ? next.sublist(0, kDeviceHistoryMaxEntries)
          : List<DeviceHistoryEntry>.unmodifiable(next),
    );
  }

  DeviceHistory remove(String dedupeKey) => DeviceHistory(
        entries: <DeviceHistoryEntry>[
          for (final DeviceHistoryEntry entry in entries)
            if (entry.dedupeKey != dedupeKey) entry,
        ],
      );

  DeviceHistory cleared() => const DeviceHistory();

  Map<String, Object?> toJson() => <String, Object?>{
        'schema': kDeviceHistorySchema,
        'devices': <Object?>[for (final DeviceHistoryEntry entry in entries) entry.toJson()],
      };

  String encode() => const JsonEncoder.withIndent('  ').convert(toJson());

  factory DeviceHistory.decode(String text) => _decode(text).history;

  static ({DeviceHistory history, String? warning}) _decode(String text) {
    Object? raw;
    try {
      raw = jsonDecode(text);
    } on FormatException catch (error) {
      return (history: const DeviceHistory(), warning: '连接记录不是合法 JSON（${error.message}），已忽略');
    }
    if (raw is! Map<String, Object?>) {
      return (history: const DeviceHistory(), warning: '连接记录根节点必须是 JSON 对象，已忽略');
    }
    final Object? schema = raw['schema'];
    if (schema is! int || schema != kDeviceHistorySchema) {
      return (
        history: const DeviceHistory(),
        warning: '连接记录 schema=$schema 不受支持（只认 $kDeviceHistorySchema），已忽略',
      );
    }
    final Object? devices = raw['devices'];
    final List<DeviceHistoryEntry> entries = <DeviceHistoryEntry>[];
    if (devices is List<Object?>) {
      for (final Object? item in devices) {
        final DeviceHistoryEntry? entry = DeviceHistoryEntry.fromJson(item);
        if (entry != null && !entries.any((DeviceHistoryEntry e) => e.dedupeKey == entry.dedupeKey)) {
          entries.add(entry);
        }
      }
    }
    entries.sort(_mostRecentFirst);
    return (history: DeviceHistory(entries: List<DeviceHistoryEntry>.unmodifiable(entries)), warning: null);
  }
}

int _mostRecentFirst(DeviceHistoryEntry left, DeviceHistoryEntry right) =>
    right.lastConnectedAt.compareTo(left.lastConnectedAt);

/// 界面上那一行时刻：`12-19 09:41`。
///
/// 不写年份：这张表只关心"最近一次什么时候连上的"，跨年那条的年份差异对判断
/// "这台还活着吗"没有帮助，多四个字符只会挤掉设备名。
String deviceHistoryTimestamp(DateTime when) {
  final DateTime local = when.toLocal();
  String two(int value) => value.toString().padLeft(2, '0');
  return '${two(local.month)}-${two(local.day)} ${two(local.hour)}:${two(local.minute)}';
}

/// 记录表的位置：与服务器簿同目录（`%APPDATA%\nycdesk\device-history.json`）。
///
/// 目录不另算一遍：路径规则只由 [ServerBookPaths] 一处推出，两个文件不会因
/// 环境变量差异落在两个目录里（NYCD-179 那次切字符串的教训）。
class DeviceHistoryPaths {
  const DeviceHistoryPaths({required this.path});

  final String path;

  factory DeviceHistoryPaths.forCurrentPlatform([Map<String, String>? environment]) =>
      DeviceHistoryPaths(
        path: ServerBookPaths.forCurrentPlatform(environment).sibling('device-history.json'),
      );
}

/// 记录表的读写面。测试注入内存实现，真实进程注入文件实现。
abstract class DeviceHistoryStore {
  Future<DeviceHistory> load();

  Future<void> save(DeviceHistory history);
}

/// 文件实现：读取永不抛（坏文件 = 空表 + 警告）；写入失败才抛。
class FileDeviceHistoryStore implements DeviceHistoryStore {
  FileDeviceHistoryStore({required this.paths});

  final DeviceHistoryPaths paths;

  /// 读取时留下的警告（坏文件 / 未知 schema）；null = 正常。
  String? lastWarning;

  @override
  Future<DeviceHistory> load() async {
    final File file = File(paths.path);
    lastWarning = null;
    if (!await file.exists()) {
      return const DeviceHistory();
    }
    final String text;
    try {
      text = await file.readAsString();
    } on FileSystemException catch (error) {
      lastWarning = '连接记录读取失败（${error.osError?.message ?? error.message}），本次按空表处理';
      return const DeviceHistory();
    }
    final ({DeviceHistory history, String? warning}) decoded = DeviceHistory._decode(text);
    lastWarning = decoded.warning;
    return decoded.history;
  }

  @override
  Future<void> save(DeviceHistory history) async {
    final File file = File(paths.path);
    await file.parent.create(recursive: true);
    await file.writeAsString(history.encode(), flush: true);
  }
}
