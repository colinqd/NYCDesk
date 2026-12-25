// 「上次用的信令服务器」的解码单元测试。
//
// 为什么这个文件存在：旧版 signaling-last.json 的迁移（signaling_servers.dart）依赖
// `SignalingServerMemory.decode` 对坏内容一律按「没有记录」处理；这里把坏 JSON、错 schema、
// 缺字段、空地址四种形态钉住，避免迁移把用户挡在连接页外面。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/signaling_server_memory.dart';

void main() {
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
