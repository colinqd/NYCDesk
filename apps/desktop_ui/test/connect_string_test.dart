// 连接串解析 + 配对码规范化的契约测试。
//
// **向量直接读 `tests/fixtures/paircode_vectors.json`**（与 C++/Go/Kotlin 三个测试同一份）：
// 四端各写一份实现是必然的，但「什么算同一个码」只能有一个来源。这里不许再写硬编码清单 ——
// 改规则就改那份文件，四个测试会同时红。
//
// 2026-12-09 的规则（Captain 定稿）：规范化只删 U+0020/U+002D 并折叠 ASCII a-z；
// 长度 6–64 个码点；拒绝其它空白、控制字符与 `@`，且必须点名那一个字符。

import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/connect/connect_string.dart';

Map<String, dynamic> _loadFixture() {
  // 从当前目录往上找：测试的工作目录随 `flutter test` 的入口而变，写死层级迟早错。
  Directory? directory = Directory.current.absolute;
  while (directory != null) {
    final File candidate =
        File('${directory.path}/tests/fixtures/paircode_vectors.json');
    if (candidate.existsSync()) {
      return jsonDecode(candidate.readAsStringSync()) as Map<String, dynamic>;
    }
    directory = directory.parent;
  }
  fail('找不到 tests/fixtures/paircode_vectors.json（从 ${Directory.current.path} 往上找）');
}

void main() {
  final Map<String, dynamic> fixture = _loadFixture();

  group('配对码：共享向量（四端同一份文件）', () {
    final List<dynamic> vectors = fixture['vectors'] as List<dynamic>;

    test('向量文件没被削过', () {
      expect(vectors.length, greaterThanOrEqualTo(20));
    });

    for (final dynamic raw in vectors) {
      final Map<String, dynamic> item = raw as Map<String, dynamic>;
      final String input = item['input'] as String;
      final bool ok = item['ok'] as bool;
      final String why = item['why'] as String;
      test('${ok ? '受理' : '拒绝'}「$input」—— $why', () {
        if (ok) {
          final String code = normalizePairCode(input);
          expect(code, item['normalized']);
          // 规范形式必须幂等：再规范化一次还是它。
          expect(normalizePairCode(code), code);
        } else {
          final String? needle = item['error_contains'] as String?;
          expect(
            () => normalizePairCode(input),
            throwsA(isA<ConnectInputError>().having(
              (ConnectInputError e) => e.message,
              'message',
              needle == null ? anything : contains(needle),
            )),
          );
        }
      });
    }
  });

  test('常量与向量文件对得上', () {
    expect(kPairCodeMinLength, fixture['min_length']);
    expect(kPairCodeMaxLength, fixture['max_length']);
    expect(kPairCodeLength, fixture['new_length']);
  });

  test('长度按码点算：全角 6 个字是 6 位而不是 18 位', () {
    expect(normalizePairCode('ａｂｃｄｅｆ'), 'ａｂｃｄｅｆ');
    expect(() => normalizePairCode('ａｂｃｄｅ'), throwsA(isA<ConnectInputError>()));
  });

  test('isValidPairCode 与 normalizePairCode 同一判据（界面/设置/日志共用）', () {
    expect(isValidPairCode('A1B2-C3D4'), isTrue);
    expect(isValidPairCode('abc 12-3'), isTrue);
    expect(isValidPairCode('AB_CDEF'), isTrue);
    expect(isValidPairCode('中文配对码六'), isTrue);
    expect(isValidPairCode(''), isFalse);
    expect(isValidPairCode('12345'), isFalse);
    expect(isValidPairCode('abc@123'), isFalse);
    expect(isValidPairCode('a' * 65), isFalse);
  });

  test('展示形态只对 8 位分组', () {
    expect(formatPairCode('ABCD1234'), 'ABCD-1234');
    expect(formatPairCode('123695'), '123695');
    expect(formatPairCode('ABCDE2345'), 'ABCDE2345');
  });

  test('连接串：码里可带特殊字符，按最后一个 @ 分隔', () {
    final ConnectInput parsed = parseConnectInput('aB3!x9@127.0.0.1:9443');
    expect(parsed.code, 'AB3!X9');
    expect(parsed.host, '127.0.0.1');
    expect(parsed.port, 9443);
    // 空格与连字符等价：两种写法归一到同一个码。
    expect(parseConnectInput('aB3! x9').code, parseConnectInput('aB3!-x9').code);
  });

  test('连接串：@ 不能进码（两段都有 @ 时要求分开填）', () {
    expect(
      () => parseConnectInput('AB@CD1234@host:9443'),
      throwsA(isA<ConnectInputError>()),
    );
  });

  test('连接串：缺码 / 缺地址 / 端口非法各有各的说法', () {
    expect(() => parseConnectInput('@host:9443'), throwsA(isA<ConnectInputError>()));
    expect(() => parseConnectInput('ABCD1234@'), throwsA(isA<ConnectInputError>()));
    expect(() => parseConnectInput('ABCD1234@host'), throwsA(isA<ConnectInputError>()));
    expect(() => parseConnectInput('ABCD1234@host:https'),
        throwsA(isA<ConnectInputError>()));
  });
}
