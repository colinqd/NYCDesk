// 连接串解析的**契约测试**：这一组向量桌面端与 Android 端逐条相同。
//
// 为什么把向量写死而不"自己算一遍再比"：两端各实现一次规范化，唯一能互相钉住的东西
// 就是同一组输入 → 同一个输出。用例名里带输入原文，方便与 Android 的对应用例逐条对表。

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/connect_string.dart';

void main() {
  group('规范化配对码（两端共用的向量）', () {
    test(r'ABCD-1234 → ABCD1234', () {
      expect(normalizePairCode('ABCD-1234'), 'ABCD1234');
    });

    test('abcd1234 → ABCD1234（大小写不敏感）', () {
      expect(normalizePairCode('abcd1234'), 'ABCD1234');
    });

    test('ABCD 1234 → ABCD1234（忽略空格）', () {
      expect(normalizePairCode('ABCD 1234'), 'ABCD1234');
    });

    test('旧式 6 位数字码原样接受（迁移期不断老用户）', () {
      expect(normalizePairCode('123456'), '123456');
      expect(normalizePairCode(' 123 456 '), '123456');
    });

    test('首尾空白与多个分隔符一起处理', () {
      expect(normalizePairCode('  Ab-Cd 12-34  '), 'ABCD1234');
    });

    test('非法字符点名到具体字符', () {
      expect(
        () => normalizePairCode('ABCD_1234'),
        throwsA(isA<ConnectInputError>().having(
            (ConnectInputError e) => e.message, 'message', contains('「_」'))),
      );
    });

    test('长度不对时说清该是几位', () {
      expect(
        () => normalizePairCode('ABC1234'),
        throwsA(isA<ConnectInputError>().having(
            (ConnectInputError e) => e.message, 'message', contains('8 位'))),
      );
      expect(
        () => normalizePairCode('1234567'),
        throwsA(isA<ConnectInputError>()),
      );
    });

    test('空串与非数字 6 位都拒绝（6 位只放过纯数字）', () {
      expect(() => normalizePairCode(''), throwsA(isA<ConnectInputError>()));
      expect(() => normalizePairCode('ABCDEF'), throwsA(isA<ConnectInputError>()));
    });
  });

  group('展示形态', () {
    test('8 位按 4-4 分组，6 位原样', () {
      expect(formatPairCode('ABCD1234'), 'ABCD-1234');
      expect(formatPairCode('123456'), '123456');
    });
  });

  group('解析连接串（两端共用的向量）', () {
    test('ABCD-1234：只有码，没有服务器', () {
      final ConnectInput input = parseConnectInput('ABCD-1234');
      expect(input.code, 'ABCD1234');
      expect(input.server, isNull);
    });

    test('abcd1234：只有码', () {
      expect(parseConnectInput('abcd1234').server, isNull);
    });

    test('ABCD 1234：只有码', () {
      expect(parseConnectInput('ABCD 1234').code, 'ABCD1234');
    });

    test('ABCD1234@host:9443：码 + 服务器', () {
      final ConnectInput input = parseConnectInput('ABCD1234@host:9443');
      expect(input.code, 'ABCD1234');
      expect(input.host, 'host');
      expect(input.port, 9443);
      expect(input.server, 'host:9443');
    });

    test('码与地址都带分隔符/空白也认', () {
      final ConnectInput input = parseConnectInput(' a1b2-c3d4 @ 10.0.0.5:8443 ');
      expect(input.code, 'A1B2C3D4');
      expect(input.server, '10.0.0.5:8443');
    });

    test('「@」后面的地址必须带端口', () {
      expect(
        () => parseConnectInput('ABCD1234@host'),
        throwsA(isA<ConnectInputError>().having(
            (ConnectInputError e) => e.message, 'message', contains('要带端口'))),
      );
    });

    test('「@」前面缺码 / 后面缺地址 / 带 scheme / IPv6 都报具体原因', () {
      expect(() => parseConnectInput('@host:9443'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('缺少配对码'))));
      expect(() => parseConnectInput('ABCD1234@'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('缺少服务器地址'))));
      expect(
          () => parseConnectInput('ABCD1234@https://host:9443'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('不要带 http'))));
      expect(
          () => parseConnectInput('ABCD1234@[::1]:9443'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('IPv6'))));
    });

    test('端口越界与非数字走端点层同一套判定', () {
      expect(() => parseConnectInput('ABCD1234@host:0'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('越界'))));
      expect(() => parseConnectInput('ABCD1234@host:99x'),
          throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message, 'message', contains('不是数字'))));
    });

    test('空输入', () {
      expect(() => parseConnectInput('   '), throwsA(isA<ConnectInputError>()));
    });
  });

  group('只解析服务器地址（添加服务器那条入口）', () {
    test('host:port', () {
      final (String host, int port) = parseServerAddress('example.com:9443');
      expect(host, 'example.com');
      expect(port, 9443);
    });

    test('非法形状都报原因', () {
      expect(() => parseServerAddress(''), throwsA(isA<ConnectInputError>()));
      expect(() => parseServerAddress('example.com'), throwsA(isA<ConnectInputError>()));
      expect(() => parseServerAddress('exa mple.com:1'), throwsA(isA<ConnectInputError>()));
    });
  });
}
