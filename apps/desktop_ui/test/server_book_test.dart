// 服务器簿的持久化与身份记录的单元测试（真实文件 IO：这一层就是读写磁盘的那一层，
// 拿内存替身测它等于把被测对象短路）。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';

import 'support/fixtures.dart';

void main() {
  late Directory dir;
  late ServerBookStore store;
  final DateTime now = DateTime.utc(2026, 12, 3, 10, 0);

  String bookPath() => '${dir.path}${Platform.pathSeparator}servers.json';

  setUp(() {
    dir = tempDirForTest('nycdesk-servers-');
    store = ServerBookStore(paths: ServerBookPaths(path: bookPath()));
  });

  group('服务器列表与选中', () {
    test('记入两台、选中第二台，重启（新实例读盘）后仍是那台', () async {
      final ServerBook first = const ServerBook()
          .ensureServer('a.example.com', 9443)
          .ensureServer('b.example.com', 9444)
          .select('b.example.com:9444');
      await store.save(first);

      final ServerBook restored = await ServerBookStore(paths: ServerBookPaths(path: bookPath())).load();
      expect(restored.servers.map((ServerEntry e) => e.address),
          <String>['a.example.com:9443', 'b.example.com:9444']);
      expect(restored.selected?.address, 'b.example.com:9444');
    });

    test('重复记入同一台不会长第二条，也不清掉已有身份', () {
      final ServerBook book = const ServerBook()
          .ensureServer('a.example.com', 9443)
          .withIdentity('a.example.com:9443', hexPin('ab'), now)
          .ensureServer('a.example.com', 9443);
      expect(book.servers.length, 1);
      expect(book.entryFor('a.example.com:9443')?.identitySpki, hexPin('ab'));
    });

    test('选中的那台被删掉：退回第一台，而不是"没有服务器"', () {
      final ServerBook book = const ServerBook()
          .ensureServer('a.example.com', 9443)
          .ensureServer('b.example.com', 9444)
          .select('b.example.com:9444')
          .remove('b.example.com:9444');
      expect(book.selectedAddress, isNull);
      expect(book.selected?.address, 'a.example.com:9443');
    });

    test('身份记录带上时间戳，跟着落盘', () async {
      final ServerBook book = const ServerBook()
          .ensureServer('a.example.com', 9443)
          .withIdentity('a.example.com:9443', hexPin('cd'), now);
      await store.save(book);
      final ServerBook restored = await store.load();
      expect(restored.entryFor('a.example.com:9443')?.identitySeenAt, now.toIso8601String());
      expect(restored.entryFor('a.example.com:9443')?.hasIdentity, isTrue);
    });
  });

  group('坏文件不拦人', () {
    test('不是 JSON → 空簿 + 警告（不抛）', () async {
      File(bookPath()).writeAsStringSync('{oops');
      final ServerBook book = await store.load();
      expect(book.servers, isEmpty);
      expect(store.lastWarning, contains('不是合法 JSON'));
    });

    test('未知 schema → 空簿 + 警告', () async {
      File(bookPath()).writeAsStringSync('{"schema":99,"servers":[]}');
      final ServerBook book = await store.load();
      expect(book.servers, isEmpty);
      expect(store.lastWarning, contains('schema=99'));
    });

    test('坏条目被丢弃，好条目留下（一条坏记录不该让整本簿失效）', () async {
      File(bookPath()).writeAsStringSync('{"schema":1,"servers":['
          '{"host":"a.example.com","port":9443},'
          '{"host":"b.example.com","port":0},'
          '{"port":9444},'
          '"nonsense",'
          '{"host":"c.example.com","port":9445,"identity_spki":"zz"}'
          '],"selected":"c.example.com:9445"}');
      final ServerBook book = await store.load();
      expect(book.servers.map((ServerEntry e) => e.address),
          <String>['a.example.com:9443', 'c.example.com:9445']);
      // 形状不对的身份（不是 64 hex）按"没记录"处理，而不是拿去校验。
      expect(book.entryFor('c.example.com:9445')?.hasIdentity, isFalse);
      expect(book.selected?.address, 'c.example.com:9445');
    });

    test('文件不存在 = 空簿，且没有警告', () async {
      final ServerBook book = await store.load();
      expect(book.servers, isEmpty);
      expect(store.lastWarning, isNull);
    });
  });

  group('目录与编码', () {
    test('写到不存在的子目录也能成功（首次运行）', () async {
      final String nested = '${dir.path}${Platform.pathSeparator}a'
          '${Platform.pathSeparator}b${Platform.pathSeparator}servers.json';
      await ServerBookStore(paths: ServerBookPaths(path: nested))
          .save(const ServerBook().ensureServer('a.example.com', 9443));
      expect(File(nested).existsSync(), isTrue);
    });

    test('存的 JSON 带 schema（启动时靠它拒绝未来的格式）', () {
      final String text = const ServerBook().ensureServer('a.example.com', 9443).encode();
      expect(text, contains('"schema": 1'));
    });

    test('Windows 默认位置在 %APPDATA%\\nycdesk 下', () {
      if (!Platform.isWindows) {
        return; // 位置随平台，本用例只钉 Windows 那一条。
      }
      final ServerBookPaths paths = ServerBookPaths.forCurrentPlatform(<String, String>{
        'APPDATA': r'C:\Users\x\AppData\Roaming',
        'PROGRAMDATA': r'C:\ProgramData',
      });
      expect(paths.path, r'C:\Users\x\AppData\Roaming\nycdesk\servers.json');
    });
  });
}
