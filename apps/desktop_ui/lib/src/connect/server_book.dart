library;

import 'dart:convert';
import 'dart:io';

/// 服务器簿：连过的服务器、当前选中的那台，以及**每台的对端身份**（TOFU 记录）。
///
/// 为什么单独一份文件、而不是塞进 `endpoint-user.json`：
///   1. endpoint 层是"运维下发 / 用户层覆盖"的一份**单端点**地址，而这里要记多台；
///   2. 身份（对端证书指纹）是**连过之后才知道**的，属于本机观测事实，与运维下发的
///      pin 是两种东西——混在一起，运维换 pin 时会顺手把 TOFU 记录冲掉。
///
/// 读写策略跟 `desktop-settings.json` 一样：坏文件只回落到空簿 + 一条可见警告，
/// 绝不因为它把用户挡在连接页外面（连接页正是他要修它的地方）。
const int kServerBookSchema = 1;

/// 一台服务器。
class ServerEntry {
  const ServerEntry({
    required this.host,
    required this.port,
    this.identitySpki,
    this.identitySeenAt,
  });

  final String host;
  final int port;

  /// 首次连上时对端叶子证书的 SPKI SHA-256（64 位小写 hex）；null = 还没连过。
  final String? identitySpki;

  /// 这条身份是何时记下的（RFC3339）；当前仅落盘保留，界面未展示。
  final String? identitySeenAt;

  String get address => '$host:$port';

  bool get hasIdentity => identitySpki != null && identitySpki!.isNotEmpty;

  ServerEntry withIdentity(String spki, DateTime now) => ServerEntry(
        host: host,
        port: port,
        identitySpki: spki,
        identitySeenAt: now.toUtc().toIso8601String(),
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'host': host,
        'port': port,
        if (identitySpki != null) 'identity_spki': identitySpki,
        if (identitySeenAt != null) 'identity_seen_at': identitySeenAt,
      };

  /// 宽松解析：坏条目返回 null 由调用方丢弃（一条坏记录不该让整本簿失效）。
  static ServerEntry? fromJson(Object? raw) {
    if (raw is! Map<String, Object?>) {
      return null;
    }
    final Object? host = raw['host'];
    final Object? port = raw['port'];
    if (host is! String || host.isEmpty || port is! int || port < 1 || port > 65535) {
      return null;
    }
    final Object? spki = raw['identity_spki'];
    final Object? seenAt = raw['identity_seen_at'];
    return ServerEntry(
      host: host,
      port: port,
      identitySpki: spki is String && spki.length == 64 ? spki.toLowerCase() : null,
      identitySeenAt: seenAt is String ? seenAt : null,
    );
  }
}

/// 不可变的服务器簿。
class ServerBook {
  const ServerBook({this.servers = const <ServerEntry>[], this.selectedAddress});

  final List<ServerEntry> servers;

  /// 当前选中的地址（`host:port`）；null = 还没选过。
  final String? selectedAddress;

  ServerEntry? get selected {
    final ServerEntry? entry = entryFor(selectedAddress);
    if (entry != null) {
      return entry;
    }
    // 选中的那条被删掉了：退回第一台，而不是让界面停在"没有服务器"。
    return servers.isEmpty ? null : servers.first;
  }

  ServerEntry? entryFor(String? address) {
    if (address == null) {
      return null;
    }
    for (final ServerEntry entry in servers) {
      if (entry.address == address) {
        return entry;
      }
    }
    return null;
  }

  /// 记入一台服务器。**已存在时保留原有身份**：这是"首次记录"不被覆盖的前提，
  /// 也是连接路径上唯一的写入点（否则每次连接都会把 TOFU 记录抹成空）。
  ServerBook ensureServer(String host, int port) {
    if (entryFor('$host:$port') != null) {
      return this;
    }
    const int maxServers = 16;
    final List<ServerEntry> next = <ServerEntry>[
      ...servers,
      ServerEntry(host: host, port: port),
    ];
    // 上限只防"粘贴几百条"把设置页撑爆；超了就丢最旧的那条（列表顺序即最近添加顺序）。
    return ServerBook(
      servers: next.length > maxServers ? next.sublist(next.length - maxServers) : next,
      selectedAddress: selectedAddress,
    );
  }

  ServerBook select(String address) => entryFor(address) == null
      ? this
      : ServerBook(servers: servers, selectedAddress: address);

  ServerBook withIdentity(String address, String spki, DateTime now) => ServerBook(
        servers: <ServerEntry>[
          for (final ServerEntry entry in servers)
            entry.address == address ? entry.withIdentity(spki, now) : entry,
        ],
        selectedAddress: selectedAddress,
      );

  /// 改一条地址（这条记录只有 host:port，没有名字字段——地址本身就是它的身份）。
  ///
  /// **地址变了就不带着旧身份**：SPKI pin 是那台机器证书公钥的指纹，换地址多半就是
  /// 换成另一台；把 A 的指纹贴到 B 上，下一次连接会以「身份变了」当场报错，比"从头
  /// 确认一次"更糟（用户要改的正是那条连不上的记录）。
  /// 选中态跟着走：用户改的通常就是"现在要连的那台"，改完不该还要再点一次。
  /// 撞上已有地址时**原样返回**：合并两条不同身份的记录是信任决定，交给调用方提示。
  ServerBook editAddress(String address, {required String host, required int port}) {
    final String next = '$host:$port';
    if (next == address || entryFor(address) == null || entryFor(next) != null) {
      return this;
    }
    return ServerBook(
      servers: <ServerEntry>[
        for (final ServerEntry entry in servers)
          entry.address == address ? ServerEntry(host: host, port: port) : entry,
      ],
      selectedAddress: selectedAddress == address ? next : selectedAddress,
    );
  }

  ServerBook remove(String address) => ServerBook(
        servers: <ServerEntry>[
          for (final ServerEntry entry in servers)
            if (entry.address != address) entry,
        ],
        selectedAddress: selectedAddress == address ? null : selectedAddress,
      );

  Map<String, Object?> toJson() => <String, Object?>{
        'schema': kServerBookSchema,
        'servers': <Object?>[for (final ServerEntry entry in servers) entry.toJson()],
        if (selectedAddress != null) 'selected': selectedAddress,
      };

  String encode() => const JsonEncoder.withIndent('  ').convert(toJson());

  /// 解析一份服务器簿；坏内容回落到空簿（并给出警告），不抛异常。
  factory ServerBook.decode(String text) => _decode(text).book;

  static ({ServerBook book, String? warning}) _decode(String text) {
    Object? raw;
    try {
      raw = jsonDecode(text);
    } on FormatException catch (error) {
      return (book: const ServerBook(), warning: '服务器簿不是合法 JSON（${error.message}），已忽略');
    }
    if (raw is! Map<String, Object?>) {
      return (book: const ServerBook(), warning: '服务器簿根节点必须是 JSON 对象，已忽略');
    }
    final Object? schema = raw['schema'];
    if (schema is! int || schema != kServerBookSchema) {
      return (book: const ServerBook(), warning: '服务器簿 schema=$schema 不受支持（只认 $kServerBookSchema），已忽略');
    }
    final Object? servers = raw['servers'];
    final List<ServerEntry> entries = <ServerEntry>[];
    if (servers is List<Object?>) {
      for (final Object? item in servers) {
        final ServerEntry? entry = ServerEntry.fromJson(item);
        if (entry != null && !entries.any((ServerEntry e) => e.address == entry.address)) {
          entries.add(entry);
        }
      }
    }
    final Object? selected = raw['selected'];
    return (
      book: ServerBook(
        servers: List<ServerEntry>.unmodifiable(entries),
        selectedAddress: selected is String ? selected : null,
      ),
      warning: null,
    );
  }
}

/// 服务器簿的位置：与别的用户层设置同目录（`%APPDATA%\nycdesk\servers.json`）。
class ServerBookPaths {
  const ServerBookPaths({required this.path});

  final String path;

  /// 配置目录。从 [path] 用平台路径 API 反推，不做字符串切割——
  /// NYCD-179 就是切出来的：`lastIndexOf(RegExp(r'[\/]'))` 的字符类里 `\/` 只是转义的
  /// 斜杠，反斜杠不在里面，Windows 上 cut=-1 直接 `substring(0, -1)` 抛 RangeError；
  /// 它跑在 `runApp` 之前，于是进程活着、窗口建好、一帧没画。
  String get directory => File(path).parent.path;

  /// 同一目录下的另一份文件。目录只由这里推出，别处不要再切 [path]。
  String sibling(String fileName) => '$directory${Platform.pathSeparator}$fileName';

  factory ServerBookPaths.forCurrentPlatform([Map<String, String>? environment]) {
    final Map<String, String> env = environment ?? Platform.environment;
    final String appData = env['APPDATA'] ?? '';
    if (Platform.isWindows && appData.isNotEmpty) {
      return ServerBookPaths(path: '$appData\\nycdesk\\servers.json');
    }
    final String home = env['HOME'] ?? '';
    final String xdg = env['XDG_CONFIG_HOME'] ?? '$home/.config';
    return ServerBookPaths(path: '$xdg/nycdesk/servers.json');
  }
}

/// 服务器簿的读写。读取永不抛（坏文件 = 空簿 + 警告）；写入失败才抛。
class ServerBookStore {
  ServerBookStore({required this.paths});

  final ServerBookPaths paths;

  ServerBook? _cached;

  /// 最近一次 load/save 的结果；null = 还没读。
  ServerBook? get current => _cached;

  /// 读取时留下的警告（坏文件 / 未知 schema）；null = 正常。
  String? lastWarning;

  Future<ServerBook> load() async {
    final File file = File(paths.path);
    lastWarning = null;
    if (!await file.exists()) {
      return _cached = const ServerBook();
    }
    final String text;
    try {
      text = await file.readAsString();
    } on FileSystemException catch (error) {
      lastWarning = '服务器簿读取失败（${error.osError?.message ?? error.message}），本次按空簿处理';
      return _cached = const ServerBook();
    }
    final ({ServerBook book, String? warning}) decoded = ServerBook._decode(text);
    // 警告留在 [lastWarning] 里由界面显示：这一层不依赖 Flutter（纯 dart:io），
    // 所以既不能 debugPrint，也不该自己决定往哪儿写。
    lastWarning = decoded.warning;
    return _cached = decoded.book;
  }

  Future<void> save(ServerBook book) async {
    final File file = File(paths.path);
    await file.parent.create(recursive: true);
    await file.writeAsString(book.encode(), flush: true);
    _cached = book;
  }
}
