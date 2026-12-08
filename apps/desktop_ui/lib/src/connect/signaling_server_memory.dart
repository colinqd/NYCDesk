library;

import 'dart:convert';
import 'dart:io';

import 'server_book.dart';

/// 「上次用的信令服务器」：只记一个地址，供连接页下次预填。
///
/// 为什么不复用服务器簿：那是**被控端**的簿（每台一个 TOFU 身份）。把信令地址写进去，
/// 2026-12-05 现场已经撞过一次——桌面端照着簿里的"服务器"直拨信令端口，TLS 通了、
/// 会话协议永远没回应，界面上只剩"握手超时"（NYCD-151）。地址的对象不同就不能共用一份表。
///
/// 读永不抛：坏文件 = 没有记录（本次按端点配置的默认地址预填），文件坏了不该把人挡在
/// 连接页外面——连接页正是他要修它的地方。
class SignalingServerMemory {
  const SignalingServerMemory({this.address});

  /// `host:port`；null = 没有记录。
  final String? address;

  static const int kSchema = 1;

  String encode() => const JsonEncoder.withIndent('  ')
      .convert(<String, Object?>{'schema': kSchema, if (address != null) 'server': address});

  /// 解析；坏内容按"没有记录"处理（不抛）。
  static SignalingServerMemory decode(String text) {
    try {
      final Object? raw = jsonDecode(text);
      if (raw is! Map<String, Object?>) {
        return const SignalingServerMemory();
      }
      if (raw['schema'] != kSchema) {
        return const SignalingServerMemory();
      }
      final Object? server = raw['server'];
      if (server is! String || server.isEmpty) {
        return const SignalingServerMemory();
      }
      return SignalingServerMemory(address: server);
    } on FormatException {
      return const SignalingServerMemory();
    }
  }
}

/// 与服务器簿同目录（`<配置目录>/signaling-last.json`）。
class SignalingMemoryPaths {
  const SignalingMemoryPaths({required this.path});

  final String path;

  factory SignalingMemoryPaths.forCurrentPlatform([Map<String, String>? environment]) {
    // 目录规则不在这里重写一遍：借服务器簿算出的那个路径，只换文件名。
    // 两份 APPDATA/XDG 判据一定会漂移（改一处忘一处），而它们必须落在同一个目录里。
    final String book = ServerBookPaths.forCurrentPlatform(environment).path;
    final int cut = book.lastIndexOf(RegExp(r'[\/]'));
    return SignalingMemoryPaths(path: '${book.substring(0, cut)}/signaling-last.json');
  }
}

class SignalingServerStore {
  SignalingServerStore({required this.paths});

  final SignalingMemoryPaths paths;

  /// 读取：文件不存在/坏掉都返回空记录。
  Future<SignalingServerMemory> load() async {
    final File file = File(paths.path);
    try {
      if (!await file.exists()) {
        return const SignalingServerMemory();
      }
      return SignalingServerMemory.decode(await file.readAsString());
    } on FileSystemException {
      return const SignalingServerMemory();
    }
  }

  /// 写一次；失败时抛给调用方（页面只提示"本次不会被记住"，不拦连接）。
  Future<void> save(String address) async {
    final File file = File(paths.path);
    await file.parent.create(recursive: true);
    await file.writeAsString(SignalingServerMemory(address: address).encode(), flush: true);
  }
}
