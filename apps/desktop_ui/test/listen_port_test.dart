import 'package:flutter_test/flutter_test.dart';
import 'package:nycdesk_desktop_ui/src/controlled/listen_port.dart';

// 本体：端口只有一个口径——默认 7812，可填 1–65535，`0` 不再是"自动分配/由系统挑"。
// 这条口径同时决定三处文案（输入框说明、保存报错、被控页端口行）与两条拼装
// （`主机:端口`、`配对码@主机:端口`）。写错哪一处，用户都会拿着一个连不上的串去试。
void main() {
  group('端口：默认 7812，范围 1–65535，0 不再合法', () {
    test('生效值：合法值原样保留，历史遗留的 0 与越界值落到 7812', () {
      expect(kListenPortDefault, 7812);
      expect(effectiveListenPort(0), 7812, reason: '旧设置文件里留着的 0 仍然按默认端口跑');
      expect(effectiveListenPort(7812), 7812);
      expect(effectiveListenPort(9000), 9000);
      expect(effectiveListenPort(1), 1);
      expect(effectiveListenPort(65535), 65535);
      // 越界值不该让宿主拿到一个非法 --listen：回落而不是抛，与启动参数层同一口径。
      expect(effectiveListenPort(-1), 7812);
      expect(effectiveListenPort(70000), 7812);
    });

    test('输入框解析：留空 = 7812；0 / 负数 / 越界 / 非数字都不合法', () {
      expect(parseListenPort(''), 7812, reason: '留空就是"用默认端口"，不是"没填所以报错"');
      expect(parseListenPort('   '), 7812);
      expect(parseListenPort('0'), isNull, reason: '0 没有语义：既不是默认也不是随机端口，不许悄悄放过');
      expect(parseListenPort('7812'), 7812);
      expect(parseListenPort(' 9000 '), 9000);
      expect(parseListenPort('1'), 1);
      expect(parseListenPort('65535'), 65535);
      expect(parseListenPort('65536'), isNull);
      expect(parseListenPort('-1'), isNull);
      expect(parseListenPort('78a2'), isNull);
    });

    test('一句话结论：默认值写成 7812，不写"自动分配"', () {
      expect(listenPortSummary(7812), '7812');
      expect(listenPortSummary(9000), '9000');
      expect(listenPortSummary(0), contains('7812'));
      expect(listenPortSummary(0), isNot(contains('自动分配')));
    });

    test('输入框说明与报错共用一套说法：留空 = 7812、1–65535、改完要重新允许', () {
      // 界面上那一行只说"留空等于什么"；范围、为什么不能随机、何时生效在问号里
      // （两页共用同一份，NYCD-177）。三条语义一条没丢，只是位置不同。
      expect(kListenPortHelperText, contains('留空'));
      expect(kListenPortHelperText, contains('7812'));
      expect(kListenPortHelperText, isNot(contains('1–65535')), reason: '范围属于理解，进问号');
      expect(kListenPortHelperText, isNot(contains('不接受随机端口')));

      expect(kListenPortExplanation, contains('1–65535'));
      expect(kListenPortExplanation, contains('不接受随机端口'));
      expect(kListenPortExplanation, contains('允许被控'));
      for (final String text in <String>[kListenPortHelperText, kListenPortExplanation]) {
        expect(text, isNot(contains('自动分配')));
        expect(text, isNot(contains('由系统分配')));
      }

      expect(kListenPortErrorText, contains('1–65535'));
      expect(kListenPortErrorText, contains('7812'));
      expect(kListenPortErrorText, isNot(contains('0–65535')));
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

    test('宿主没报端口（null / 0）时不给一条假的地址:端口', () {
      expect(portForAddressRows(0), isNull);
      expect(portForAddressRows(70000), isNull);
      expect(portForAddressRows(7812), 7812);
      expect(kNoReportedPortNotice, contains('宿主'));
      expect(kNoReportedPortNotice, isNot(contains('127.0.0.1')));
    });
  });

  group('改端口要重启宿主', () {
    test('设置里的值与宿主实际在听的值一致时不打扰用户', () {
      expect(listenPortRestartNotice(configured: 0, actual: 7812), isNull);
      expect(listenPortRestartNotice(configured: 7812, actual: 7812), isNull);
      expect(listenPortRestartNotice(configured: 9000, actual: 9000), isNull);
    });

    test('不一致时点明两个端口，并给出两个可做的动作', () {
      final String notice = listenPortRestartNotice(configured: 9000, actual: 7812)!;
      expect(notice, contains('9000'));
      expect(notice, contains('7812'));
      expect(notice, contains('允许被控'));
      expect(notice, contains(kRestartHostLabel));
      expect(notice, contains(kRestartNowLabel));
    });

    test('把 7812 改成 0 也算改动（0 生效为默认端口，比较的是生效值）', () {
      expect(listenPortRestartNotice(configured: 0, actual: 9000), isNotNull);
    });
  });

  group('宿主绑不上端口', () {
    test('从宿主 stderr 的那一行读出端口与原因（只认宿主真会打的格式）', () {
      final ListenPortFailure? failure =
          parseHostListenFailure('host: 监听 0.0.0.0:7812 失败（IoError）');
      expect(failure, isNotNull);
      expect(failure!.port, 7812);
      expect(failure.reason, 'IoError');

      expect(parseHostListenFailure('host: 监听 0.0.0.0:9000 失败（InvalidArgument）')!.port, 9000);
      // 不是这句格式的一律不猜：宿主还会打 port= / link_armed 等行。
      expect(parseHostListenFailure('port=7812'), isNull);
      expect(parseHostListenFailure('host: 端口已就绪'), isNull);
      expect(parseHostListenFailure(''), isNull);
    });

    test('冲突文案：端口 + 已被占用 + 原因，且说清下一步在哪儿', () {
      expect(
        listenPortFailureText(7812, 'IoError'),
        '端口 7812 已被占用（宿主报告 IoError）',
      );
      expect(kListenPortFailureHint, contains('自动重试'));
      expect(kListenPortFailureHint, contains(kRestartNowLabel));
    });
  });
}
