// 「上次用的信令服务器」的路径与解码单元测试。
//
// 为什么这个文件存在：NYCD-179 里这个类一条测试都没有，于是
// `SignalingMemoryPaths.forCurrentPlatform` 用 `lastIndexOf(RegExp(r'[\/]'))` 取目录时，
// Windows 上一个分隔符都匹配不到（字符类里的 `\/` 只是转义的斜杠，反斜杠不在里面），
// cut=-1 → `substring(0, -1)` 抛 RangeError。它跑在 `runApp` 之前，窗口建好却一帧没画，
// 用户看到的是白屏。当时 716 条用例全绿，因为没有任何一条构造过这个类。

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/server_book.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart';

/// 归一成 `/`：POSIX 形态的断言在 Windows 上也要能跑（分隔符随运行平台，不写死）。
String slashes(String path) => path.replaceAll(r'\', '/');

void main() {
  group('路径：与服务器簿同目录', () {
    test('Windows 形态：%APPDATA% 下的 nycdesk\\signaling-last.json', () {
      if (!Platform.isWindows) {
        return; // APPDATA 分支只在 Windows 生效；POSIX 形态由下面的用例钉住。
      }
      const String appData = r'C:\Users\DHL\AppData\Roaming';
      final String expected =
          '$appData${Platform.pathSeparator}nycdesk${Platform.pathSeparator}signaling-last.json';
      final SignalingMemoryPaths paths =
          SignalingMemoryPaths.forCurrentPlatform(<String, String>{'APPDATA': appData});
      expect(paths.path, expected);
    });

    test('POSIX 形态：HOME 下的 .config/nycdesk/signaling-last.json', () {
      final SignalingMemoryPaths paths =
          SignalingMemoryPaths.forCurrentPlatform(<String, String>{'HOME': '/home/u'});
      expect(slashes(paths.path), '/home/u/.config/nycdesk/signaling-last.json');
    });

    test('XDG_CONFIG_HOME 优先于 HOME', () {
      final SignalingMemoryPaths paths = SignalingMemoryPaths.forCurrentPlatform(<String, String>{
        'HOME': '/home/u',
        'XDG_CONFIG_HOME': '/xdg',
      });
      expect(slashes(paths.path), '/xdg/nycdesk/signaling-last.json');
    });

    test('与服务器簿落在同一个目录（两份判据不许漂移）', () {
      final ServerBookPaths book = ServerBookPaths.forCurrentPlatform();
      final SignalingMemoryPaths memory = SignalingMemoryPaths.forCurrentPlatform();
      expect(File(memory.path).parent.path, File(book.path).parent.path);
      expect(File(book.path).uri.pathSegments.last, 'servers.json');
      expect(File(memory.path).uri.pathSegments.last, 'signaling-last.json');
    });
  });

  group('解码：坏内容按「没有记录」处理（不把人挡在连接页外面）', () {
    test('写出去再读回来是同一个地址', () {
      final String text = const SignalingServerMemory(address: 'signal.example.com:3000').encode();
      expect(SignalingServerMemory.decode(text).address, 'signal.example.com:3000');
    });

    test('坏 JSON、错 schema、缺字段、空地址都返回空记录', () {
      for (final String text in <String>[
        '{not json',
        '{"schema": 2, "server": "signal.example.com:3000"}',
        '{"schema": 1}',
        '{"schema": 1, "server": ""}',
        '[]',
      ]) {
        expect(SignalingServerMemory.decode(text).address, isNull, reason: text);
      }
    });
  });
}
