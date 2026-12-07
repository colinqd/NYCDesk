import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';

// 本体：`0` 在设置里的真实语义是"用默认端口 7812"，不是"自动分配"。
// 这条口径同时决定三处文案（输入框说明、保存报错、被控页端口行）与两条拼装
// （`主机:端口`、`配对码@主机:端口`）。写错哪一处，用户都会拿着一个连不上的串去试。
void main() {
  group('端口 0 = 默认 7812', () {
    test('0 落到 7812，合法值原样保留，越界值也回落到 7812', () {
      expect(effectiveListenPort(0), 7812);
      expect(effectiveListenPort(7812), 7812);
      expect(effectiveListenPort(9000), 9000);
      expect(effectiveListenPort(65535), 65535);
      // 越界值不该让宿主拿到一个非法 --listen：回落而不是抛，与启动参数层同一口径。
      expect(effectiveListenPort(-1), 7812);
      expect(effectiveListenPort(70000), 7812);
    });

    test('输入框解析：0/7812 合法，空/负数/越界/非数字都不合法', () {
      expect(parseListenPort('0'), 0);
      expect(parseListenPort(' 7812 '), 7812);
      expect(parseListenPort('65535'), 65535);
      expect(parseListenPort('65536'), isNull);
      expect(parseListenPort('-1'), isNull);
      expect(parseListenPort(''), isNull);
      expect(parseListenPort('78a2'), isNull);
    });

    test('一句话结论说清 0 会变成什么', () {
      expect(listenPortSummary(0), contains('7812'));
      expect(listenPortSummary(0), isNot(contains('自动分配')));
      expect(listenPortSummary(9000), '9000');
    });

    test('输入框说明与报错说同一件事：默认端口 + 改完要重新允许', () {
      expect(kListenPortHelperText, contains('7812'));
      expect(kListenPortHelperText, contains('不接受随机端口'));
      expect(kListenPortHelperText, contains('允许被控'));
      expect(kListenPortHelperText, isNot(contains('自动分配')));
      expect(kListenPortHelperText, isNot(contains('由系统分配')));

      expect(kListenPortErrorText, contains('0–65535'));
      expect(kListenPortErrorText, contains('7812'));
      expect(kListenPortErrorText, isNot(contains('自动分配')));
    });
  });

  group('地址与连接串', () {
    test('主机:端口：IPv4 直写，IPv6 字面量必须加方括号', () {
      expect(formatHostPort('192.168.1.5', 7812), '192.168.1.5:7812');
      expect(formatHostPort('fe80::1', 7812), '[fe80::1]:7812');
      expect(formatHostPort('  fe80::1  ', 7812), '[fe80::1]:7812');
      expect(formatHostPort('[fe80::1]', 7812), '[fe80::1]:7812', reason: '已经带括号不重复加');
      expect(isIpv6Literal('fe80::1'), isTrue);
      expect(isIpv6Literal('192.168.1.5'), isFalse);
    });

    test('主控端能收的 host：IPv6 字面量收不了（解析器明确拒绝）', () {
      expect(controllerAcceptsHost('192.168.1.5'), isTrue);
      expect(controllerAcceptsHost('fe80::1'), isFalse);
      // 同一个 host 拿不到连接串，界面据此禁用复制按钮而不是给一条必然报错的串。
      expect(
        connectString(pairCode: '246810', host: 'fe80::1', port: 7812),
        isNull,
      );
    });

    test('配对码@地址:端口 —— 主控端能整条粘进去的形态', () {
      expect(
        connectString(pairCode: '246810', host: '192.168.1.5', port: 7812),
        '246810@192.168.1.5:7812',
      );
      // 8 位码的展示分组由 connect_string.formatPairCode 负责，解析侧会去掉 `-`。
      expect(
        connectString(pairCode: 'a1b2c3d4', host: '10.0.0.7', port: 9000),
        'A1B2-C3D4@10.0.0.7:9000',
      );
    });

    test('缺码/缺地址/端口越界不拼半条', () {
      expect(connectString(pairCode: null, host: '192.168.1.5', port: 7812), isNull);
      expect(connectString(pairCode: '  ', host: '192.168.1.5', port: 7812), isNull);
      expect(connectString(pairCode: '246810', host: '', port: 7812), isNull);
      expect(connectString(pairCode: '246810', host: '192.168.1.5', port: 0), isNull);
      expect(connectString(pairCode: '246810', host: '192.168.1.5', port: 70000), isNull);
    });

    test('多网卡一次复制多行；没有可粘的地址时返回 null', () {
      expect(
        connectStrings(
          pairCode: '246810',
          hosts: <String>['192.168.1.5', '10.0.0.7'],
          port: 7812,
        ),
        '246810@192.168.1.5:7812\n246810@10.0.0.7:7812',
      );
      expect(
        connectStrings(pairCode: '246810', hosts: const <String>[], port: 7812),
        isNull,
      );
      expect(
        connectStrings(pairCode: null, hosts: <String>['192.168.1.5'], port: 7812),
        isNull,
      );
    });

    test('没有局域网地址时的文案：明说没地址，不给 127.0.0.1', () {
      expect(kNoLanAddressNotice, contains('没有可被局域网访问的地址'));
      expect(kNoLanAddressNotice, contains('请检查网络'));
      expect(kNoLanAddressNotice, isNot(contains('127.0.0.1')));
    });
  });

  group('改端口要重启宿主', () {
    test('设置里的值与宿主实际在听的值一致时不打扰用户', () {
      expect(listenPortRestartNotice(configured: 0, actual: 7812), isNull);
      expect(listenPortRestartNotice(configured: 7812, actual: 7812), isNull);
      expect(listenPortRestartNotice(configured: 9000, actual: 9000), isNull);
    });

    test('不一致时点明两个端口，并给出要做的动作', () {
      final String notice = listenPortRestartNotice(configured: 9000, actual: 7812)!;
      expect(notice, contains('9000'));
      expect(notice, contains('7812'));
      expect(notice, contains('允许被控'));
      expect(notice, contains(kRestartHostLabel));
    });

    test('把 7812 改成 0 也算改动（0 生效为默认端口，比较的是生效值）', () {
      expect(listenPortRestartNotice(configured: 0, actual: 9000), isNotNull);
    });
  });
}
